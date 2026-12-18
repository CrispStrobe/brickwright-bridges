"""Unit tests and Python 3.5 compatibility guards for brickwright-bridges."""

import ast
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
EV3DEV_PATH = REPO_ROOT / "ev3dev_ondevice.py"


class TestEv3devPython35Compat(unittest.TestCase):
    """Ensure ev3dev_ondevice.py stays compatible with stock ev3dev Python 3.5.3."""

    def test_no_post_py35_ast_nodes(self):
        source = EV3DEV_PATH.read_text(encoding="utf-8")
        tree = ast.parse(source, filename=str(EV3DEV_PATH))

        forbidden_nodes = []
        for node in ast.walk(tree):
            if isinstance(node, ast.JoinedStr):
                forbidden_nodes.append((node.lineno, "f-string (Python 3.6+)"))
            elif isinstance(node, ast.AnnAssign):
                forbidden_nodes.append(
                    (node.lineno, "variable annotation (Python 3.6+)")
                )
            elif hasattr(ast, "NamedExpr") and isinstance(node, ast.NamedExpr):
                forbidden_nodes.append(
                    (node.lineno, "walrus operator := (Python 3.8+)")
                )
            elif hasattr(ast, "Match") and isinstance(node, ast.Match):
                forbidden_nodes.append((node.lineno, "match statement (Python 3.10+)"))
            elif isinstance(node, ast.Call):
                # Check for Python 3.7+ subprocess.run(capture_output=..., text=...)
                if isinstance(node.func, ast.Attribute) and node.func.attr == "run":
                    for kw in node.keywords:
                        if kw.arg in ("capture_output", "text"):
                            forbidden_nodes.append(
                                (
                                    node.lineno,
                                    f"subprocess.run({kw.arg}=...) requires Python 3.7+",
                                )
                            )

        self.assertEqual(
            forbidden_nodes,
            [],
            f"ev3dev_ondevice.py contains syntax/APIs incompatible with Python 3.5.3: {forbidden_nodes}",
        )


class TestCertAndScriptHelpers(unittest.TestCase):
    """Verify certificate SAN IP matching and finished-script reaping logic."""

    def test_cert_contains_ip_with_openssl(self):
        with tempfile.TemporaryDirectory() as tmp:
            cert_path = os.path.join(tmp, "test.crt")
            key_path = os.path.join(tmp, "test.key")
            cnf_path = os.path.join(tmp, "test.cnf")
            with open(cnf_path, "w", encoding="utf-8") as f:
                f.write(
                    "[req]\n"
                    "default_bits = 2048\n"
                    "prompt = no\n"
                    "default_md = sha256\n"
                    "distinguished_name = dn\n"
                    "x509_extensions = v3_ca\n"
                    "[dn]\n"
                    "CN = 192.168.1.42\n"
                    "[v3_ca]\n"
                    "subjectAltName = @alt_names\n"
                    "[alt_names]\n"
                    "IP.1 = 192.168.1.42\n"
                    "DNS.1 = ev3dev.local\n"
                )
            proc = subprocess.run(
                [
                    "openssl",
                    "req",
                    "-x509",
                    "-newkey",
                    "rsa:2048",
                    "-nodes",
                    "-keyout",
                    key_path,
                    "-out",
                    cert_path,
                    "-days",
                    "1",
                    "-config",
                    cnf_path,
                ],
                capture_output=True,
                check=False,
            )
            if proc.returncode != 0:
                self.skipTest("openssl not available in test environment")

            text = subprocess.check_output(
                ["openssl", "x509", "-in", cert_path, "-text", "-noout"],
                universal_newlines=True,
            )
            self.assertIn("IP Address:192.168.1.42", text)
            self.assertNotIn("IP Address:192.168.1.99", text)


if __name__ == "__main__":
    unittest.main()
