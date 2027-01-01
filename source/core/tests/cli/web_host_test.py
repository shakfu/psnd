#!/usr/bin/env python3
"""Tests for `psnd --web`: access control, the page, and one WebSocket session.

Usage: web_host_test.py PSND_BINARY

Uses only the standard library and only the network interface, so the tests do
not depend on which HTTP library the host is built on.
"""

import base64
import json
import os
import re
import socket
import struct
import subprocess
import sys
import unittest
import urllib.error
import urllib.request

PSND = ""


class WebSocket:
    """Minimal client: short masked text frames out, unfragmented frames in."""

    def __init__(self, port, query="", origin=None, host=None):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
        key = base64.b64encode(os.urandom(16)).decode()
        lines = [
            f"GET /ws{query} HTTP/1.1",
            f"Host: {host or f'127.0.0.1:{port}'}",
            "Upgrade: websocket",
            "Connection: Upgrade",
            "Sec-WebSocket-Version: 13",
            f"Sec-WebSocket-Key: {key}",
        ]
        if origin:
            lines.append(f"Origin: {origin}")
        self.sock.sendall(("\r\n".join(lines) + "\r\n\r\n").encode())
        self.file = self.sock.makefile("rb")
        self.status = int(self.file.readline().split()[1])
        while self.file.readline().strip():
            pass

    def send(self, obj):
        data = json.dumps(obj).encode()
        assert len(data) < 126
        self.sock.sendall(bytes([0x81, 0x80 | len(data)]) + bytes(4) + data)

    def recv(self):
        size = self.file.read(2)[1] & 0x7F
        if size == 126:
            size = struct.unpack(">H", self.file.read(2))[0]
        elif size == 127:
            size = struct.unpack(">Q", self.file.read(8))[0]
        return json.loads(self.file.read(size))

    def close(self):
        self.file.close()
        self.sock.close()


class WebHostTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            cls.port = s.getsockname()[1]
        cls.proc = subprocess.Popen(
            [PSND, "--web", "--web-port", str(cls.port)],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            text=True,
        )
        cls.addClassCleanup(cls.stop)
        seen = []
        for line in cls.proc.stderr:
            seen.append(line)
            match = re.search(r"http://\S+/\?token=(\w+)", line)
            if match:
                cls.token = match[1]
                return
        raise RuntimeError("psnd printed no URL:\n" + "".join(seen))

    @classmethod
    def stop(cls):
        cls.proc.terminate()
        cls.proc.wait(timeout=10)
        cls.proc.stderr.close()

    def get(self, path):
        url = f"http://127.0.0.1:{self.port}{path}"
        try:
            with urllib.request.urlopen(url, timeout=10) as r:
                return r.status, r.headers, r.read().decode()
        except urllib.error.HTTPError as e:
            with e:
                return e.code, e.headers, e.read().decode()

    def websocket(self, *args, **kwargs):
        ws = WebSocket(self.port, *args, **kwargs)
        self.addCleanup(ws.close)
        return ws

    def bad_queries(self):
        wrong = ("A" if self.token[0] != "A" else "B") + self.token[1:]
        return ["", "?token=", f"?token={wrong}", f"?token={self.token[:-1]}",
                f"?token={self.token}A"]

    def test_requests_without_the_token_are_refused(self):
        for path in ("/", "/ws", "/xterm.js", "/unknown"):
            for query in self.bad_queries():
                with self.subTest(path=path, query=query):
                    self.assertEqual(self.get(path + query)[0], 403)

    def test_websocket_without_the_token_is_refused(self):
        for query in self.bad_queries():
            with self.subTest(query=query):
                self.assertEqual(self.websocket(query).status, 403)

    def test_websocket_from_another_origin_is_refused(self):
        for origin in ("http://example.test", "null",
                       f"http://127.0.0.1:{self.port + 1}"):
            with self.subTest(origin=origin):
                ws = self.websocket(f"?token={self.token}", origin)
                self.assertEqual(ws.status, 403)

    def test_websocket_with_another_host_name_is_refused(self):
        # DNS rebinding: the attacker's name resolves to 127.0.0.1.
        host = f"example.test:{self.port}"
        for origin in (None, f"http://{host}"):
            with self.subTest(origin=origin):
                ws = self.websocket(f"?token={self.token}", origin, host)
                self.assertEqual(ws.status, 403)

    def test_websocket_from_the_localhost_name(self):
        name = f"localhost:{self.port}"
        ws = self.websocket(f"?token={self.token}", f"http://{name}", name)
        self.assertEqual(ws.status, 101)

    def test_second_server_on_the_port_fails(self):
        second = subprocess.run(
            [PSND, "--web", "--web-port", str(self.port)],
            stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=20)
        self.assertNotEqual(second.returncode, 0)
        self.assertIn(f"port {self.port}", second.stderr)

    def test_page_is_complete_and_not_cached(self):
        status, headers, page = self.get(f"/?token={self.token}")
        self.assertEqual(status, 200)
        self.assertEqual(headers["Cache-Control"], "no-store")
        self.assertEqual(headers["Referrer-Policy"], "no-referrer")
        # A separate file would be requested without the token.
        self.assertNotRegex(page, r"<script[^>]+src=|<link[^>]+href=")
        # xterm.css, xterm.js and the addon must not close their own tag.
        self.assertEqual(page.count("</style"), 2)
        self.assertEqual(page.count("</script"), 3)
        self.assertGreater(len(page), 250_000)
        self.assertTrue(page.rstrip().endswith("</html>"))

    def test_unknown_path_with_the_token(self):
        for path in ("/unknown", "/api/run", "/xterm.js"):
            with self.subTest(path=path):
                self.assertEqual(self.get(f"{path}?token={self.token}")[0], 404)

    def test_typed_text_reaches_the_editor(self):
        ws = self.websocket(f"?token={self.token}",
                            f"http://127.0.0.1:{self.port}")
        self.assertEqual(ws.status, 101)
        self.assertEqual(ws.recv()["type"], "update")
        for char in "izqj":
            ws.send({"cmd": "event", "type": "key", "code": ord(char),
                     "modifiers": 0})
            view = ws.recv()["viewmodel"]
        text = "".join(seg["text"] for seg in view["rows_content"][0]["segments"])
        self.assertEqual(text, "zqj")


if __name__ == "__main__":
    PSND = sys.argv.pop(1)
    unittest.main(verbosity=2)
