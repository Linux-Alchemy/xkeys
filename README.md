# xkeys

`xkeys` (`0.1.0`) is a native C++20 / Qt Quick desktop application and unprivileged
session remapping daemon for **Omarchy (Hyprland Wayland)** that binds keyboard
shortcuts to a **Razer Tartarus V2** by pressing the controls and keys you want to use.

Instead of typing key names into a text box, you select a pad control by clicking it on
the visual map or pressing it on the Tartarus V2 (**bind by feel**), then play the
desired keyboard shortcut on your regular keyboard.

---

## Supported Hardware & Scope (`0.1.0`)

- **Supported remapping device:** Razer Tartarus V2 (`1532:022b`, 3-interface USB HID group)
  on Linux / Omarchy (Hyprland Wayland).
- **Supported outputs:** Recorded keyboard chords emitted as balanced key-down / key-up
  events through an unprivileged `/dev/uinput` virtual keyboard (`"xkeys virtual keyboard"`).
- **Omarchy integration:** Follows the active Omarchy theme (`colors.toml`), text size
  (`shell.toml`), and Hyprland corner rounding (`decoration:rounding`) read-only, without
  modifying Omarchy-owned files.
- **Explicit v1 boundaries:** `0.1.0` does **not** claim full `input-remapper` parity,
  multi-device profiles, mouse-button output remapping, automatic profile switching, or
  RGB lighting control.

---

## Prerequisites

`xkeys` builds strictly against installed system packages (no build step downloads
dependencies):

- **Toolchain:** Clang (C++20), CMake `>= 3.25`, GNU Make, `pkg-config`
- **Libraries:** Qt 6 (`>= 6.12`: `Core`, `DBus`, `Gui`, `Network`, `Qml`, `Quick`,
  `QuickControls2`, `Test`), `libevdev`, `libudev`, `xkbcommon`
- **Permissions:** Runs strictly as your normal desktop user — **no root daemon, no `sudo`,
  no custom udev rules, and no blanket `input` group membership.** Your session's existing
  `uaccess` / device ACLs must grant read access to the Tartarus V2 interfaces, the
  recording keyboard, and read/write access to `/dev/uinput`.

See [docs/development-baseline.md](docs/development-baseline.md) for verified Omarchy
versions and the full engineering check suite.

---

## Build, Preview, Install, and Uninstall

### Build and verify

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev --output-on-failure --no-tests=error
```

Check version and CLI usage (runs headless without opening hardware or a display):

```sh
build/dev/bin/xkeys --version
build/dev/bin/xkeys --help
build/dev/bin/xkeysd --version
build/dev/bin/xkeysd --help
```

### Stage preview before installing

Always inspect the exact installed file list in a temporary staging root (`DESTDIR`)
first:

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build/release
stage="$(mktemp -d)"
DESTDIR="$stage" cmake --install build/release
find "$stage" -type f -ls
rm -rf "$stage"
```

Exact 5-file inventory under `<prefix>` (owned by your desktop user):

| Path | Mode | Purpose |
| --- | --- | --- |
| `<prefix>/bin/xkeys` | `0755` | Qt Quick editor (defaults to live mode; `--demo` stays hardware-free) |
| `<prefix>/bin/xkeysd` | `0755` | Session-user remapping daemon (`--live` or `--demo`) |
| `<prefix>/bin/xkeys-record` | `0755` | Bounded one-shot keyboard capture helper |
| `<prefix>/share/applications/xkeys.desktop` | `0644` | Desktop entry (`StartupWMClass=xkeys`) |
| `<prefix>/share/systemd/user/xkeysd.service` | `0644` | Unprivileged `systemd --user` unit (`graphical-session.target`) |

### Install and enable the user service

```sh
cmake --install build/release
systemctl --user daemon-reload
systemctl --user enable --now xkeysd.service
```

Launch or focus the editor on Omarchy without changing the active profile or runtime mode:

```sh
omarchy-launch-or-focus '^xkeys$' 'uwsm app -- xkeys'
```

Optional `~/.config/hypr/bindings.lua` entry (choose your own `<YOUR_COMBO>`; `xkeys`
never modifies Hyprland configuration automatically):

```lua
o.bind("<YOUR_COMBO>", "xkeys", 'omarchy-launch-or-focus "^xkeys$" "uwsm app -- xkeys"')
```

### Uninstall (preserves profiles)

Uninstall removes **only** the five `xkeys`-owned installed files and leaves saved
profiles under `$XDG_CONFIG_HOME/xkeys/profiles` untouched:

```sh
systemctl --user disable --now xkeysd.service 2>/dev/null || true
cmake --build build/release --target uninstall
```

---

## Walkthrough: Creating & Using Two Profiles

Opening `xkeys`, selecting a profile, or saving edits **never activates** the pad or
takes over hardware. Activation always requires explicitly clicking **Activate**.

### 1. Create a single-layer shortcut profile (example: `Workflow Shortcuts`)

1. Launch `xkeys` (`omarchy-launch-or-focus '^xkeys$' 'uwsm app -- xkeys'`).
2. Click **New profile**, name it `Workflow Shortcuts`, and select it. Both layers start
   **Blank** (a Blank control emits nothing and suppresses factory pad keys when active).
3. Click **Edit**. With the Tartarus V2 connected, **bind by feel** is ready: press pad
   key `01` on the physical Tartarus (or click `01` on the map) to select it.
4. Pick your recording keyboard from **Recording device**, click **Start recording**,
   wait for **Press your shortcut**, then press and release a chord such as `Ctrl+Alt+E`.
5. Optionally enter a short action label (e.g. `Quick Save`) and click **Save** (or
   **Cancel draft** to keep the prior binding, or **Clear binding** to return the slot to
   **Blank**). If a chord overlaps a Hyprland or virtual-terminal binding, `xkeys` warns
   you so you can choose **Use binding anyway** or **Record different**.
6. Repeat for any additional keys, then click **Test** or **Activate** when ready.

### 2. Create a two-layer profile (example: `Game Two-Layer`)

1. Create and select a second profile named `Game Two-Layer`, then click **Edit**.
2. Enable **Hold thumb for Layer 2**. The small thumb button above the D-pad becomes a
   dedicated layer switch (holding it activates Layer 2; releasing returns to Layer 1;
   it emits no shortcut itself).
3. On **Layer 1**, select key `01`, record `1`, and click **Save**. *(Save each control
   before switching layers — switching layers discards any unsaved draft.)*
4. Switch to **Layer 2**, select key `01`, record `Shift+1`, and click **Save**. You can
   preview either layer at any time without activating output.

### 3. Verify in `Test` mode vs. `Active` output

- **`Test` mode (non-injecting):** Acquires and suppresses the Tartarus V2 without
  opening `/dev/uinput`. Pressing any pad control lights up its tile and opens
  `TestPopup` beside the map showing the resolved action label and shortcut — or
  **Blank** for unassigned controls. Nothing is injected into focused applications.
- **`Active` mode (live virtual keyboard):** Emits balanced key-down / key-up events
  through `"xkeys virtual keyboard"`. Holding a pad key holds its shortcut until the pad
  key is released (keeping the binding chosen at key-down even if the thumb layer key is
  released first). Wheel notches tap their bound chord. Closing the editor or locking
  the screen keeps an `Active` profile running.
- **`Deactivate`:** Releases all held virtual keys and exclusive pad grabs, restoring
  normal factory Tartarus V2 behaviour immediately.

### Physical Keycodes & Keyboard Layouts

Saved profiles store layout-independent physical Linux `EV_KEY` codes:

- **Recording & editor labels:** When recording (and in the editor once prepared for the
  selected recording keyboard), chord labels are resolved against that keyboard's active
  Hyprland layout via `xkbcommon`. Outside that prepared recording context — including
  `TestPopup`, whose resolved labels come directly from `xkeysd` — standard physical
  `EV_KEY` key names are shown.
- **Emitted playback:** In `Active` mode, `"xkeys virtual keyboard"` emits the stored
  physical `EV_KEY` codes. Switching Hyprland keyboard layouts changes how applications
  interpret those physical codes without silently mutating the saved profile.

---

## Recovery, Limits & `input-remapper` Handoff

### Recovery and known limits

- **Startup & restart:** Every login, reboot, or `xkeysd` restart starts strictly
  **Inactive** with zero pad grabs and all saved profiles ready for manual activation.
- **Unplug / reconnect & `SYN_DROPPED`:** Immediately releases all owned virtual keys,
  clears input state, enters `Fault`, and resumes only after verifying the Tartarus V2
  3-interface group with **all controls released (neutral)**. Never replays a chord held
  before disconnect.
- **Screen lock vs. suspend:** Locking/unlocking the screen (`hyprlock`) preserves an
  `Active` session. System suspend (`systemd-logind` `PrepareForSleep` with a `"delay"`
  inhibitor lock) releases held outputs before sleep and resumes an `Active` profile on
  wake only after identity and neutral-input checks pass (an `Inactive` session stays
  `Inactive`).
- **Unexpected daemon termination (`SIGKILL`/crash):** If `xkeysd` dies abruptly, the
  kernel releases its `EVIOCGRAB` descriptors and factory pad behaviour returns until
  `xkeysd` restarts (suppression cannot be guaranteed after process death). On restart,
  `xkeysd` detects the stale socket, starts `Inactive`, and surfaces the unexpected-stop
  notice in the editor.
- **Scroll wheel encoder:** `wheelUp` / `wheelDown` decode normal `REL_WHEEL` detents
  directly without speculative chatter filtering; on a worn encoder, leaving wheel slots
  **Blank** suppresses stray wheel output.
- **Quiet diagnostics:** Normal operation logs no recorded keyboard contents. For
  hardware-free exploration without touching devices, run `xkeys --demo`.

### Two-way handoff with `input-remapper`

Only one remapper can grab the Tartarus V2 at a time. `xkeys` never stops or alters
`input-remapper` automatically; a competing grab fails closed with an explicit busy error.

- **Hand off to `xkeys`:**
  ```sh
  input-remapper-control --command stop --device "Razer Razer Tartarus V2"
  ```
  Then open `xkeys` and explicitly click **Test** or **Activate**.
- **Hand back to `input-remapper`:** Click **Deactivate** in `xkeys` (or run
  `xkeysd --live --stop`), then restore your preset:
  ```sh
  input-remapper-control --command start --device "Razer Razer Tartarus V2" --preset "<YOUR_PRESET>"
  ```

---

## Documentation & License

- [OUTLINE.md](OUTLINE.md) — v1 product goals and boundaries
- [GLOSSARY.md](GLOSSARY.md) — canonical domain and architecture terms
- [docs/development-baseline.md](docs/development-baseline.md) — toolchain, build checks, packaging, and handoff reference
- [docs/testing.md](docs/testing.md) — automated test labels and hands-on verification checklists
- [docs/decisions/](docs/decisions/) — Architecture Decision Records (`0001`–`0008`)
- [CONTRIBUTING.md](CONTRIBUTING.md) — branch, PR, and review workflow

**License:** A public open-source license has not yet been selected; all rights remain
with the repository maintainer until a `LICENSE` file is explicitly chosen prior to
public release.
