"""Exercise the interactive trial against fake executables, never real input."""

import json
import os
from pathlib import Path
import pty
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest


class TrialTest(unittest.TestCase):
    def exercise(self, cancel=False, queued_input=b"", truncate_first=False):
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
if (root / 'truncate-once').exists():
    (root / 'truncate-once').unlink()
    print('{"type": "ready", "label":', flush=True)
    sys.exit(1)
print(json.dumps({'type': 'ready', 'label': label}), flush=True)
if (root / 'wait').exists():
    while True:
        time.sleep(0.01)
if (root / 'gate').exists():
    while not (root / 'release').exists():
        time.sleep(0.01)
print(json.dumps({'type': 'complete', 'label': label}), flush=True)
""")
            worker.chmod(0o700)
            if cancel:
                (root / "wait").touch()
            if queued_input:
                (root / "gate").touch()
            if truncate_first:
                (root / "truncate-once").touch()
            master, slave = pty.openpty()
            command = [sys.executable, str(root / "tools/pad-trial.py"), "--run"]
            if not queued_input:
                command += ["--step", "key01"]
            process = subprocess.Popen(
                command,
                stdin=slave, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                start_new_session=True,
            )
            os.close(slave)
            try:
                os.write(master, b"\n")
                if truncate_first:
                    deadline = time.monotonic() + 5
                    while (root / "truncate-once").exists() and time.monotonic() < deadline:
                        time.sleep(0.01)
                    self.assertFalse((root / "truncate-once").exists())
                    output = b""
                    prompt = b"Keep the pad released. Enter when ready (q to finish): "
                    while output.count(prompt) < 2 and time.monotonic() < deadline:
                        if select.select([process.stdout], [], [], 0.1)[0]:
                            chunk = os.read(process.stdout.fileno(), 4096)
                            if not chunk:
                                break
                            output += chunk
                    self.assertEqual(output.count(prompt), 2, output.decode())
                    os.write(master, b"\n")
                if cancel or queued_input:
                    deadline = time.monotonic() + 5
                    while not (root / "started").exists() and time.monotonic() < deadline:
                        time.sleep(0.01)
                    self.assertTrue((root / "started").exists())
                    if cancel:
                        process.send_signal(signal.SIGINT)
                    else:
                        # A completed quit line and a queued Enter must not become
                        # commands for the next prompt, even if typed during capture.
                        os.write(master, queued_input)
                        (root / "release").touch()
                        output = b""
                        deadline = time.monotonic() + 5
                        prompt = b"Keep the pad released. Enter when ready (q to finish): "
                        while output.count(prompt) < 2 and time.monotonic() < deadline:
                            if select.select([process.stdout], [], [], 0.1)[0]:
                                chunk = os.read(process.stdout.fileno(), 4096)
                                if not chunk:
                                    break
                                output += chunk
                        self.assertEqual(output.count(prompt), 2, output.decode())
                        # Do not provide fresh input yet: the second prompt must wait.
                        with self.assertRaises(subprocess.TimeoutExpired):
                            process.wait(timeout=0.2)
                        os.write(master, b"q\n")
                stdout, stderr = process.communicate(timeout=6)
                self.assertEqual(process.returncode, 130 if cancel else 0,
                                 (stdout.decode(), stderr.decode()))
                evidence = list((root / "build/review").glob("pad-trial-initial-*"))
                self.assertEqual(len(evidence), 1)
                self.assertEqual(evidence[0].stat().st_mode & 0o777, 0o700)
                summary = json.loads((evidence[0] / "summary.json").read_text())
                self.assertFalse(summary["physicalAcceptance"])
                if queued_input:
                    self.assertEqual(len(summary["requestedSteps"]), 32)
                else:
                    self.assertEqual(summary["requestedSteps"], ["key01"])
                self.assertEqual(len(summary["completeSamples"]), 0 if cancel else 1)
                samples = list(evidence[0].glob("*.jsonl"))
                self.assertEqual(len(samples), 2 if truncate_first else 1)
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
                process.stdout.close()
                process.stderr.close()

    def test_guided_sample_keeps_private_evidence(self):
        self.exercise()

    def test_cancel_signals_capture_and_preserves_partial_summary(self):
        self.exercise(cancel=True)

    def test_capture_input_cannot_quit_or_start_the_next_sample(self):
        self.exercise(queued_input=b"q\n\n")

    def test_unterminated_capture_input_cannot_contaminate_next_command(self):
        self.exercise(queued_input=b"q")

    def test_truncated_sample_retries_step_instead_of_aborting(self):
        self.exercise(truncate_first=True)


if __name__ == "__main__":
    unittest.main()
