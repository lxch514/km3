import hashlib
import importlib.util
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location("km3_ingress", Path(__file__).with_name("nginx-include.py"))
ingress = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ingress)
ORIGINAL = b"events {}\nhttp {\n    ssl_protocols TLSv1.2 TLSv1.3;\n    server {\n        listen 80;\n        server_name old.example;\n    }\n    server {\n        listen 443 ssl;\n        server_name old.example;\n    }\n}\n"


class IngressTests(unittest.TestCase):
    def test_only_one_exact_include_line_added(self):
        with patch.object(ingress, "ORIGINAL", hashlib.sha256(ORIGINAL).hexdigest()):
            result = ingress.candidate(ORIGINAL, 2, 12)
        self.assertEqual(result.replace(ingress.INCLUDE, b"", 1), ORIGINAL)
        self.assertEqual(result.count(ingress.INCLUDE), 1)

    def test_include_follows_legacy_default_servers(self):
        with patch.object(ingress, "ORIGINAL", hashlib.sha256(ORIGINAL).hexdigest()):
            result = ingress.candidate(ORIGINAL, 2, 12)
        prefix, suffix = result.split(ingress.INCLUDE)
        self.assertEqual(prefix, ORIGINAL[:ORIGINAL.rfind(b"}\n")])
        self.assertEqual(suffix, b"}\n")
        self.assertIn(b"listen 80;", prefix)
        self.assertIn(b"listen 443 ssl;", prefix)
        self.assertEqual(result.split(b"listen 80;", 1)[0], ORIGINAL.split(b"listen 80;", 1)[0])
        self.assertEqual(result.split(b"listen 443 ssl;", 1)[0], ORIGINAL.split(b"listen 443 ssl;", 1)[0])
        self.assertNotIn(b"default_server", result)

    def test_https_tls13_guard_preserves_http_challenge_and_legacy_defaults(self):
        template = Path(__file__).with_name("nginx-https.conf").read_text()
        http_server, https_server = template.split("\nserver {\n    listen 443 ssl;", 1)
        guard = '    if ($ssl_protocol != "TLSv1.3") {\n        return 426;\n    }\n'
        server_settings = https_server.split("\n    location ", 1)[0]
        self.assertIn("server_name km3.robot.klnzz.com;", server_settings)
        self.assertIn("ssl_protocols TLSv1.3;", server_settings)
        self.assertIn(guard, server_settings)
        self.assertEqual(template.count(guard), 1)
        self.assertNotIn(guard, http_server)
        self.assertIn("location ^~ /.well-known/acme-challenge/ {", http_server)
        self.assertIn("location / { return 308 https://km3.robot.klnzz.com$request_uri; }", http_server)
        self.assertNotIn("default_server", template)
        with patch.object(ingress, "ORIGINAL", hashlib.sha256(ORIGINAL).hexdigest()):
            legacy_with_include = ingress.candidate(ORIGINAL, 2, 12)
        self.assertEqual(legacy_with_include.replace(ingress.INCLUDE, b"", 1), ORIGINAL)
        self.assertIn(b"ssl_protocols TLSv1.2 TLSv1.3;", legacy_with_include)

    def test_rejects_wrong_http_closing_line(self):
        with patch.object(ingress, "ORIGINAL", hashlib.sha256(ORIGINAL).hexdigest()):
            for end_line in [0, 2, 7, 11, 13]:
                with self.subTest(end_line=end_line):
                    with self.assertRaises(ValueError):
                        ingress.candidate(ORIGINAL, 2, end_line)

    def test_rejects_stale_hash_wrong_line_or_multiple_http(self):
        with self.assertRaises(ValueError):
            ingress.candidate(ORIGINAL, 2, 12)
        with patch.object(ingress, "ORIGINAL", hashlib.sha256(ORIGINAL).hexdigest()):
            with self.assertRaises(ValueError):
                ingress.candidate(ORIGINAL, 1, 12)
        multiple = ORIGINAL + b"http {\n}\n"
        with patch.object(ingress, "ORIGINAL", hashlib.sha256(multiple).hexdigest()):
            with self.assertRaises(ValueError):
                ingress.candidate(multiple, 2, 14)

    def test_same_inode_shorter_restore_preserves_bytes(self):
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / "nginx.conf"
            target.write_bytes(ORIGINAL)
            fd = os.open(target, os.O_RDWR)
            try:
                info = os.fstat(fd)
                ingress.replace_same_inode(fd, info, ORIGINAL + b"# added\n")
                ingress.replace_same_inode(fd, info, ORIGINAL)
                self.assertEqual(target.stat().st_ino, info.st_ino)
                self.assertEqual(target.read_bytes(), ORIGINAL)
            finally:
                os.close(fd)


if __name__ == "__main__":
    unittest.main()
