#!/usr/bin/env python3
"""Deterministic HOST-only regressions for the shipped a2sshgw SSH gateway.

Public subset of A2-2488 hardening coverage:

  * ``--bind`` must be a valid private IP literal; invalid/public binds are refused.
  * ``--exit-command`` rejects embedded CR/LF/control bytes and overlong lines.
  * a non-UTF-8 read-only banner uses surrogateescape instead of traceback.

No hardware, MAME, serial devices or external network are used: the only
sockets are loopback stubs created by these tests.
Run with: python3 -I -B tools/test-a2sshgw-hardening.py
"""
import importlib.util
import os
import socket
import subprocess
import sys
import tempfile
import threading
import unittest

sys.dont_write_bytecode = True

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PYTHON = sys.executable or "python3"


def clean_env(**overrides):
    env = {k: v for k, v in os.environ.items() if not k.startswith("SSH_")}
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env.update(overrides)
    return env


def run_tool(relpath, *args, stdin=b"", timeout=10):
    cmd = [PYTHON, "-I", "-B", os.path.join(ROOT, relpath), *args]
    return subprocess.run(
        cmd, input=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        timeout=timeout, env=clean_env())


def load_tool(filename, module_name):
    if HERE not in sys.path:
        sys.path.insert(0, HERE)
    path = os.path.join(HERE, filename)
    spec = importlib.util.spec_from_file_location(module_name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[module_name] = module
    spec.loader.exec_module(module)
    return module


class A2SshGwValidationTests(unittest.TestCase):
    TOOL = "tools/a2sshgw.py"

    def _run(self, *args):
        with tempfile.TemporaryDirectory(prefix="a2-2488-sshgw-") as tmp:
            return run_tool(
                self.TOOL, "--host", "127.0.0.1", "--port", "9",
                "--connect-timeout", "0.2",
                "--lock-file", os.path.join(tmp, "gw.lock"),
                *args, stdin=b"")

    def test_bind_must_be_private_ip_literal(self):
        for bad in ("999.999.999.999", "bad host", "", "8.8.8.8",
                    "localhost", "10.42.0.1:23"):
            with self.subTest(bad=bad):
                res = self._run("--bind", bad)
                self.assertEqual(res.returncode, 4, res.stdout + res.stderr)
                self.assertIn(b"invalid --bind", res.stdout)
                self.assertNotIn(b"cannot reach", res.stdout)
                self.assertNotIn(b"Traceback", res.stdout + res.stderr)

    def test_bind_valid_private_literal_reaches_connect(self):
        res = self._run("--bind", "127.0.0.1")
        self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
        self.assertIn(b"cannot reach 127.0.0.1:9", res.stdout)
        self.assertNotIn(b"Traceback", res.stdout + res.stderr)

    def test_exit_command_injection_refused(self):
        for bad in ("evil\rINJECT", "evil\nINJECT", "bad\x07cmd", "x" * 300):
            with self.subTest(bad=bad):
                res = self._run("--exit-command", bad)
                self.assertEqual(res.returncode, 4, res.stdout + res.stderr)
                self.assertIn(b"invalid --exit-command", res.stdout)
                self.assertNotIn(b"Traceback", res.stdout + res.stderr)

    def test_exit_command_empty_and_normal_accepted(self):
        for good in ("", "exit"):
            with self.subTest(good=good):
                res = self._run("--exit-command", good)
                self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
                self.assertIn(b"cannot reach", res.stdout)

    def test_validate_args_library(self):
        gw = load_tool("a2sshgw.py", "a2sshgw_2488")

        class Args:
            host, port = "127.0.0.1", 23
            lock_wait = idle_timeout = max_session = 0.0
            connect_timeout, exit_wait = 1.0, 0.0
            bind = exit_command = None

        a = Args()
        a.bind = "8.8.8.8"
        self.assertIn("--bind", gw._validate_args(a))
        a.bind = "127.0.0.1"
        a.exit_command = "evil\r\nINJECT"
        self.assertIn("--exit-command", gw._validate_args(a))
        a.exit_command = "exit"
        self.assertIsNone(gw._validate_args(a))


class A2SshGwBannerTests(unittest.TestCase):
    def test_non_utf8_banner_does_not_traceback(self):
        listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(10)
        port = listener.getsockname()[1]
        accepted = []

        def serve():
            try:
                conn, _ = listener.accept()
                accepted.append(conn)
                conn.settimeout(5)
                try:
                    while conn.recv(4096):
                        pass
                except OSError:
                    pass
                conn.close()
            except OSError:
                pass

        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        try:
            with tempfile.TemporaryDirectory(prefix="a2-2488-banner-") as tmp:
                cmd = [PYTHON.encode(), b"-I", b"-B",
                       os.path.join(ROOT, "tools/a2sshgw.py").encode(),
                       b"--host", b"127.0.0.1", b"--port",
                       str(port).encode(), b"--connect-timeout", b"2",
                       b"--exit-wait", b"0.2",
                       b"--lock-file",
                       os.path.join(tmp, "gw.lock").encode(),
                       b"--read-only-banner", b"notice \xff\xfe end"]
                res = subprocess.run(cmd, input=b"", stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, timeout=15,
                                     env={k.encode(): v.encode()
                                          for k, v in clean_env().items()})
        finally:
            thread.join(timeout=10)
            listener.close()
            for conn in accepted:
                conn.close()
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertNotIn(b"Traceback", res.stdout + res.stderr)
        self.assertIn(b"a2sshgw: notice", res.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
