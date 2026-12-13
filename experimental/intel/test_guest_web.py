"""Local tests for guest web requests. Never connect to a remote host."""
from http.client import HTTPConnection
from http.server import HTTPServer
from pathlib import Path
import runpy
from threading import Thread
import unittest
from unittest.mock import patch

web = runpy.run_path(str(Path(__file__).with_name('guest-web.py')))


class GuestWebTests(unittest.TestCase):
    def request(self, method, path, output=b'contents\n200\ntext/plain'):
        with HTTPServer(('127.0.0.1', 0), web['Web']) as server:
            server.hosts = {'example.org'}
            server.timeout = 2
            with patch('subprocess.run') as curl:
                curl.return_value.stdout = output
                thread = Thread(target=server.handle_request)
                thread.start()
                conn = HTTPConnection('127.0.0.1', server.server_port, timeout=2)
                try:
                    conn.request(method, path, headers={'Cookie': 'guest-cookie', 'Authorization': 'guest-auth'})
                    response = conn.getresponse()
                    body = response.read()
                    return response.status, body, curl
                finally:
                    conn.close()
                    thread.join()

    def test_guest_headers_are_not_forwarded(self):
        status, body, curl = self.request('GET', 'http://example.org/a?q=1')
        self.assertEqual((status, body), (200, b'contents'))
        args = curl.call_args.args[0]
        self.assertEqual(args[-1], 'https://example.org/a?q=1')
        self.assertNotIn('guest-cookie', str(args))
        self.assertNotIn('guest-auth', str(args))

    def test_other_hosts_and_methods_never_reach_curl(self):
        for url in ['http://example.org.bad/', 'http://example.org@other.org/',
                    'http://example.org:8080/', 'http://127.0.0.1/', '/local',
                    'https://example.org/', 'http://example.org/a#fragment']:
            status, _, curl = self.request('GET', url)
            self.assertEqual(status, 403)
            curl.assert_not_called()
        for method in ['POST', 'CONNECT']:
            status, _, curl = self.request(method, 'http://example.org/')
            self.assertEqual(status, 501)
            curl.assert_not_called()

    def test_redirect_is_not_followed(self):
        status, _, curl = self.request('GET', 'http://example.org/', b'unknown\n302\ntext/html')
        self.assertEqual(status, 502)
        self.assertEqual(curl.call_count, 1)
