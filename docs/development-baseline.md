# Development baseline

xkeys uses C++20 and system Qt 6 packages on Omarchy. The development baseline
uses the system dependencies approved for Phase 1 on 2026-11-08. No build step
fetches dependencies.

| Dependency | Requirement | Verified on Omarchy |
| --- | --- | --- |
| CMake | 3.25 or later | 4.4.4 |
| GNU Make | Unix Makefiles generator | 4.4.1 |
| Clang | C++20, matching AddressSanitizer and UndefinedBehaviorSanitizer runtimes | 23.1.3 |
| clang-format and clang-tidy | LLVM tools for the development checks | 23.1.3 |
| Qt 6 | 6.12 or later with Core, DBus, Gui, Network, Qml, Quick, QuickControls2, Test and QML tools | 6.12.1 |
| libevdev | Physical pad/keyboard capture, `/dev/uinput` output, and capability names | 1.14.0 |
| libudev | USB device inventory, topology monitoring, and identity checks | 262 |
| xkbcommon | Hyprland keyboard layout and modifier interpretation | 1.13.2 |
| pkg-config | Resolve installed Linux libraries | 3.0.10 |

Both presets use Clang. The installed GCC 16.2.1 can compile the smoke test.
Using Clang for the presets gives clang-tidy a compilation database it can read
directly. Qt's CMake targets select the matching Qt 6 QML tools even on systems
with Qt 5 tools on PATH. The demo uses installed Qt Quick and Qt Quick Controls
modules, plus Qt Network for the local socket. The demo resolver uses Linux
input keycode definitions from the system headers. The separately launched
recorder and recording-enabled editor use the installed Linux libraries through
CMake's pkg-config targets. The profile and simulation service remains independent
of keyboard capture.

Run these commands from the repository root.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev --output-on-failure --no-tests=error
cmake --build --preset dev --target format-check
cmake --build --preset dev --target clang-tidy
cmake --build --preset dev --target qml-check
cmake --preset asan
cmake --build --preset asan
ctest --preset asan --output-on-failure --no-tests=error
git diff --check
```

The presets build in `build/dev` and `build/asan` and place executables in each
tree's `bin` directory. The sanitizer preset enables AddressSanitizer and
UndefinedBehaviorSanitizer. Run its CTest command in a shell where LeakSanitizer
can inspect its process. Both CTest presets exclude tests labelled `hardware`.
Run hardware tests explicitly in a supervised session.

`format-check` checks C++ and compares Qt's formatted QML with the source.
`clang-tidy` analyzes project C++ using the preset's compile commands.
`qml-check` runs Qt's QML linter against the editor sources and generated type
metadata with a zero-warning budget.

## Run the demo

```sh
build/dev/bin/xkeys --demo
build/dev/bin/xkeysd --demo --stop
ctest --test-dir build/dev -L demo --output-on-failure --no-tests=error
```

The editor launches the sibling service if needed. Close the editor to leave
the demo service running, or use **Stop demo** to end it. Closing the editor
releases its held controls and simulated keys. The service retains the active
profile until explicit deactivation or service restart.

Saved demo profiles live under `$XDG_CONFIG_HOME/xkeys/demo/profiles`, with
`~/.config` as the usual configuration home. Opening the demo creates no
profile. Create or select a profile, choose **Edit** to save bindings, and
choose **Activate** to start simulation with the saved revision. In hold mode,
click an ordinary control to press it and click again to release it. Use
**Release all** to return to a neutral keyboard state. The output trace shows
the simulated transitions. The simulator sends no keyboard events to the operating system.

The default endpoint is in the user's private runtime directory. Both
executables accept `--socket /absolute/private/directory/service.sock` and
`--profiles-dir /absolute/profiles/directory`. A custom socket with no
profiles override uses a `profiles` directory beside the socket. The editor
forwards its chosen directory when it starts the service and verifies the
directory in the version 3 handshake before reporting Ready. Use the same
socket for the editor and stop command.

From the repository root, launch or focus the editor through Omarchy.

```sh
omarchy-launch-or-focus '^xkeys-demo$' 'build/dev/bin/xkeys --demo'
```

The `xkeys-demo` window class identifies the demo window. Automated editor
tests use Qt's offscreen platform with software rendering and temporary sockets.
The headless tests clear the desktop's GLX vendor override and the editor test
also clears input-method overrides. On the verified Omarchy host, inherited
NVIDIA GLX and Fcitx plugins allocated memory even in headless runs and
LeakSanitizer reported those allocations at exit. The isolated test environment
keeps leak detection active while testing the editor, service, and fake
recording adapters.

## Record a shortcut on either layer

```sh
build/dev/bin/xkeys --demo --recording
ctest --test-dir build/dev -L recording --output-on-failure --no-tests=error
```

Selecting a saved profile previews its bindings immediately. The layer buttons
browse that preview without editing, recording or activating the selected profile.
An already-active profile keeps running while a different profile is previewed.

In a Hyprland Wayland session, select a saved profile, choose **Edit**, select an
accessible USB keyboard, choose **Layer 1** or **Layer 2**, and click a control. Selection only displays its
binding; it does not acquire the keyboard or start a countdown. Click **Start
recording**, wait for **Press your shortcut**, then press and release the keys
together. Review the draft and choose **Save** or **Cancel**. The saved shortcut
appears on the control only after the
profile service acknowledges the write. Recording uses the selected keyboard's
layout as reported by Hyprland. A custom global keymap file prevents recording
when the editor cannot establish the key labels. Stored codes identify physical
keys.

Layer selection changes the map and saved-binding display. It discards an unsaved
draft and is locked during capture, stopping and Save. Saves and clears affect only
the edited layer. Enable **Hold thumb for Layer 2** to use that layer in the
simulator; the thumb then has a dedicated layer role and cannot record a shortcut.
See [the hands-on checklist](testing.md#layer-two-assignment-and-simulation).

The optional recorder uses existing session access. A keyboard with inaccessible
or busy interfaces cannot record, and the editor reports why. The editor and
helper verify that the selected USB group still matches the current inventory.
Where the inventory identifies wired and receiver interfaces as routes for one
keyboard, the helper captures them together. Other devices stay outside the
capture boundary. Cancel with the mouse or move focus away from the
editor. Release held keys to let the helper drain before it exits. The drain can
wait up to two seconds for keys to return to neutral. The helper has a ten-second
capture deadline and a fifteen-second total deadline. The editor has a watchdog
for a helper that stops responding. Compositor handling after a forced stop
requires the supervised release-bind trial.

The overlap check reports possible conflicts with Hyprland bindings and common
virtual-terminal shortcuts for later playback. Application hotkeys may be missing.
For a known conflict or incomplete coverage, choose **Use binding anyway** or
**Record different**. Recording creates a profile binding without activating it or
sending keys.
The default `--demo` launch keeps recording disabled. Automated tests use fake
keyboards, helper streams, and compositor metadata.

The **Recording device** list can include composite devices such as a gaming mouse
that exposes keyboard interfaces. Those entries remain available for keyboard
shortcut events. Native mouse buttons and wheel actions are not supported by the
current recorder, profile format or output implementation.

## Version, CLI, and installable packaging (`0.1.0`)

Both `xkeys` and `xkeysd` report version `0.1.0` and print usage without requiring
a display or opening any input devices:

```sh
build/dev/bin/xkeys --version
build/dev/bin/xkeys --help
build/dev/bin/xkeysd --version
build/dev/bin/xkeysd --help
```

- Bare `xkeys` (no mode flag) launches live mode directly with `StartupWMClass=xkeys`
  (equivalent to `xkeys --live`) so desktop launchers and `omarchy-launch-or-focus`
  need no flags. `--demo` stays strictly hardware-free with `StartupWMClass=xkeys-demo`
  and is mutually exclusive with `--live`.
- `xkeysd` requires an explicit `--live` or `--demo` flag. Both `xkeys` (in live mode)
  and `xkeysd` run strictly as the logged-in desktop user (no root/setuid fallback,
  no udev rules, no ACL changes).

### Staged install preview, file inventory, and uninstall

Preview the exact installed layout in a staging directory (`DESTDIR`) before installing
to a prefix (for example `~/.local` for a user-only install or `/usr/local`):

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build/release
stage="$(mktemp -d)"
DESTDIR="$stage" cmake --install build/release
find "$stage" -type f -ls
rm -rf "$stage"
```

Exact destination inventory under `<prefix>` (owned by the installing user, zero root
daemons or `/etc` changes):

| File | Mode | Purpose |
| --- | --- | --- |
| `<prefix>/bin/xkeys` | `0755` | Qt Quick editor (defaults to live mode) |
| `<prefix>/bin/xkeysd` | `0755` | Session-user remapping daemon |
| `<prefix>/bin/xkeys-record` | `0755` | Bounded one-shot keyboard-recording helper (sibling of `xkeys`) |
| `<prefix>/share/applications/xkeys.desktop` | `0644` | Desktop entry (`Exec="<prefix>/bin/xkeys"`, `StartupWMClass=xkeys`) |
| `<prefix>/share/systemd/user/xkeysd.service` | `0644` | Systemd **user** service (`ExecStart="<prefix>/bin/xkeysd" --live`) |

Install to the configured prefix and verify the automated staging suite:

```sh
cmake --install build/release
ctest --test-dir build/dev -L install --output-on-failure --no-tests=error
```

Uninstall removes **only** the five xkeys-owned files recorded in `install_manifest.txt`
and preserves personal profiles under `$XDG_CONFIG_HOME/xkeys/profiles`:

```sh
systemctl --user disable --now xkeysd.service 2>/dev/null || true
cmake --build build/release --target uninstall
```

### User service (`xkeysd.service`) and Omarchy launch-or-focus

`xkeysd.service` is a systemd **user** unit bound to `graphical-session.target` running
as the logged-in desktop user. Every login, reboot, or service restart starts strictly
**Inactive** with no active profile and no pad grabs; saved profiles remain available for
manual selection and activation.

```sh
systemctl --user daemon-reload
systemctl --user enable --now xkeysd.service
systemctl --user status xkeysd.service
systemctl --user stop xkeysd.service
systemctl --user disable --now xkeysd.service
```

Launch or focus the installed editor on Omarchy without changing the running profile:

```sh
omarchy-launch-or-focus '^xkeys$' 'uwsm app -- xkeys'
```

To bind a Hyprland shortcut later once you choose your preferred key combination, add an
entry in `~/.config/hypr/bindings.lua` (replace `<YOUR_COMBO>` with your chosen shortcut;
xkeys never modifies `~/.config/hypr/bindings.lua` automatically):

```lua
-- Example only; pick your own key combination before adding to ~/.config/hypr/bindings.lua
o.bind("<YOUR_COMBO>", "xkeys", 'omarchy-launch-or-focus "^xkeys$" "uwsm app -- xkeys"')
```

### Two-way remapper handoff with `input-remapper`

Only one remapper may grab the Tartarus V2 at a time. xkeys never stops, disables, or
modifies `input-remapper` automatically.

**Handing the Tartarus V2 from `input-remapper` to `xkeys`:**

1. Record your active `input-remapper` Tartarus device name and preset so you can restore
   it later, then stop only that pad's preset:
   ```sh
   input-remapper-control --command stop --device "Razer Razer Tartarus V2"
   ```
2. Launch or focus `xkeys` (`omarchy-launch-or-focus '^xkeys$' 'uwsm app -- xkeys'`),
   choose a saved profile, and explicitly click **Test** or **Activate**.
3. If `input-remapper` (or autoload after reconnect) still holds the pad, xkeys fails
   closed with an explicit busy error (`already grabbed`) rather than overriding grabs.

**Handing the Tartarus V2 back from `xkeys` to `input-remapper`:**

1. Click **Deactivate** in `xkeys` (or run `xkeysd --live --stop`) to release all virtual
   outputs and `EVIOCGRAB` descriptors and restore factory behaviour.
2. Restore your prior `input-remapper` preset explicitly:
   ```sh
   input-remapper-control --command start --device "Razer Razer Tartarus V2" --preset "<YOUR_PRESET>"
   ```
