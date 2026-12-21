#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run a private TCP fixture for the native Snow Leopard guest probe."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import threading
import time


def serve(listener, complete):
    try:
        for _ in range(15):
            conn, _addr = listener.accept()
            with conn:
                conn.settimeout(10)
                request = b''
                while b'\r\n\r\n' not in request and len(request) < 1024:
                    part = conn.recv(1024)
                    if not part:
                        return
                    request += part
                if request != b'GET /snow HTTP/1.0\r\nHost: 192.0.2.1\r\n\r\n':
                    return
                time.sleep(0.02)  # let the guest idle before the short response
                conn.sendall(b'HTTP/1.0 200 OK\r\nContent-Length: 7\r\n\r\nPtolemy')
        complete.set()
    except OSError:
        return


def main():
    if len(sys.argv) != 5:
        sys.exit("usage: test-snow-network.py build-dir disk.qcow2 mach_kernel Extensions.mkext")
    build = Path(sys.argv[1]).resolve()
    complete = threading.Event()
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        threading.Thread(target=serve, args=(listener, complete), daemon=True).start()
        env = dict(os.environ, PT_SNOW_TEST_PORT=str(listener.getsockname()[1]))
        env.pop('PT_XNU_OVERLAY', None)
        run = subprocess.run([build/'ptolemy-xnu139', '--check-network', *sys.argv[2:],
                              build/'guest-network-http'], env=env, timeout=180)
        if run.returncode or not complete.is_set():
            sys.exit("FAIL native Ethernet fixture")
    print("PASS local fixture received 15 exact guest requests")


if __name__ == '__main__':
    main()
