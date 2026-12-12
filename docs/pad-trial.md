# Supervised Tartarus control trial

This trial establishes which raw input events each physical control produces.
It does not activate a profile, inject shortcuts or implement graphical Test mode.
Keep OpenRazer running. Use the regular keyboard for prompts and keep the pad
released until the terminal says **READY**.

## Before capture

Build the current checkout and run the fake-device checks:

```sh
cmake --preset dev
cmake --build --preset dev
ctest --test-dir build/dev -L session --output-on-failure --no-tests=error
python tests/integration/pad_trial_test.py
```

Inspect the pad's current input-remapper state through its read-only D-Bus methods.
For the verified device key, the commands are:

```sh
busctl --system call inputremapper.Control /inputremapper/Control inputremapper.Control get_state s 'Razer Razer Tartarus V2'
busctl --system call inputremapper.Control /inputremapper/Control inputremapper.Control get_running_preset s 'Razer Razer Tartarus V2'
busctl --system call inputremapper.Control /inputremapper/Control inputremapper.Control is_suspended
```

Record the answers in private session notes. `UNKNOWN` with an empty preset means
this daemon has no injector for the pad; no stop/start handoff is required. A D-Bus
failure does not establish that no other remapper owns the pad. If a running preset
is present, first record its exact name and the corresponding restoration command.
If globally suspended or otherwise unclear, resolve the state before changing it.

During the supervised session, stop **only this pad** through the supported CLI:

```sh
input-remapper-control --command stop --device 'Razer Razer Tartarus V2'
```

At session end, restore a previously running preset with the supported `start`
command and its exact saved name. Do not start a guessed or default preset:

```text
input-remapper-control --command start --device 'Razer Razer Tartarus V2' --preset 'EXACT SAVED PRESET NAME'
```

The capture tools never run these commands, change autoload settings or modify
device permissions. A competing grab is reported as an error.

## Guided trial

Preview all steps without capturing anything:

```sh
python tools/pad-trial.py
```

Start from a desktop terminal as the ordinary user:

```sh
python tools/pad-trial.py --run
```

The guide waits for Enter before each sample. Release the pad, press Enter on the
regular keyboard, wait for **READY**, then press and release only the named control
once. Each sample lasts eight seconds. Release well before the deadline. For wheel
direction samples, scroll exactly **three slow detents** and stop. Capture retains
normal and high-resolution wheel reports separately; it does not infer detents.
Terminal input queued during a sample is discarded when capture ends, so it cannot
quit or start the next sample. Enter prompt commands only after the prompt appears.
If a pad press prints a character in the terminal during **READY**, report it:
discarding queued input protects the guide, but does not prove pad suppression.

The sequence covers keys 01–19, the small upper thumb button, lower thumb paddle,
four D-pad directions, four diagonals, wheel click and both scroll directions.
An incomplete sample stays on the same step. A completed sample is raw evidence,
not acceptance of a physical mapping. Enter `q` at a prompt to stop or press Ctrl+C
to cancel capture. Cancel drains held controls for up to two seconds before release.

To repeat one control:

```sh
python tools/pad-trial.py --run --step key01
```

The guide creates a new private directory under ignored `build/review/` for each
run. It saves metadata, raw JSONL samples (including USB-interface numbers and
timestamps), and a summary identifying completed samples. Files remain local.
The script uses only Python's standard library; no package installation is needed.

## Reconnect and review

Finish or quit the guide so capture has released the pad. Unplug and reconnect it,
then repeat the remapper-state checks: autoload may have restarted a preset. Resolve
that handoff explicitly before continuing. Run a new metadata report and repeat:

```sh
python tools/pad-trial.py --run --pass-name reconnect
```

Review both passes for each control's interface, event type/code, down/up pairing,
diagonal combinations and normal/high-resolution wheel relationship. Event-node
renumbering is expected; physical controls must retain their verified sources.
Unexpected or missing events require another sample, not a guessed mapping.

The later graphical Test checkpoint must separately verify correct highlights,
Blank resolution, client-disconnect suppression, reconnect readiness and the
absence of events in a neutral viewer. Those checks are not completed by this guide.

## Recovery and boundaries

Each sample opens only the verified Tartarus group, checks descriptor identity
and capabilities, acquires all three interfaces or rolls back, then checks neutral
controls before Ready. Device changes, dropped sync, output failure and excessive
events invalidate the sample. No `/dev/uinput` or other keyboards are opened.

The worker normally releases after eight seconds, plus up to two seconds for held
controls. An independent supervisor kills a blocked/stopped worker by thirteen
seconds for the default sample. Supervisor death kills the worker too. Process
death releases OS grabs and may expose factory input; release all pad controls.
No suppression is promised after capture exits. Between samples the pad returns
to its existing non-xkeys behaviour. Keep hands off it outside the Ready interval.

For agent-led one-at-a-time trials, the equivalent explicit command is:

```sh
build/dev/bin/xkeysd --capture-pad --label key01 --seconds 8
```

Standard output contains JSONL; standard error announces Ready and completion.
Redirect stdout to a new private local file to retain evidence. The foreground
diagnostic has no IPC listener and is separate from the persistent Test service
specified by ADR 0006.
