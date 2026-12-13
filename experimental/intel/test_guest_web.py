"""Local tests for guest web requests. Never connect to a remote host."""
import hashlib
import os
import socket
from http.client import HTTPConnection
from http.server import HTTPServer
from pathlib import Path
import runpy
import subprocess
import tempfile
from threading import Thread
import unittest
from unittest.mock import patch

from guest_web import Web, vm_proxy


probe = runpy.run_path(str(Path(__file__).with_name('test-guest-http.py')))


class GuestWebTests(unittest.TestCase):
    def request(self, method, path, output=b'contents\n200\ntext/plain', handler=Web):
        with HTTPServer(('127.0.0.1', 0), handler) as server:
            server.hosts = {'example.org', 'chatgpt.com'}
            server.timeout = 2
            with patch('subprocess.run') as curl:
                curl.return_value.stdout = output
                thread = Thread(target=server.handle_request)
                thread.start()
                conn = HTTPConnection('127.0.0.1', server.server_port, timeout=2)
                try:
                    conn.request(method, path, headers={'Cookie': 'guest-cookie', 'Authorization': 'guest-auth'})
                    response = conn.getresponse()
                    self.digest = response.getheader('X-Ptolemy-SHA256')
                    body = response.read()
                    return response.status, body, curl
                finally:
                    conn.close()
                    thread.join()

    @patch.dict(os.environ, {}, clear=True)
    def test_proxy_requires_explicit_nat_and_hosts(self):
        with vm_proxy() as port:
            self.assertIsNone(port)
        for settings in [dict(PT_WEB_PORT='45000'), dict(PT_WEB_HOSTS='example.org'),
                         dict(PT_NETWORK='isolated', PT_WEB_HOSTS='example.org'),
                         dict(PT_NETWORK='nat', PT_WEB_HOSTS='example.org,*.test'),
                         dict(PT_NETWORK='nat', PT_WEB_HOSTS='-bad.org'),
                         dict(PT_NETWORK='nat', PT_WEB_HOSTS='example.org', PT_WEB_PORT='65536')]:
            with patch.dict(os.environ, settings), self.assertRaises(SystemExit), vm_proxy():
                self.fail('invalid proxy settings accepted')

    @patch.dict(os.environ, {'PT_NETWORK': 'nat', 'PT_WEB_HOSTS': 'example.org,example.net'}, clear=True)
    def test_vm_proxy_lifetime(self):
        with patch('subprocess.run') as curl:
            curl.return_value.stdout = b'test\n200\ntext/plain'
            with vm_proxy() as port:
                for host, status in [('example.net', 200), ('elsewhere.org', 403), ('example.org', 200)]:
                    conn = HTTPConnection('127.0.0.1', port, timeout=2)
                    try:
                        conn.request('GET', f'http://{host}/')
                        self.assertEqual(conn.getresponse().status, status)
                    finally:
                        conn.close()
                self.assertEqual(curl.call_count, 2)
            with self.assertRaises(ConnectionRefusedError):
                socket.create_connection(('127.0.0.1', port), timeout=1).close()

    def test_cfnetwork_binary(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = probe['build'](tmp, 55000)
            links = subprocess.check_output(['otool', '-L', exe], text=True)
            self.assertIn('CoreServices.framework/Versions/A/Frameworks/CFNetwork.framework', links)
            self.assertIn('LC_UNIXTHREAD', subprocess.check_output(['otool', '-l', exe], text=True))

            native = probe['build'](tmp, 0)
            self.assertIn('_getaddrinfo', subprocess.check_output(['nm', '-u', native], text=True))

    def test_probe_path_and_digest(self):
        url = 'http://chatgpt.com/robots.txt'
        status, body, _ = self.request('GET', url, handler=probe['Probe'])
        self.assertEqual(status, 200)
        self.assertEqual(self.digest, hashlib.sha256(body).hexdigest())
        status, _, curl = self.request('GET', url + '?other', handler=probe['Probe'])
        self.assertEqual(status, 403)
        curl.assert_not_called()

    def test_guest_headers_are_not_forwarded(self):
        status, body, curl = self.request('GET', 'http://example.org/a?q=1')
        self.assertEqual((status, body), (200, b'contents'))
        self.assertIsNone(self.digest)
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
