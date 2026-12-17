"""Copy files over the private helper link or insert an explicit disk image."""
import hashlib
import os
import re
import time
from snow_clip import CHUNK, HEADER
from pathlib import Path
import shutil
import stat
import subprocess
import zipfile

IMAGES = {'.dmg', '.iso', '.toast', '.cdr', '.img', '.raw'}
OPTICAL = {'.toast', '.iso', '.cdr'}
TRAY = 'pt-disc'


def attach(monitor, path, name, optical=False):
    # Some SMB servers reject QEMU's byte-range locks when the device
    # claims its node. Retry only unsupported locking on read-only media.
    for locking in ({}, {'locking': 'off'}):
        created = inserted = False
        try:
            monitor.command('blockdev-add', **{
                'node-name': name, 'driver': 'dmg' if path.suffix.lower() == '.dmg' else 'raw',
                'read-only': True, 'file': {'driver': 'file', 'filename': str(path),
                                            'read-only': True, **locking}})
            created = True
            if optical:
                monitor.command('blockdev-open-tray', id=TRAY)
                monitor.command('blockdev-insert-medium', id=TRAY, **{'node-name': name})
                inserted = True
                monitor.command('blockdev-close-tray', id=TRAY)
            else:
                monitor.command('device_add', driver='usb-storage', bus='usb.0', drive=name,
                                id='usb-'+name, serial=name, removable=True)
            return
        except ValueError as exc:
            if inserted:
                monitor.command('blockdev-remove-medium', id=TRAY)
            if created:
                monitor.command('blockdev-del', **{'node-name': name})
            error = exc.args[0] if exc.args else None
            if (locking or not isinstance(error, dict) or not re.fullmatch(
                    r'Failed to lock byte \d+: Operation not supported', error.get('desc', ''))):
                raise


class KeepArchive(ValueError):
    """Finder can restore Mac bundles and ambiguous names in the guest."""


def unpack(archive, target):
    with zipfile.ZipFile(archive) as z:
        files = z.infolist()
        if len(files) > 65536 or sum(f.file_size for f in files) > 4*1024**3:
            raise ValueError('ZIP exceeds 4 GiB or 65536 entries')
        # Validate the entire directory before creating anything on the host.
        bundled = False
        for entry in files:
            rel = Path(entry.filename)
            mode = stat.S_IFMT(entry.external_attr >> 16)
            if (not rel.parts or rel.is_absolute() or '..' in rel.parts
                    or mode not in (0, stat.S_IFREG, stat.S_IFDIR, stat.S_IFLNK)):
                raise ValueError('Unsafe ZIP path or special file')
            bundled |= mode == stat.S_IFLNK
        if bundled:
            raise KeepArchive('ZIP contains links')
        for entry in files:
            rel = Path(entry.filename)
            # Finder stores AppleDouble records separately. Extracting them on
            # exFAT can collide with sidecars created by the host filesystem.
            if rel.parts[0] == '__MACOSX' and (entry.is_dir() or rel.name.startswith('._')):
                continue
            dest = target / rel
            if entry.is_dir():
                dest.mkdir(parents=True, exist_ok=True)
            else:
                dest.parent.mkdir(parents=True, exist_ok=True)
                with z.open(entry) as src, dest.open('xb') as out:
                    shutil.copyfileobj(src, out)
                if entry.external_attr >> 16 & 0o111:
                    dest.chmod(0o700)


def prepare(paths, folder):
    if not paths or any(not p.is_absolute() or p.is_symlink() or not (p.is_file() or p.is_dir())
                        for p in paths):
        raise ValueError('Drop regular files or folders')
    single = paths[0] if len(paths) == 1 else None
    if single and single.is_file() and single.suffix.lower() in IMAGES:
        return single
    stage = folder / 'files'
    stage.mkdir()
    if single and single.is_file() and single.suffix.lower() == '.zip':
        try:
            unpack(single, stage)
            if not any(stage.iterdir()):
                raise KeepArchive('No standalone files')
        except (KeepArchive, FileExistsError, NotADirectoryError, IsADirectoryError):
            # Never overwrite a real duplicate or expose a partial extraction.
            shutil.rmtree(stage)
            stage.mkdir()
            shutil.copyfile(single, stage / single.name)
    else:
        for source in paths:
            dest = stage / source.name
            if source.is_dir():
                if stage.resolve().is_relative_to(source.resolve()):
                    raise ValueError('Cannot drop a folder containing the VM workspace')
                shutil.copytree(source, dest, symlinks=True)
                if any(p.is_symlink() for p in dest.rglob('*')):
                    raise ValueError('Folder contains symbolic links')
            else:
                with source.open('rb') as src, dest.open('xb') as out:
                    shutil.copyfileobj(src, out)
    image = folder / 'exchange.iso'
    subprocess.run(['hdiutil', 'makehybrid', '-o', image, stage, '-hfs', '-iso', '-joliet',
                    '-default-volume-name', 'Ptolemy'], stdout=subprocess.DEVNULL, check=True)
    shutil.rmtree(stage)
    return image


def desktop_source(path, folder):
    """Follow the PPC convention. Preserve archives, pack directories as .tar."""
    if not path.is_absolute() or path.is_symlink():
        raise ValueError('Drop a regular file or folder')
    name = path.name
    if path.is_dir():
        if folder.resolve().is_relative_to(path.resolve()):
            raise ValueError('Cannot drop a folder containing the VM workspace')
        archive = folder / 'folder.tar'
        subprocess.run(['/usr/bin/tar', '--no-xattrs', '--format', 'gnutar', '-cf', archive,
                        '-C', path.parent, '--', name], check=True,
                       env={**os.environ, 'COPYFILE_DISABLE': '1'})
        name += '.tar'
        path = archive
    if not path.is_file() or not name or ':' in name or len(name.encode()) > 255:
        raise ValueError('Drop a regular file or folder with a valid Mac filename')
    return path, name


class Transfer:
    """Bounded sliding window. Only the host selects files, never the guest."""
    def __init__(self, path, name, link):
        self.link = link
        self.name = name
        self.seq = int.from_bytes(os.urandom(4), 'big') or 1
        self.digest = hashlib.sha256()
        self.acked = -1
        self.sent = self.hashed = 0
        self.retry = 0
        self.deadline = time.monotonic() + 30
        self.done = self.failed = False
        self.source = os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), 'rb')
        info = os.fstat(self.source.fileno())
        self.total = info.st_size
        if not stat.S_ISREG(info.st_mode) or self.total > 0xffffffff:
            self.source.close()
            raise ValueError('Drop a regular file smaller than 4 GiB')

    def reply(self, payload):
        if len(payload) != HEADER.size:
            return
        kind, seq, offset, total = HEADER.unpack(payload)
        if seq != self.seq or total != self.total:
            return
        if kind == b'FERR':
            self.failed = True
        elif kind == b'SAVE' and self.acked == total:
            self.done = True
        elif (kind == b'NEXT' and self.acked < offset <= self.sent
              and (offset == total or offset % CHUNK == 0)):
            self.acked = offset
            self.deadline = time.monotonic() + 30
            self.retry = time.monotonic() + 0.15 if offset < self.sent else 0

    def packet(self, kind, offset, body):
        self.link.udp(48521, self.link.port, HEADER.pack(kind, self.seq, offset, self.total) + body)

    def pump(self):
        now = time.monotonic()
        if self.failed or now > self.deadline:
            raise ValueError('File transfer failed. Check guest space and reopen Ptolemy Clipboard.')
        if self.acked < 0 or self.acked == self.total:
            if now >= self.retry:
                if self.acked < 0:
                    self.packet(b'FILE', 0, self.name.encode())
                else:
                    self.packet(b'HASH', self.total, self.digest.digest())
                self.retry = now + 0.3
            return
        if self.sent > self.acked and now >= self.retry:
            self.sent = self.acked
            self.source.seek(self.sent)
        end = min(self.total, self.acked + 24 * CHUNK)
        while self.sent < end:
            n = min(CHUNK, end - self.sent)
            data = self.source.read(n)
            if len(data) != n:
                raise ValueError('Dropped file changed during transfer')
            if self.sent == self.hashed:
                self.digest.update(data)
                self.hashed += n
            if self.sent == self.acked:
                self.retry = now + 0.15
            self.packet(b'DATA', self.sent, data)
            self.sent += n


class Drops:
    def __init__(self, work, notify, clip=None):
        self.clip = clip
        self.queue = []
        self.transfer = None
        self.next_status = 0
        self.wait_until = 0
        from concurrent.futures import ThreadPoolExecutor
        self.work = work
        self.notify = notify
        self.pool = ThreadPoolExecutor(max_workers=1)
        self.job = None
        self.mounted = []
        self.disc = None
        self.retiring = None

    def submit(self, paths, insert=False):
        if not paths:
            return
        if self.job or self.retiring or self.transfer or self.wait_until:
            self.notify('error', 'Wait for the current transfer to finish')
        elif insert:
            if len(paths) != 1 or paths[0].suffix.lower() not in IMAGES or not paths[0].is_file():
                self.notify('error', 'Insert one disk image')
                return
            self.insert(paths)
        elif not self.clip:
            self.notify('error', 'Enable “Share text and receive files” at startup to copy to the Desktop.')
        else:
            self.queue = list(paths)
            if self.clip.can_drop():
                self.start_file()
            else:
                self.wait_until = time.monotonic() + 90
                self.next_status = 0

    def start_file(self):
        import tempfile
        self.inserting = False
        self.folder = Path(tempfile.mkdtemp(prefix='drop-', dir=self.work))
        self.job = self.pool.submit(desktop_source, self.queue.pop(0), self.folder)
        self.notify('status', 'Preparing Desktop copy…')

    def insert(self, paths):
        import tempfile
        self.inserting = True
        self.folder = Path(tempfile.mkdtemp(prefix='drop-', dir=self.work))
        self.job = self.pool.submit(prepare, paths, self.folder)
        self.notify('status', 'Preparing read-only media…')

    def mount(self, monitor, image):
        # Finder opens the virtual tray on eject. Release that backing node
        # before inserting the next disc, even at the six-volume limit.
        if self.disc is not None and any(
                d.get('qdev') == TRAY and d.get('tray_open') for d in monitor.command('query-block')):
            monitor.command('blockdev-remove-medium', id=TRAY)
            monitor.command('blockdev-del', **{'node-name': self.disc.name})
            self.mounted.remove(self.disc)
            shutil.rmtree(self.disc, ignore_errors=True)
            self.disc = None
        if len(self.mounted) >= 6:
            raise ValueError('Eject a volume in Snow Leopard and disconnect the last drop')
        optical = (os.environ.get('PT_DISC_TRAY') == '1' and self.disc is None
                   and image.suffix.lower() in OPTICAL and image.stat().st_size % 2048 == 0)
        attach(monitor, image, self.folder.name, optical)
        if optical:
            self.disc = self.folder
        self.mounted.append(self.folder)
        self.notify('status', f'Inserted {image.name} read-only')

    def disconnect(self, monitor):
        if not self.mounted or self.retiring or self.job or self.transfer or self.wait_until:
            self.notify('error', 'No available drop to disconnect')
            return
        folder = self.mounted[-1]
        try:
            if folder == self.disc:
                monitor.command('blockdev-open-tray', id=TRAY)
                monitor.command('blockdev-remove-medium', id=TRAY)
                self.disc = None
            else:
                monitor.command('device_del', id='usb-'+folder.name)
        except ValueError as exc:
            self.notify('error', str(exc))
            return
        self.retiring = self.mounted.pop()

    def end_file(self):
        if self.transfer:
            self.transfer.source.close()
            self.transfer = self.clip.transfer = None
        shutil.rmtree(self.folder, ignore_errors=True)

    def poll(self, monitor):
        if self.wait_until:
            now = time.monotonic()
            if now > self.wait_until:
                self.wait_until = 0
                self.queue.clear()
                self.notify('error', 'Desktop copy expired. Start Ptolemy Clipboard and drop again.')
            elif self.clip.can_drop():
                self.wait_until = 0
                self.start_file()
            elif now >= self.next_status:
                self.next_status = now + 5
                self.notify('status', 'Open Ptolemy Clipboard on PTCLIP in Snow Leopard to finish copying.')
            return
        if self.transfer:
            file = self.transfer
            try:
                if file.done:
                    self.end_file()
                    if self.queue:
                        self.start_file()
                    else:
                        self.notify('status', 'Copied to the Snow Leopard Desktop')
                else:
                    file.pump()
                    if time.monotonic() >= self.next_status:
                        self.next_status = time.monotonic() + 1
                        percent = 100 * max(0, file.acked) // max(1, file.total)
                        self.notify('status', f'Copying {file.name} to Desktop • {percent}%')
            except (OSError, ValueError) as exc:
                self.end_file()
                self.queue.clear()
                self.notify('error', str(exc))
            return
        if self.retiring:
            try:
                monitor.command('blockdev-del', **{'node-name': self.retiring.name})
            except ValueError:
                return  # USB deletion can be asynchronous.
            shutil.rmtree(self.retiring, ignore_errors=True)
            self.retiring = None
            self.notify('status', 'Last drop disconnected')
        if self.job and self.job.done():
            try:
                result = self.job.result()
                if isinstance(result, tuple):
                    self.transfer = self.clip.transfer = Transfer(*result, self.clip)
                else:
                    self.mount(monitor, result)
            except Exception as exc:
                shutil.rmtree(self.folder, ignore_errors=True)
                error = exc.args[0] if exc.args else None
                detail = error.get('desc', str(exc)) if isinstance(error, dict) else str(exc)
                self.notify('media-error' if self.inserting else 'error', detail)
                self.queue.clear()
            self.job = None

    def close(self):
        self.pool.shutdown()
        if self.transfer or self.job:
            self.end_file()
