"""CTest-only integration test. Starts the compiled binary against temporary proc fixtures."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest

BINARY = sys.argv[1] if len(sys.argv) > 1 else None
sys.argv = sys.argv[:1]


def stat(pid, start=1):
    fields = [str(10 if n == 14 else 20 if n == 15 else start if n == 22 else 100 if n == 24 else 0)
              for n in range(4, 25)]
    return f"{pid} (camera) S " + " ".join(fields)


def atomic_write(path, value):
    temporary = path.with_name(path.name + ".new")
    temporary.write_text(value)
    temporary.replace(path)


def text(path):
    return path.read_text() if path.exists() else ""


class RuntimeTest(unittest.TestCase):
    def wait_for(self, predicate, description):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            if predicate():
                return
            time.sleep(0.05)
        self.fail(description)

    def test_target_gate_warning_preservation_and_restart(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            proc = root / "proc"
            proc.mkdir()
            logs = root / "logs"
            atomic_write(proc / "stat", "cpu 10 0 10 100 0 0 0 0\ncpu0 10 0 10 100 0 0 0 0\n")
            atomic_write(proc / "meminfo", "MemTotal: 1000 kB\nMemAvailable: 1 kB\n")
            child = subprocess.Popen([BINARY, "--watch", "camera", "--proc-root", str(proc),
                                      "--log-dir", str(logs), "--sample-ms", "200",
                                      "--routine-seconds", "1", "--ready-samples", "1"], stderr=subprocess.PIPE)
            try:
                warning = logs / "monitor_warning.log"
                self.wait_for(lambda: warning.exists(), "logger initialized")
                time.sleep(0.4)
                self.assertNotIn(",HIGH,", text(warning))
                (proc / "123").mkdir()
                atomic_write(proc / "123/stat", stat(123))
                self.wait_for(lambda: ",HIGH,mem," in text(warning), "collect only after camera appears")
                (proc / "123/stat").unlink()
                self.wait_for(lambda: ",TARGET_LOST," in text(warning), "record disappearance")
                time.sleep(0.5)
                saved = text(warning)
                time.sleep(1.2)
                self.assertEqual(text(warning), saved, "paused target must preserve warning contents")
                atomic_write(proc / "123/stat", stat(123, start=2))
                self.wait_for(lambda: ",TARGET_RESTORED" in text(warning), "resume after restart")
                self.assertEqual(text(warning).count(",TARGET_LOST,"), 1)
            finally:
                child.send_signal(signal.SIGTERM)
                try:
                    _, errors = child.communicate(timeout=8)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.communicate()
                    raise
            self.assertEqual(child.returncode, 0, errors.decode())
            self.assertIn(",STOP", text(logs / "monitor_routine.log"))


if __name__ == "__main__":
    if not BINARY:
        raise SystemExit("usage: runtime_test.py /path/to/prog_monitor (run in approved Docker build environment)")
    unittest.main()
