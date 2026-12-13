"""Opt-in, read-only HTTP proxy for public pages on explicitly named HTTPS hosts."""
import argparse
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


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('hosts', nargs='+')
    parser.add_argument('--port', type=int, default=0)
    parser.add_argument('--once', action='store_true')
    args = parser.parse_args()
    if any(not re.fullmatch(r'(?:[a-z0-9-]+\.)+[a-z]{2,63}', host) for host in args.hosts):
        parser.error('Supply exact lowercase domain names without ports or paths')
    with HTTPServer(('127.0.0.1', args.port), Web) as server:
        server.hosts = set(args.hosts)
        print(f'Guest HTTP proxy 10.0.2.2:{server.server_port}', flush=True)
        if args.once:
            server.timeout = 300
            server.handle_request()
        else:
            server.serve_forever()
