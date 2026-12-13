"""Opt-in, read-only HTTP proxy for public pages on explicitly named HTTPS hosts."""
import argparse
from contextlib import contextmanager
import os
from threading import Thread
from http.server import BaseHTTPRequestHandler, HTTPServer
import re
import subprocess
from urllib.parse import urlsplit


def destination(url, hosts):
    if len(url) > 4096 or any(ord(c) < 33 or ord(c) > 126 or c == '\\' for c in url):
        raise ValueError
    parts = urlsplit(url)
    if parts.scheme != 'http' or parts.netloc.lower() not in hosts or parts.fragment:
        raise ValueError
    return parts._replace(scheme='https').geturl()


class Web(BaseHTTPRequestHandler):
    timeout = 10

    def log_message(self, *args):
        pass  # Keep guest URLs out of the log.

    def extra_headers(self, body):
        pass  # Test probes can verify the response without logging other traffic.

    def do_GET(self):
        try:
            target = destination(self.path, self.server.hosts)
        except ValueError:
            return self.send_error(403)
        # Ignore all guest headers, credentials and cookies. Keep the host's
        # managed network settings and certificate validation. Never redirect.
        try:
            out = subprocess.run(['/usr/bin/curl', '-q', '-gsS', '--proto', '=https',
                                  '--max-time', '15', '--max-filesize', '4194304',
                                  '-w', '\n%{response_code}\n%{content_type}', target],
                                 stdout=subprocess.PIPE, timeout=20, check=True).stdout
            body, status, mime = out.rsplit(b'\n', 2)
            if status != b'200' or len(body) > 4194304:
                return self.send_error(502)
        except (subprocess.SubprocessError, ValueError):
            return self.send_error(502)
        self.send_response(200)
        if not re.fullmatch(rb'[ -~]{1,160}', mime):
            mime = b'application/octet-stream'
        self.send_header('Content-Type', mime.decode('ascii'))
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        self.extra_headers(body)
        self.end_headers()
        self.wfile.write(body)
        print(f'HTTPS upstream returned {len(body)} bytes', flush=True)


def valid_hosts(hosts):
    return all(len(host) <= 253 and re.fullmatch(
        r'(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.)+[a-z]{2,63}', host) for host in hosts)


@contextmanager
def vm_proxy():
    """Own the proxy only for the lifetime of an explicitly opted-in NAT boot."""
    names = os.environ.get('PT_WEB_HOSTS')
    if names is None and 'PT_WEB_PORT' not in os.environ:
        yield None
        return
    if os.environ.get('PT_NETWORK') != 'nat' or not names or not valid_hosts(names.split(',')):
        raise SystemExit('PT_WEB_HOSTS needs PT_NETWORK=nat and comma-separated lowercase domains')
    port = os.environ.get('PT_WEB_PORT', '0')
    if not re.fullmatch('[0-9]{1,5}', port) or not (int(port) == 0 or 1024 <= int(port) <= 65535):
        raise SystemExit('PT_WEB_PORT must be 0 or 1024 through 65535')
    with HTTPServer(('127.0.0.1', int(port)), Web) as server:
        server.hosts = set(names.split(','))
        thread = Thread(target=server.serve_forever, args=(0.1,), name='guest-web')
        thread.start()
        try:
            print(f'Public GET proxy 10.0.2.2:{server.server_port} for {names}', flush=True)
            yield server.server_port
        finally:
            server.shutdown()
            thread.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('hosts', nargs='+')
    parser.add_argument('--port', type=int, default=0)
    parser.add_argument('--once', action='store_true')
    args = parser.parse_args()
    if not valid_hosts(args.hosts):
        parser.error('Supply exact lowercase domain names without ports or paths')
    with HTTPServer(('127.0.0.1', args.port), Web) as server:
        server.hosts = set(args.hosts)
        print(f'Guest HTTP proxy 10.0.2.2:{server.server_port}', flush=True)
        if args.once:
            server.timeout = 300
            server.handle_request()
        else:
            server.serve_forever()
