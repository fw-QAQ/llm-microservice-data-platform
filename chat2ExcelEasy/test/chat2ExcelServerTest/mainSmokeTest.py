"""验证实际可执行程序的命令行、健康检查及信号退出。"""
import json
import signal
import socket
import subprocess
import sys
import time
import unittest
import urllib.request

executable = sys.argv.pop(1)


class MainSmokeTest(unittest.TestCase):
    def test_help_and_invalid_arguments(self):
        result = subprocess.run([executable, "--help"], capture_output=True, text=True, timeout=5)
        self.assertEqual(result.returncode, 0)
        self.assertIn("0.0.0.0 9000", result.stdout)
        for arguments in (["127.0.0.1", "0"], ["127.0.0.1", "65536"],
                          ["127.0.0.1", "9000oops"], ["127.0.0.1", ""],
                          ["127.0.0.1", "9000", "extra"]):
            with self.subTest(arguments=arguments):
                result = subprocess.run([executable, *arguments], capture_output=True, timeout=5)
                self.assertEqual(result.returncode, 1)

    def test_occupied_port_exits_with_failure(self):
        with socket.socket() as occupied:
            occupied.bind(("127.0.0.1", 0))
            occupied.listen()
            port = occupied.getsockname()[1]
            result = subprocess.run([executable, "127.0.0.1", str(port)],
                                    capture_output=True, timeout=5)
            self.assertEqual(result.returncode, 1)

    def test_health_and_sigterm(self):
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        process = subprocess.Popen([executable, "127.0.0.1", str(port)],
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 5
            while True:
                try:
                    with urllib.request.urlopen(f"http://127.0.0.1:{port}/health", timeout=0.5) as response:
                        self.assertEqual(response.status, 200)
                        self.assertEqual(json.load(response), {"status": "healthy"})
                    break
                except (OSError, TimeoutError):
                    if process.poll() is not None or time.monotonic() >= deadline:
                        self.fail("Server did not become healthy before the deadline")
                    time.sleep(0.05)
            process.send_signal(signal.SIGTERM)
            output, _ = process.communicate(timeout=5)
            self.assertEqual(process.returncode, 0, output.decode(errors="replace"))
            with socket.socket() as probe:
                probe.settimeout(0.5)
                self.assertNotEqual(probe.connect_ex(("127.0.0.1", port)), 0)
        finally:
            if process.poll() is None:
                process.kill()
            process.communicate(timeout=5)


if __name__ == "__main__":
    unittest.main()
