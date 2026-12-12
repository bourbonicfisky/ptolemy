"""Keep disposable Intel VM state on the project volume or another non-boot volume."""
import os
from pathlib import Path
import tempfile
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


def target_args(work):
    """Attach only a new image, or an explicitly selected standalone QCOW2."""
    size = os.environ.get('PT_NEW_DISK_GIB')
    existing = os.environ.get('PT_TARGET')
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
    print(f'Writable SATA target: {image}', flush=True)
    return ['-drive', 'if=none,id=target,format=qcow2,file=' + str(image).replace(',', ',,'),
            '-device', 'ide-hd,drive=target,bus=ide.1,serial=PT-SNOW-01']


if __name__ == '__main__':
    print(tempfile.mkdtemp(prefix='intel-', dir=vm_root()))
