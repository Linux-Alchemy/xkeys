# xkeys Testing & Verification Guide (`0.1.0`)

This guide covers the automated test suites and hands-on verification checklists for
shipped `xkeys 0.1.0`: physical Tartarus V2 capture, `/dev/uinput` virtual keyboard
output, bind-by-feel keyboard recording, Omarchy theming, recovery, staged packaging,
and hardware-free `--demo` simulation. The separate [supervised pad trial](pad-trial.md)
documents the bounded raw capture utility used to verify the Tartarus V2 control map.

## Phase 3 metadata preflight

Build and run the metadata-only tool from a normal desktop terminal:

```sh
cmake --preset dev
cmake --build --preset dev --target xkeys-device-report xkeys_device_identity_test
ctest --test-dir build/dev -L device-identity --output-on-failure --no-tests=error
build/dev/bin/xkeys-device-report
```

The report enumerates only Tartarus V2 USB input metadata. It never opens an
event descriptor, grabs a device, stops input-remapper or generates output.
`identityVerified: true` means exactly one complete, accessible three-interface
group matches the observed USB roles and capability requirements. `captureReady` is always false: metadata preflight does not acquire the pad. The
separate trial command handles raw diagnostic capture, while `xkeys --live` (or bare
`xkeys`) uses the verified Tartarus V2 control map for live `Edit`, `Test`, and `Active`
modes.
Exit 1 means absent, incomplete, inaccessible or ambiguous hardware; exit 2 means
invalid command-line arguments. A sandbox may expose sysfs but hide `/dev/input`;
run the report in the desktop session for host access checks. Treat the output as
local diagnostic evidence because it includes machine USB paths.

[ADR 0006](decisions/0006-tartarus-access.md) records the approved physical Test access
policy. During the supervised trial, record each numbered key, thumb control, D-pad cardinal and diagonal,
wheel click and both wheel directions with OpenRazer running. Record source
interface, event code, press/release pairing and normal/high-resolution wheel
relationships. Repeat after reconnect. Do not infer mappings from metadata success.

## Phase 3 graphical Test mode (physical pad, no output injection)

After stopping only the Tartarus preset in `input-remapper` (recording the exact restore command first), launch the live editor from a normal desktop terminal:

```sh
build/dev/bin/xkeys --live
```

*(Note: the earlier standalone `--hardware-test` flag was retired once `--live` shipped; `Test` mode inside `--live` provides the same non-injecting physical verification and never opens `/dev/uinput`.)*

This connects to (or starts) `xkeysd --live` on `$XDG_RUNTIME_DIR/xkeys/service.sock` using same-UID `SO_PEERCRED` peer verification and stores profiles under `$XDG_CONFIG_HOME/xkeys/profiles`. Selecting, editing, saving, or running **Test** never opens `/dev/uinput` or emits virtual keyboard shortcuts, and `--demo` stays completely isolated on its own socket.

### Physical control matrix

1. **Create or select a profile** (optionally record Layer 1 and Layer 2 bindings and enable **Hold thumb for Layer 2**). Confirm selecting or saving never acquires the pad.
2. **Click Test:** verify the banner reads `Testing: <profile> · Layer 1 · Output off`.
3. **Neutral-viewer suppression check:** focus a neutral text editor or terminal, then press keys 01–19, thumb, paddle, all 4 D-pad cardinals and diagonals, and wheel click. Confirm **zero** factory characters or actions reach the focused window.
4. **Highlights & popup:** confirm each pressed control highlights on the keypad map and `TestPopup` shows the resolved shortcut on bound keys and **Blank** on unassigned keys. Hold the **Thumb** button and press a Layer 2 bound key and a blank Layer 2 key; verify Layer 2 resolution and latched release order.
5. **Client-disconnect suppression:** close the editor window while in **Test** (leaving `xkeysd --live` running). Press a pad key while focused on a neutral text window and confirm factory input stays **suppressed**. Reopen `build/dev/bin/xkeys --live`, confirm the banner reads `Suppressed`, and click **Resume Test** (requires all pad controls released) or **Deactivate**.
6. **Unplug & reconnect:** while in **Test**, unplug the Tartarus V2 and verify the UI transitions honestly to `Fault`. Reconnect the pad (rechecking `input-remapper` autoload did not grab it); once all controls are released, confirm **Test** resumes cleanly and the same controls still highlight.
7. **Deactivate & handoff:** click **Deactivate** and confirm the banner reports factory behaviour has returned, then stop the service (`Stop service` or `build/dev/bin/xkeysd --live --stop`) and restore any prior `input-remapper` preset.

*Hardware note (scroll wheel):* `decodeControl` maps interface 2 `EV_REL` `REL_WHEEL` (`> 0` / `< 0`) and ignores parallel `REL_WHEEL_HI_RES` (`11`) with no speculative chatter filtering. Leaving `wheelUp` / `wheelDown` blank suppresses stray factory scroll on worn encoders.

*Process-death boundary:* killing `xkeysd --live` releases OS `EVIOCGRAB` descriptors and returns the pad to factory input; fail-silent behaviour cannot be promised after service death.

## Phase 4 live virtual keyboard output and neutral observation

After stopping only the Tartarus preset in `input-remapper` (recording the exact restore command first), launch the live editor from a normal desktop terminal:

```sh
build/dev/bin/xkeys --live
```

This connects to (or starts) `xkeysd --live` on `$XDG_RUNTIME_DIR/xkeys/service.sock`. Selecting, editing, saving, or running **Test** never opens `/dev/uinput`. Clicking **Activate** acquires the verified Tartarus group, creates the `"xkeys virtual keyboard"` via `/dev/uinput` (autorepeat disabled), and emits shortcuts in binding order with balanced releases.

### Neutral verification procedure

1. **Create or select a temporary trial profile** and verify selecting/saving does not activate it.
2. **Click Activate** and verify the banner reads `Active: <profile> · Layer 1 · Emitting shortcuts`.
3. **Verify emitted shortcuts in a neutral Wayland viewer** (for example `wev` or an empty neutral editor window — never run user-writable build-tree binaries with `sudo`). If your session grants unprivileged read access to the virtual keyboard node, `build/dev/bin/xkeys-output-observer` also observes `"xkeys virtual keyboard"` read-only as the regular desktop user.
4. **Verify chords, blanks, and layers in a neutral viewer:** press a bound key, a Blank key (must emit nothing), overlapping chords sharing a modifier, and Layer 2 (`thumb` + bound key, testing both thumb-first and key-first release orders). Confirm exact balanced press/release delivery in the neutral viewer.
5. **Editor closure persistence:** close the `xkeys` window while **Active** and confirm pad shortcuts continue working. Reopen `build/dev/bin/xkeys --live` and confirm the Active banner reappears without interrupting mappings.
6. **Deactivate & handoff:** click **Deactivate** (verifies owned keys release, virtual keyboard closes, and factory behaviour returns), stop the service (`Stop service` or `build/dev/bin/xkeysd --live --stop`), and restore any prior `input-remapper` preset.

## Phase 5 bind by feel and shared recording editor

Launch the live editor directly (keyboard recording is enabled by default in `--live`, while `--demo` keeps recording opt-in via `--recording`):

```sh
build/dev/bin/xkeys --live
```

1. **Enter Edit:** select a profile and click **Edit**. Confirm virtual output stays closed and the banner reads `Editing <profile> · Bind by feel ready...`. If a Tartarus control is held or another remapper (`input-remapper`) currently grabs the pad (`-EBUSY`), **Edit** fails closed with an actionable hint rather than risking stray live shortcuts; if the pad is unplugged (`NotFound`), **Edit** falls back to mouse-only selection with an honest status note.
2. **Physical/mouse selection parity:** press physical buttons on the Tartarus V2 (keys, wheel, D-pad, thumb). Confirm each press highlights and selects that exact control in `BindingEditor` identically to clicking it, while emitting **zero** factory or mapped shortcuts to any window.
3. **Layer 2 independence:** switch **Edit layer** to **Layer 2** and press a physical pad button without holding the thumb button; confirm it selects that control on Layer 2.
4. **Record, review, cancel, save, clear:** bind one control by feel and one by mouse (recording a chord such as `Ctrl+Alt+E` and a desktop-bound chord), verify bumping a pad key mid-recording or while reviewing a draft does **not** change selection or discard the draft, cancel one change, clear one slot, save another, and verify the active binding only updates after explicitly clicking **Activate** or **Test**.
5. **Safe Edit exit:** close the editor window while in **Edit** and confirm the service releases pad grabs cleanly and returns to `Inactive` (factory pad restored).

## Phase 6 Omarchy theme, typography, and layout

Launch the live editor on an Omarchy desktop:

```sh
build/dev/bin/xkeys --live
```

1. **Clean empty state:** before choosing a profile, confirm the keypad is hidden, the empty-state card appears cleanly, and no `"Inactive (factory pad)"` banner clutters the top-right bar.
2. **Active mode highlights:** choose a profile and step through **Edit**, **Test**, and **Activate**. Confirm the current mode button carries a solid accent highlight matching **Layer 1** / **Layer 2**, while **Deactivate** stays unhighlighted.
3. **Action labels and selection vs. press contrast:** confirm controls with a saved action label show the action name prominently with the key number secondary. In **Edit**, confirm a selected control shows the crisp accent border + top bar; in **Test**, confirm physically holding a control fills the tile solidly and `TestPopup` displays the action label and shortcut.
4. **Live Omarchy theme switch:** while the editor is open (and optionally while a profile is **Active** or in **Test**), switch Omarchy themes between a dark theme (e.g. Matte Black) and a light theme (e.g. Catppuccin Latte) via `omarchy-theme-set` (or the Omarchy theme menu). Confirm window background, surfaces, borders, text contrast, and button highlights update immediately without restarting `xkeys`, losing the selected profile, or dropping the active Tartarus session.
5. **Hyprland rounding & font size:** confirm corners match your Hyprland `decoration:rounding` setting (sharp `0` on default Omarchy, rounded when Hyprland rounding is non-zero and reloaded), and that resizing the window down to `880×680` keeps all buttons, D-pad targets, wheel controls, and `BindingEditor` readable without clipping.
6. **Clean disconnect state:** click **Stop service** and confirm the UI shows a single disconnected state card and top-right status indicator without repeating `"Disconnected"` across multiple banners.

## Phase 7 recovery and failure checks

### Automated recovery suite

Run the synthetic recovery integration suite (uses synthetic Tartarus descriptors, pipes, fake output, and an injectable `SleepMonitor` — never opens `/dev/input` or `/dev/uinput`):

```sh
cmake --preset dev
cmake --build --preset dev
ctest --test-dir build/dev -L recovery --output-on-failure --no-tests=error
```

The `recovery` suite verifies:
- Unplug during a held shortcut immediately releases all owned virtual keys, closes virtual output, clears remapper state, enters `Fault`, rejects partial/wrong/ambiguous/busy/non-neutral reconnects, and resumes `Active` only once the verified Tartarus V2 group is present with all controls neutral (without replaying stale held presses).
- `SYN_DROPPED` drains stale sync events, releases all owned virtual keys, verifies neutrality, retains grabs while waiting for held controls to release, and resumes cleanly without replaying stale presses.
- System suspend (`PrepareForSleep(true)`) releases owned output, closes virtual output, releases pad grabs, preserves activation/Test intent while pausing reconnect polling, and resumes cleanly on `PrepareForSleep(false)` only after verified neutral re-acquisition (while `Inactive` stays `Inactive`).
- Screen lock/unlock does not deactivate or suppress an `Active` profile.
- Test client disconnect leaves `Suppressed` with grabs retained; Edit client disconnect releases grabs and returns to `Inactive`; unexpected service termination is clearly reported on disconnect and reconnect (noting factory behaviour returned while down and the restarted service starts `Inactive`).
- Rapid/concurrent requests serialize cleanly and **Deactivate** restores factory behaviour from every non-Inactive state (`Active`, `Test`, `Suppressed`, `Fault`, `Edit`).

### Manual failure checks on the physical pad

With `xkeysd --live` and `xkeys --live` running against a saved profile:

1. **Unplug / reconnect while holding a bound key:** activate a profile, hold a bound pad key over a neutral text window, unplug the Tartarus V2, and verify no virtual key sticks (`wev` or neutral editor shows balanced key release) and the UI enters `Fault`. Reconnect the pad while holding a button and confirm it stays in `Fault`; release all controls and confirm `Active` resumes without replaying the earlier chord.
2. **Suspend / resume:** with a profile `Active`, suspend the machine (`systemctl suspend`) and wake it. Confirm no keys are stuck after wake, and that `Active` resumes only once the pad finishes re-enumerating with all controls neutral. Repeat while `Inactive` and confirm the service remains `Inactive` after wake.
3. **Screen lock / unlock:** with a profile `Active`, lock and unlock the desktop (`hyprlock` / Omarchy lock). Confirm the profile remains `Active` and pad shortcuts continue working without reactivating.
4. **Unexpected service loss & restart (open and closed editor):** while `Active`, terminate the daemon (`pkill -KILL -x xkeysd`). Confirm the pad returns to factory behaviour, the open editor reports that the service stopped unexpectedly and factory behaviour returned, and clicking **Start service** reconnects in `Inactive` mode with a clear restart notice. Repeat with the editor closed before `pkill -KILL -x xkeysd`, then relaunch `xkeys --live` and confirm the restarted service detects the stale socket and reports the unexpected stop and `Inactive` startup cleanly.
5. **Deactivate escape hatch:** verify clicking **Deactivate** returns factory behaviour from `Active`, `Test`, `Suppressed`, `Fault`, and `Edit`.

## Phase 7 packaging, install, and remapper handoff

### Automated install suite

Run the staged install/packaging suite (uses a temporary `DESTDIR` staging tree and temporary sockets — never writes to host directories or opens hardware):

```sh
cmake --preset dev
cmake --build --preset dev
ctest --test-dir build/dev -L install --output-on-failure --no-tests=error
```

The `install` suite verifies:
- `xkeys --help`, `xkeys --version`, `xkeysd --help`, and `xkeysd --version` exit `0` and report `0.1.0` headless with no display or device access.
- Bare `xkeys` defaults to live mode, `--demo` and `--live` are mutually exclusive, and `xkeysd` requires an explicit `--demo` or `--live` flag.
- `DESTDIR=<tmp> cmake --install` (with both default and overridden `--prefix`) stages the exact five-file inventory (`bin/xkeys`, `bin/xkeysd`, `bin/xkeys-record`, `share/applications/xkeys.desktop`, `share/systemd/user/xkeysd.service`) with `0755`/`0644` permissions, quoted desktop entry fields (`StartupWMClass=xkeys`), and an unprivileged `systemd` user unit (`--live`, `TimeoutStopSec=10`, `graphical-session.target`, zero `ExecStop=` or root directives).
- Staged uninstall removes all five xkeys-owned files while preserving personal profile files intact, and rejects tampered or traversal manifests without partial deletion.
- Fresh `xkeysd --live` starts and restarts always begin strictly `Inactive` with saved profiles available and zero active profile or grabs, and competing grabs fail closed with an explicit `input-remapper` busy error.

### Phase 7.3.2 manual packaging, reboot, and handoff checklist

After inspecting the staged `DESTDIR` preview and installing to your chosen prefix (see [development-baseline.md](development-baseline.md#version-cli-and-installable-packaging-010)):

1. **Installed CLI & user service:** verify `xkeys --version` and `xkeysd --version` report `0.1.0`, enable/start `systemctl --user enable --now xkeysd.service`, and verify `systemctl --user status xkeysd.service` runs as your normal desktop user with zero active profile.
2. **Launch-or-focus:** run `omarchy-launch-or-focus '^xkeys$' 'uwsm app -- xkeys'` twice (including after switching to another workspace); confirm the first opens the window and the second focuses the existing window without changing the active profile or mode.
3. **Two-way `input-remapper` handoff:** stop only the Tartarus preset in `input-remapper-control`, activate a saved profile in `xkeys`, and verify shortcuts in a neutral window. Click **Deactivate** in `xkeys` and verify factory behaviour returns, then restore your `input-remapper` preset and confirm `input-remapper` works cleanly again. Also confirm that trying to activate `xkeys` while `input-remapper` holds the pad fails closed with an explicit busy hint.
4. **Reboot & login:** reboot or log out/in with `xkeysd.service` enabled; confirm `xkeysd` starts `Inactive` with saved profiles intact and no pad grabs until you explicitly choose **Test** or **Activate**.
5. **Clean uninstall:** stop/disable `xkeysd.service`, run `cmake --build <build-dir> --target uninstall`, confirm the five installed files are removed, and confirm `$XDG_CONFIG_HOME/xkeys/profiles` is preserved untouched.

## Start the recording-enabled editor

From the checkout:

```sh
build/dev/bin/xkeys --demo --recording
```

The ordinary `--demo` launch keeps keyboard recording disabled. If that editor is
already open, close its window before relaunching with `--recording`; launch-or-focus
focuses an existing window and does not change its startup options. The profile
service can remain running.

Choosing a profile immediately shows its saved bindings as a read-only preview.
Use **Layer 1** and **Layer 2** to inspect both sets without entering Edit, starting
recording or activating output. The keypad cannot simulate presses in preview.
If another profile is already active, it keeps running and remains named in the
active-profile banner; the preview identifies the selected profile separately.

Choose **Edit** to change bindings, then choose the intended recording keyboard.
A uniquely identified multi-transport keyboard (such as wired and wireless-receiver routes
for one physical keyboard) appears as one logical keyboard; all of its currently verified
keyboard-bearing routes are acquired together. A
changed connection or fingerprint requires fresh selection. Do not change transport
mid-chord. Other devices remain outside the selected capture boundary.

## Layer-one assignment

1. Click on-screen button **03**. Its saved binding must appear without starting
   recording or a countdown. You can select another button or clear a binding
   without capturing the keyboard. Click **Start recording**, then wait until the
   card invites you to press a shortcut. Preparing is not Ready; keep keys released
   while it prepares.
2. Press **Ctrl+Alt+F**, then release all keys. The card must show that draft clearly,
   separately from the previously saved shortcut.
3. **Save** must update button 03's saved label without activating the profile.
4. Select 03 again, click **Start recording**, record another chord, then
   **Cancel draft**. The prior saved binding must remain. **Clear binding** removes
   the saved assignment explicitly.

No keyboard events should reach another app or trigger a compositor shortcut during
Ready/Recording. A failure before Ready must report an error rather than invite typing.

## Layer-two assignment and simulation

1. In **Edit**, select **Layer 1**, choose button **03**, and record/save
   **Ctrl+Alt+F**. Select **Layer 2**: its saved binding and map labels must reflect
   that layer, with no capture or countdown starting automatically.
2. On the same button, explicitly start recording and save **Ctrl+Alt+E**.
   Switch between the layers: each must retain its own shortcut, and output stays off.
3. On Layer 2, record another draft and **Cancel draft**. Repeat and switch to
   Layer 1 before saving: the draft must be discarded, with both saved bindings
   intact. Layer switching is disabled while recording, stopping or saving.
4. Return to Layer 2 and **Clear binding**. Layer 2 must show Blank while Layer 1
   retains Ctrl+Alt+F. Record/save Ctrl+Alt+E on Layer 2 again. Close the editor
   using the window manager's close shortcut (Super+W on the review desktop), then
   reopen it with the command above. Select the same profile: its saved bindings
   must appear immediately, with both layers available for read-only preview.
   Editing, recording and activation must remain off until explicitly requested.
   The window has no built-in close button.
5. Choose **Edit**, then enable **Hold thumb for Layer 2**. The thumb tile reads Layer 2 and cannot record
   its own shortcut while this setting is enabled. It remains possible to inspect
   and clear its stored shortcut. Editing Layer 2 is possible with this setting
   off, but using Layer 2 during playback requires enabling it.
6. Click **Activate**, then enable **Hold controls** in the simulator. Click the
   on-screen thumb, then button 03: the result must be Ctrl+Alt+E on Layer 2.
   Release the thumb first: the map returns to Layer 1, but held output remains
   Ctrl+Alt+E until button 03 is released. Repeat with button 03 released first;
   both sequences must end with Held output: None. A plain button 03 press uses
   Ctrl+Alt+F. A blank Layer 2 button must resolve to Blank.
7. Repeat the desktop overlap and mouse Cancel/focus-loss checks below on Layer 2.
   Judge whether the edited layer, saved shortcut and unsaved draft are clear.

All pad presses in this `--demo --recording` checklist use on-screen simulation (use
`xkeys --live` or bare `xkeys` for physical Tartarus V2 selection and virtual keyboard
output). Hands-on acceptance is recorded separately from the automated checks.

## Desktop overlap check

After the basic trial succeeds, record an existing harmless desktop-bound chord
whose effect is easy to observe. Confirm that its desktop action does not occur
while recording. The editor should report the known overlap and offer **Use binding
anyway** or **Record different**. Choosing the latter must preserve the old saved
binding until another recording is explicitly saved.

The overlap inventory is advisory and cannot enumerate every application's private
hotkeys. Recording protection and playback are separate; in `--demo --recording` mode,
output remains simulated without touching `/dev/uinput`.

## Cancellation and recovery

Click **Start recording** before each recovery check. Check mouse Cancel and focus
loss while recording. Release held keys promptly; the helper may drain for up to
two seconds. Let an idle recording reach its ten-second
capture timeout, then confirm the keyboard works normally and no draft was saved.
The helper also has a fifteen-second total limit and a separate parent watchdog.

The supervised fault trial should additionally exercise a held-key timeout and a
release-only binding, then verify normal keyboard operation and no unexpected action.
That physical fault-path acceptance is not implied by passing fake tests. If recovery
is needed, a terminal can stop this user's recorder helpers without stopping the
profile service:

```sh
pkill -TERM -x xkeys-record
```

An unresponsive helper can be forcibly terminated with `pkill -KILL -x xkeys-record`.
Release physical keys and verify normal input afterward. Do not leave a recording
helper running for unrelated keyboard use.

## Automated checks

Use the commands in [the development baseline](development-baseline.md). Default
CTest uses synthetic event streams, helper fixtures and temporary profiles; it does
not acquire physical input devices. The metadata-only inventory command is:

```sh
build/dev/bin/xkeys-record --list
```

Listing uses udev/sysfs metadata and filesystem access checks, not evdev event reads.
Keep local hardware inventories, profiles, traces and captures out of commits.
