"""Keep disposable Intel VM state on the project volume or another non-boot volume."""
import os
from pathlib import Path
import tempfile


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


if __name__ == '__main__':
    print(tempfile.mkdtemp(prefix='intel-', dir=vm_root()))
