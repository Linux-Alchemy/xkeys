#!/usr/bin/env python3
"""Supervised Tartarus observation. Standard library only; no remapper changes."""

import argparse
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import termios


STEPS = [(f"key{number:02}", f"Press and release numbered button {number:02} once.")
         for number in range(1, 20)] + [
    ("thumb", "Press and release the small thumb button above the D-pad once."),
    ("paddle", "Press and release the large lower thumb paddle once."),
    ("dpadUp", "Press and release D-pad up once."),
    ("dpadRight", "Press and release D-pad right once."),
    ("dpadDown", "Press and release D-pad down once."),
    ("dpadLeft", "Press and release D-pad left once."),
    ("dpadUpRight", "Press and release D-pad up-right diagonally once."),
    ("dpadDownRight", "Press and release D-pad down-right diagonally once."),
    ("dpadDownLeft", "Press and release D-pad down-left diagonally once."),
    ("dpadUpLeft", "Press and release D-pad up-left diagonally once."),
    ("wheelClick", "Press and release the wheel once, without scrolling."),
    ("wheelUp", "Scroll exactly THREE slow detents up; stop before the eight seconds end."),
    ("wheelDown", "Scroll exactly THREE slow detents down; stop before the eight seconds end."),
]


def terminate_child_group(process):
    """Terminate the detached capture process group promptly."""
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        process.wait(timeout=3)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            return
        process.wait()


def capture(command, destination):
    """Leave the worker time to drain on cancellation; watchdog covers stalls."""
    with destination.open("xb") as output:
        process = subprocess.Popen(command, stdout=output, start_new_session=True)
        try:
            return process.wait(timeout=16)
        except (KeyboardInterrupt, SystemExit, subprocess.TimeoutExpired):
            terminate_child_group(process)
            raise
        finally:
            # Input typed during a sample belongs to that sample, never to the
            # next prompt. In particular, a queued 'q' must not quit the guide.
            # Leave echo enabled: unexpected terminal output remains visible and
            # must be investigated separately from this prompt-isolation fix.
            termios.tcflush(sys.stdin.fileno(), termios.TCIFLUSH)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", action="store_true", help="Start the supervised interactive trial")
    parser.add_argument("--pass-name", choices=("initial", "reconnect"), default="initial")
    parser.add_argument("--step", choices=[label for label, _ in STEPS], help="Observe only one control")
    args = parser.parse_args()
    steps = [(label, instruction) for label, instruction in STEPS
             if args.step is None or label == args.step]
    if not args.run:
        for number, (label, instruction) in enumerate(steps, 1):
            print(f"{number:02}. {label}: {instruction}")
        print("Preview only. Use --run from a desktop terminal for the supervised trial.")
        return 0
    if not sys.stdin.isatty() or os.getuid() == 0 or os.geteuid() != os.getuid():
        parser.error("Run interactively as your normal desktop user.")
    root = Path(__file__).resolve().parents[1]
    binary = root / "build/dev/bin/xkeysd"
    report = root / "build/dev/bin/xkeys-device-report"
    if not binary.is_file() or not report.is_file():
        parser.error("Build xkeysd and xkeys-device-report first.")
    print("Tartarus control trial — eight seconds per sample.")
    print("Keep OpenRazer running. Stop only this pad's input-remapper preset first,")
    print("after recording the exact command to restore it. This tool does neither.")
    print("Use your normal keyboard for prompts. Keep the pad released until READY.")
    print("After each sample the pad returns to its existing non-xkeys behaviour.")
    print("Press Ctrl+C to cancel, or enter q at any prompt to finish.")
    os.umask(0o077)
    review = root / "build/review"
    review.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix=f"pad-trial-{args.pass_name}-", dir=review))
    print(f"Local evidence: {output}")
    with (output / "metadata.json").open("xb") as stream:
        if subprocess.run([str(report)], stdout=stream, check=False).returncode:
            print("Metadata preflight failed; inspect metadata.json. Capture did not start.")
            return 1
    completed = []
    try:
        for number, (label, instruction) in enumerate(steps, 1):
            attempt = 0
            while True:
                print(f"\n[{number}/{len(steps)}] {instruction}")
                answer = input("Keep the pad released. Enter when ready (q to finish): ").strip().lower()
                if answer == "q":
                    return 0
                if answer:
                    continue
                attempt += 1
                destination = output / f"{number:02}-{label}-{attempt}.jsonl"
                result = capture([str(binary), "--capture-pad", "--label", label, "--seconds", "8"], destination)
                try:
                    frames = [json.loads(line) for line in destination.read_text().splitlines()]
                except json.JSONDecodeError:
                    frames = []
                valid = result == 0 and frames and frames[-1].get("type") == "complete"
                if valid:
                    print("Sample saved. This still needs event review to establish the mapping.")
                    completed.append(destination.name)
                    break
                print("Sample incomplete. Release every control; repeat this step or enter q.")
        print("\nCapture pass finished. Review the events before assigning physical mappings.")
        return 0
    finally:
        (output / "summary.json").write_text(json.dumps({
            "pass": args.pass_name, "completeSamples": completed,
            "requestedSteps": [label for label, _ in steps],
            "physicalAcceptance": False,
        }, indent=2) + "\n")
        print("Capture stopped. Restore the pad's prior remapper state when the session ends.")


def handle_sigterm(_signum, _frame):
    raise SystemExit(143)


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, handle_sigterm)
    try:
        raise SystemExit(main())
    except (KeyboardInterrupt, EOFError):
        print("\nTrial cancelled. Release all pad controls.")
        raise SystemExit(130)
    except SystemExit as exit_signal:
        if exit_signal.code == 143:
            print("\nTrial terminated. Release all pad controls.")
        raise
    except (OSError, subprocess.TimeoutExpired, json.JSONDecodeError) as error:
        print(f"Trial stopped: {error}", file=sys.stderr)
        raise SystemExit(1)
