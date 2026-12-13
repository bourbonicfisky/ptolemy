#!/bin/sh
# Deliver only the two freshly built executables, without altering the installer.
set -eu
cd "$(dirname "$0")"
work=$(sh build-guest-gl.sh)
trap 'rm -rf "$work"' EXIT
python3 - "$work" <<'PY'
from pathlib import Path
import socket
import sys

for name in ['guest-gl', 'guest-window']:
    payload = (Path(sys.argv[1]) / name).read_bytes()
    with socket.socket() as server:
        server.bind(('127.0.0.1', 0))
        server.listen(1)
        server.settimeout(240)
        port = server.getsockname()[1]
        print('In the disposable installer Terminal, run within four minutes', flush=True)
        print(f'cd /var/tmp && cat < /dev/tcp/10.0.2.2/{port} > {name} && chmod +x {name} && ./{name}', flush=True)
        client, _ = server.accept()
        with client:
            client.settimeout(10)
            client.sendall(payload)
            print(f'Sent {len(payload)} bytes for {name}', flush=True)
PY
