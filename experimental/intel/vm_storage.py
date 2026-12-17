"""Keep Intel VM state and optional saved changes on a non-boot volume."""
import fcntl
import json
import os
from pathlib import Path
import tempfile
import uuid
import sys
import struct
import subprocess


def require_nonboot(path):
    try:
        path = Path(path).expanduser().resolve(strict=True)
    except (OSError, RuntimeError) as exc:
        raise SystemExit(f"VM storage unavailable: {path} ({exc})") from exc
    boot = {Path('/').stat().st_dev}
    data = Path('/System/Volumes/Data')
    if data.exists():
        boot.add(data.stat().st_dev)
    if path.stat().st_dev in boot:
        raise SystemExit(f"Refusing VM storage on the boot volume: {path}. "
                         "Set PT_VM_ROOT to an existing directory on another volume.")
    return path


def vm_root():
    configured = os.environ.get('PT_VM_ROOT')
    if configured:
        root = require_nonboot(configured)
    else:
        parent = require_nonboot(Path(__file__).resolve().parents[3])
        root = parent / 'VM-Tests'
        root.mkdir(mode=0o700, exist_ok=True)
        root = require_nonboot(root)
    if not root.is_dir() or any(c in str(root) for c in ',\r\n'):
        raise SystemExit("VM storage must be a directory without commas or line breaks")
    return root


def platform_id(target):
    """Synthetic per-path guest identity, independent of the host hardware."""
    path = Path(target).expanduser().resolve(strict=True)
    return uuid.uuid5(uuid.NAMESPACE_URL, 'ptolemy:snow:' + str(path))


def saved_target(work, image, header, stack):
    """Only resume our own overlay for this exact standalone base image."""
    root = require_nonboot(work.parent)
    save = root / (image.stem + '.ptolemy-save')
    size = struct.unpack_from('>Q', header, 24)[0]
    info = image.stat()
    identity = dict(path=str(image), bytes=info.st_size, modified=info.st_mtime_ns,
                    capacity=size, version=1)
    if not size or stack is None:
        raise SystemExit("Saved sessions require a valid disk and a session lock")
    if not save.exists() and not save.is_symlink():
        # Publish the overlay and its identity together. The launcher cleans
        # up work, including an interrupted creation, on exit.
        new = Path(tempfile.mkdtemp(prefix='new-save-', dir=work))
        subprocess.run([work / 'qemu-img', 'create', '-f', 'qcow2', '-F', 'qcow2',
                        '-b', image, '-u', new / 'changes.qcow2', str(size)], check=True)
        (new / 'base.json').write_text(json.dumps(identity), encoding='utf-8')
        try:
            new.rename(save)
        except OSError:
            if not save.is_dir():
                raise
    overlay = save / 'changes.qcow2'
    meta = save / 'base.json'
    if (save.is_symlink() or not save.is_dir() or save.stat().st_dev != root.stat().st_dev
            or any(p.is_symlink() or not p.is_file() or p.samefile(image) for p in (overlay, meta))):
        raise SystemExit("Unsafe or incomplete Snow Leopard save folder")
    lock = stack.enter_context(meta.open('rb'))
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        raise SystemExit("This Snow Leopard save is already running")
    if lock.read(16384) != json.dumps(identity).encode():
        raise SystemExit("Snow Leopard base disk changed. Use the original disk or a temporary session.")
    with overlay.open('rb') as stream:
        h = stream.read(104)
        if (len(h) != 104 or h[:4] != b'QFI\xfb' or struct.unpack_from('>I', h, 4)[0] != 3
                or struct.unpack_from('>Q', h, 24)[0] != size or struct.unpack_from('>Q', h, 72)[0] & 4):
            raise SystemExit("Invalid Snow Leopard save disk")
        offset, length = struct.unpack_from('>QI', h, 8)
        if not 104 <= offset <= 65536 or length != len(os.fsencode(image)):
            raise SystemExit("Unexpected Snow Leopard backing file")
        stream.seek(offset)
        if stream.read(length) != os.fsencode(image):
            raise SystemExit("Snow Leopard save belongs to a different disk")
    # Pin both nodes, including the read-only base, without following paths
    # from either header. The overlay remains usable by qcow2 recovery tools.
    base = {'driver': 'qcow2', 'read-only': True, 'backing': None,
            'file': {'driver': 'file', 'read-only': True, 'filename': str(image)}}
    target = {'driver': 'qcow2', 'node-name': 'target', 'backing': base,
              'file': {'driver': 'file', 'filename': str(overlay)}}
    print('Saved Snow Leopard changes:', save, flush=True)
    return ['-blockdev', json.dumps(target, ensure_ascii=False)]


def target_args(work, stack=None):
    """Attach only a new image, or an explicitly selected standalone QCOW2."""
    size = os.environ.get('PT_NEW_DISK_GIB')
    existing = os.environ.get('PT_TARGET')
    snapshot = os.environ.get('PT_SNAPSHOT', '0')
    keep = os.environ.get('PT_SAVE_CHANGES', '0')
    if keep not in ('0', '1') or (keep == '1' and snapshot != '1'):
        raise SystemExit("PT_SAVE_CHANGES=1 requires an installed snapshot")
    if snapshot not in ('0', '1') or (snapshot == '1' and not existing):
        raise SystemExit("PT_SNAPSHOT=1 requires PT_TARGET")
    if size and existing:
        raise SystemExit("Choose PT_NEW_DISK_GIB or PT_TARGET, not both")
    if not size and not existing:
        return []
    if size:
        if not size.isascii() or not size.isdigit() or len(size) > 4 or not 1 <= int(size) <= 2048:
            raise SystemExit("PT_NEW_DISK_GIB must be an integer from 1 through 2048")
        root = require_nonboot(work.parent)
        folder = Path(tempfile.mkdtemp(prefix='snow-target-', dir=root))
        image = folder / 'Snow.qcow2'
        subprocess.run([work / 'qemu-img', 'create', '-f', 'qcow2', image, size + 'G'],
                       check=True)
    else:
        image = Path(existing).expanduser()
    if image.is_symlink() or not image.is_file() or image.suffix != '.qcow2':
        raise SystemExit("PT_TARGET must be a regular .qcow2 file")
    image = require_nonboot(image)
    with image.open('rb') as stream:
        header = stream.read(104)
    if len(header) != 104 or header[:4] != b'QFI\xfb':
        raise SystemExit("Invalid QCOW2 header")
    version, backing = struct.unpack_from('>IQ', header, 4)
    # Reject backing chains and external data files (v3 incompatible bit 2).
    if version not in (2, 3) or backing or (version == 3 and struct.unpack_from('>Q', header, 72)[0] & 4):
        raise SystemExit("Only standalone QCOW2 images are supported")
    if keep == '1':
        return saved_target(work, image, header, stack) + [
            '-device', 'ide-hd,drive=target,bus=ide.1,serial=PT-SNOW-01']
    options = 'snapshot=on,' if snapshot == '1' else ''
    print('Temporary SATA snapshot:' if options else 'Writable SATA target:', image, flush=True)
    return ['-drive', 'if=none,id=target,format=qcow2,' + options + 'file=' + str(image).replace(',', ',,'),
            '-device', 'ide-hd,drive=target,bus=ide.1,serial=PT-SNOW-01']


if __name__ == '__main__':
    if sys.argv[1:] == ['--platform-id']:
        identity = platform_id(os.environ['PT_TARGET'])
        print(','.join(str(b) for b in identity.bytes), 'PT' + identity.hex[:10].upper())
    else:
        print(tempfile.mkdtemp(prefix='intel-', dir=vm_root()))
