"""Exercise the interactive trial against fake executables, never real input."""

import json
import os
from pathlib import Path
import pty
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest


class TrialTest(unittest.TestCase):
    def exercise(self, cancel=False):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "tools").mkdir()
            binaries = root / "build/dev/bin"
            binaries.mkdir(parents=True)
            script = Path(__file__).resolve().parents[2] / "tools/pad-trial.py"
            shutil.copyfile(script, root / "tools/pad-trial.py")
            report = binaries / "xkeys-device-report"
            report.write_text("#!/bin/sh\nprintf '%s\\n' '{\"identityVerified\":true}'\n")
            report.chmod(0o700)
            worker = binaries / "xkeysd"
            worker.write_text(f"#!{sys.executable}\n" + """
import json, signal, sys, time
from pathlib import Path
root = Path(__file__).resolve().parents[3]
label = sys.argv[sys.argv.index('--label') + 1]
def stopped(signum, frame):
    (root / 'stopped').write_text('terminated')
    sys.exit(1)
signal.signal(signal.SIGTERM, stopped)
(root / 'started').write_text('ready')
print(json.dumps({'type': 'ready', 'label': label}), flush=True)
if (root / 'wait').exists():
    while True:
        time.sleep(0.01)
print(json.dumps({'type': 'complete', 'label': label}), flush=True)
""")
            worker.chmod(0o700)
            if cancel:
                (root / "wait").touch()
            master, slave = pty.openpty()
            process = subprocess.Popen(
                [sys.executable, str(root / "tools/pad-trial.py"), "--run", "--step", "key01"],
                stdin=slave, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                start_new_session=True,
            )
            os.close(slave)
            try:
                os.write(master, b"\n")
                if cancel:
                    deadline = time.monotonic() + 5
                    while not (root / "started").exists() and time.monotonic() < deadline:
                        time.sleep(0.01)
                    self.assertTrue((root / "started").exists())
                    process.send_signal(signal.SIGINT)
                stdout, stderr = process.communicate(timeout=6)
                self.assertEqual(process.returncode, 130 if cancel else 0,
                                 (stdout.decode(), stderr.decode()))
                evidence = list((root / "build/review").glob("pad-trial-initial-*"))
                self.assertEqual(len(evidence), 1)
                self.assertEqual(evidence[0].stat().st_mode & 0o777, 0o700)
                summary = json.loads((evidence[0] / "summary.json").read_text())
                self.assertFalse(summary["physicalAcceptance"])
                self.assertEqual(summary["requestedSteps"], ["key01"])
                self.assertEqual(len(summary["completeSamples"]), 0 if cancel else 1)
                samples = list(evidence[0].glob("*.jsonl"))
                self.assertEqual(len(samples), 1)
                self.assertEqual(samples[0].stat().st_mode & 0o777, 0o600)
                if cancel:
                    self.assertTrue((root / "stopped").exists())
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGINT)
                    try:
                        process.wait(timeout=4)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                os.close(master)

    def test_guided_sample_keeps_private_evidence(self):
        self.exercise()

    def test_cancel_signals_capture_and_preserves_partial_summary(self):
        self.exercise(cancel=True)


if __name__ == "__main__":
    unittest.main()
