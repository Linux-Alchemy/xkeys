# xkeys Glossary

Canonical domain and architecture terms used across code, IPC, ADRs, and UI.

## Launch Modes vs. Runtime Modes

- **Launch mode** — how `xkeys` and `xkeysd` are started via CLI flags (mutually exclusive):
  - **`--demo`** — hardware-isolated synthetic simulation on `$XDG_RUNTIME_DIR/xkeys-demo/service.sock` and `$XDG_CONFIG_HOME/xkeys/demo/profiles`. Never touches `/dev/input` or `/dev/uinput`.
  - **`--live`** — physical Razer Tartarus V2 runtime on `$XDG_RUNTIME_DIR/xkeys/service.sock` and `$XDG_CONFIG_HOME/xkeys/profiles`. Supports `Edit` (bind-by-feel), `Test` (non-injecting physical verification), and `Active` (virtual keyboard output via `/dev/uinput`).
- **Runtime mode (`ipc::Mode`)** — current state of the running service session:
  - **`Inactive`** — no pad grabs, virtual keyboard closed, factory Tartarus behaviour.
  - **`Edit`** — editing a saved profile; pad grabs emit one-shot `EditSelect` events only; virtual output stays closed.
  - **`Test`** — pad grabbed and suppressed; presses resolve on the active layer and show in `TestPopup`; virtual output stays closed.
  - **`Active`** — pad grabbed and suppressed; presses emit balanced shortcuts through `"xkeys virtual keyboard"`; persists after editor closure.
  - **`Suppressed`** — pad remains grabbed and silent after a Test client disconnects or output fails; waits for explicit `Resume Test`, `Activate`, or `Deactivate`.
  - **`Fault`** — hardware lost or unavailable while a profile was running; waits for verified reconnect with all controls neutral, or `Deactivate`.

## Input & Binding Terms

- **Control (`ControlId`)** — a physical Tartarus V2 input target defined by `DeviceSpec` (`key01`..`key19`, `thumb`, `paddle`, `dpadUp`/`Right`/`Down`/`Left`, `wheelUp`/`Down`/`Click`).
- **Layer control** — the control declared by `DeviceSpec::layerControl` (`thumb` on Tartarus V2) that switches to Layer 2 while held when `Profile::thumbLayer` is enabled.
- **Key / Keycode** — a physical Linux `EV_KEY` code (`KEY_RESERVED < code < BTN_MISC`, excluding `KEY_UNKNOWN`), stored independently of keyboard layout.
- **Chord** — an ordered list of up to 16 unique keycodes with modifiers preceding ordinary keys.
- **Chord label** — the layout-resolved human-readable representation of a chord (e.g., `Ctrl+Alt+E`), or `Blank` when empty.
- **Action label (`Binding::label`)** — an optional user-supplied description of what a binding does (e.g., `Break even`).
- **Blank** — an unassigned control slot; suppresses factory input and emits nothing.

## Architecture Modules

- **`LiveSession` / `DemoSession` (`src/service/session.*`)** — runtime session state machines behind `ServiceServer`.
- **`ServiceServer` (`src/service/session.*`)** — unified same-UID (`SO_PEERCRED`) Unix local-socket server hosting either `DemoSession` or `LiveSession`.
- **`DevicePort` / `TartarusDevicePort` (`src/linux/tartarus_port.*`)** — device-agnostic physical pad acquisition seam with event-driven `udev_monitor` topology watching.
- **`OutputDevice` / `UinputOutputDevice` (`src/linux/uinput_output.*`)** — device-agnostic virtual keyboard output seam.
