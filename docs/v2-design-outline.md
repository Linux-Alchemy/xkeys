# xkeys v2 — Multi-Device & App Flow Design Outline

> **Status:** Working draft on branch `design/v2-multi-device-and-entry`
> **Scope boundary:** Does not alter the Tartarus v1 contract in [OUTLINE.md](../OUTLINE.md) or Phases 7–8 on `master`.

## 1. Vision — Shaping xkeys Toward Its Final Form

With the Tartarus V2 core runtime, virtual keyboard output, bind-by-feel recording, and Omarchy theming working, v2 turns `xkeys` from a single-pad utility into a general Omarchy peripheral remapper without losing v1's restraint or safety guarantees:

- **Discover any input device**, not just Razer gear.
- **Give the app a proper front door:** a brief title screen into a clean Home/Hub view of Profiles and Devices rather than dropping straight into a Tartarus layout.
- **Support multi-device profiles** (e.g. a Warcraft profile spanning a keypad and a mouse) while keeping single-device profiles uncluttered.
- **Defer the privilege/password question** until general non-`uaccess` device binding forces a concrete decision.

---

## 2. Proposed Screen & Navigation Flow

```mermaid
flowchart LR
    Launch["Launch xkeys"] --> Title["1. Title Screen<br/>(600–900 ms placeholder;<br/>click/key skips)"]
    Title --> Devices["2a. Devices View<br/>(default landing;<br/>top-left: Devices | Profiles)"]
    Devices <-->|"Top-left switch"| Profiles["2b. Profiles View<br/>(all profiles + New Profile)"]
    Devices -->|"Select Device"| DevProfiles["Device Profiles View<br/>(profiles using this device<br/>+ New Profile pre-checked)"]
    Devices -->|"New Profile"| Picker["New Profile Sheet<br/>Name + multi-select device list<br/>→ Create Profile"]
    DevProfiles -->|"New Profile"| Picker
    Profiles -->|"New Profile"| Picker
    DevProfiles -->|"Select Profile"| Workspace["3. Profile Workspace<br/>Preview / Edit / Test / Activate"]
    Profiles -->|"Select Profile"| Workspace
    Picker --> Workspace
    Workspace -->|"1 device"| Single["Direct Device View<br/>(no device tabs)"]
    Workspace -->|"2+ devices"| Tabbed["Tabbed Device View<br/>[ Device A ] [ Device B ]"]
```

### 2.1 Title Screen (Placeholder First — Settled)
- Shown briefly on cold launch (**600–900 ms** auto-transition), with **any click or keypress skipping immediately**.
- Starts as a minimal, Omarchy-themed placeholder so we can evaluate pacing and fit in the overall flow; visual polish/creativity comes later.
- Focusing an already-running window via `omarchy-launch-or-focus` never replays the title screen and never changes active runtime mode.

### 2.2 Top-Level Navigation — `Devices` and `Profiles` (Settled)
Inspired by `input-remapper`'s clean top-left navigation, without its third `Editor` shortcut that jumps back to the last-edited item:
- **Top-left view buttons:** **`Devices`** and **`Profiles`** only.
- **`Devices` view (initial landing after title screen):** Lists currently discovered physical input devices (name, device class icon, connection/access state).
  - Selecting a device opens a dedicated view showing **all profiles that include that device** (single-device and multi-device profiles alike), plus a quick **New Profile** action with that device pre-selected in the picker.
- **`Profiles` view:** Lists all saved profiles across the system with device badges (e.g. `Tartarus V2`, or `Tartarus V2 + Mouse`), live status (`Active` / `Test` / `Inactive`), and **New Profile**.
- Opening the app or browsing `Devices` / `Profiles` never activates a profile or grabs hardware.

### 2.3 New Profile & Expanding Existing Profiles — Multi-Device Picker
- Clicking **New Profile** opens a creation screen/modal with:
  - Profile name field.
  - A **multi-select list of discovered devices** (choose 1 device for simple profiles like TopstepX, or 2+ devices for setups like Warcraft).
  - **Create Profile** button (creates a blank profile scoped to the selected device set and opens it in the workspace).
- **Expanding/editing device membership (Settled):** In **Edit** mode, Matt can add additional device(s) to (or remove them from) an existing profile so a single-device profile can grow into a multi-device profile without rebuilding it from scratch.

### 2.4 Profile Workspace (Adaptive Single vs. Multi-Device)
- **Single-device profile (1 device):** Renders the device view directly with **no device tab bar** — keeping everyday one-device setups clean and direct.
- **Multi-device profile (2+ devices):** Renders a clean **tab strip** at the top of the workspace to switch between devices (`[ Tartarus V2 ] [ Basilisk V2 ]`) while editing or testing within that single profile.
- **Activate / Deactivate / Test** operate on the profile as a whole rather than forcing per-device micromanagement.

---

## 3. General Device Discovery & Two-Tier Device Views

Building on [ADR 0007](decisions/0007-device-modules.md) (`DeviceSpec` + shared `evdev_group`) and behavioural evidence from `input-remapper` (`groups.py`):

### Discovery (Metadata-First, Unprivileged)
- Enumerate all candidate input devices via `udev`/sysfs metadata (never opening `/dev/input/event*` just to list devices).
- Group sub-interfaces belonging to the same physical hardware by deterministic physical identity (`bustype` + `vendor` + `product` + `uniq` + physical USB/wireless-receiver/Bluetooth parent path), sorting deterministically so identical devices stay stable.
- Support **wired USB, 2.4 GHz wireless receivers, and Bluetooth** (`bus=0005`) transports cleanly. Note that always-plugged USB wireless receivers (such as the BlackShark V3 Pro dongle or Keychron Link) remain visible to Linux even when the peripheral itself is powered off — that is expected OS behaviour, not a bug.
- Classify devices by capability bits (`keyboard`, `keypad`, `mouse`, `gamepad`, `touchpad`, `tablet`, `media/other`) and display an honest access badge (`Ready` vs `No access`) rather than trying to heuristically guess whether a real HID device is "worth" remapping.
- Exclude only obvious non-peripheral noise: `xkeys` virtual output devices, `input-remapper` virtual devices, power/sleep buttons, `Video Bus`, `PC Speaker`, `ALSA` jack-sense nodes, cameras, capability-less nodes, and security tokens (e.g. YubiKey).

### Two-Tier Device Representation (Including Modular Hardware)
Because arbitrary peripherals will not all have hand-drawn layouts — and some devices (such as a Razer mouse with magnetic swappable side plates like the Naga Trinity / Naga Pro) change their physical button count/layout without changing USB identity:
1. **Featured / Mapped Devices (`DeviceSpec` with layout):** Known hardware such as the Razer Tartarus V2 (and future modelled mice like the Razer Basilisk V2) gets a dedicated visual physical map (`Keypad.qml` style).
2. **Generic Discovered Devices (Fallback & Modular-Hardware View):** Any other discovered device — or a modular mouse whose side plate varies — uses a clean **bind-by-feel control list**: press a button on the device to capture/select that control, record the desired keyboard shortcut, and optionally attach a friendly action label.

### Live Host Inventory Snapshot (2026-12-30, Read-Only Sysfs Check)
Currently on `master`, `xkeys` only queries the Tartarus V2 (`1532:022b`) for remapping and USB typing keyboards (`Keychron Q1 Max`) for shortcut recording. Reading `/sys/class/input` metadata directly (without opening `/dev/input/event*` or requiring a password) already sees every device `input-remapper` lists:

| Physical Device | Bus / VID:PID | Event Nodes | User `rw` ACL (`reaper`) | Notes for v2 |
| --- | --- | --- | --- | --- |
| **Razer Tartarus V2** | USB `1532:022b` | 3 (`event22, 257, 261`) | `rw` (all 3) | Existing v1 mapped keypad |
| **Razer Basilisk V2** | USB `1532:0085` | 3 (`event13, 15, 260`) | `rw` (all 3) | **Primary v2 second device** — already user-accessible with zero password! |
| **Keychron Q1 Max** (wired + 2.4 GHz Link) | USB `3434:0810` + `3434:d030` | 9 (`event2`–`10`) | `rw` (all 9) | Already grouped as one logical recording keyboard in v1 |
| **Generic Blue Microphones** | USB `046d:0ab7` | 2 (`event11, 12`) | `rw` (both) | Consumer/mute button HID; candidate for audio/media category or filter |
| **Razer BlackShark V3 Pro PS** | USB `1532:101b` | 4 (`event17`–`20`) | no access (`00`) | Visible in metadata discovery; badge as no-access until privilege model settled |
| **Bose QuietComfort Earbuds** | Bluetooth `0094:0004` (`bus=0005`) | 2 (`event262, 263`) | no access (`00`) | Proves Bluetooth (`bus=0005`) grouping needs `phys`/`uniq` support, not USB-only |

*System/non-peripheral noise filtered out cleanly:* `Power Button`, `Video Bus`, `PC Speaker`, and `ALSA` jack-sense nodes (`HD-Audio`, `HDA NVidia`).

---

## 4. Multi-Device Profile Model & Runtime Rules (Settled Direction)

Today's schema v2 stores one top-level `"device"` string and one `"layers"` pair per profile. For multi-device profiles (future schema v3 + explicit migration/ADR):
- **Profile owns `1..N` device entries:** Each entry is keyed by stable device identity/spec and owns its own bindings and layers. Single-device v2 profiles map cleanly onto a 1-entry v3 profile.
- **One active profile at a time (Settled):** Only one profile can be active globally. Because a single profile can span multiple devices (e.g. `Warcraft` owning both keypad and mouse), there is no need to stack multiple concurrent profiles or arbitrate device-ownership collisions between them.
- **Partial hardware on Activate & mid-session disconnect notifications (Settled):**
  - If a multi-device profile is activated while one or more of its devices are unplugged/missing, activate every connected device that passes verification and surface **both** an in-app banner/badge **and** an Omarchy desktop notification naming the missing/disconnected device(s). Attach missing devices once plugged in and verified neutral. *(If zero devices in the profile are connected, fail clearly rather than pretending to activate.)*
  - If an active device disconnects mid-session, immediately release owned virtual keys for that device and emit an Omarchy desktop notification (plus in-app banner if open) so Matt knows even when the editor is closed.
  - **Omarchy notification seam:** Verified via `/usr/share/omarchy/bin/omarchy-notification-send` — Omarchy's native notifications use standard session D-Bus `org.freedesktop.Notifications.Notify` with optional hints (`urgency`, `omarchy-glyph`, `transient`, `omarchy-sticky`, `replaces_id`). Because `xkeys` already links `Qt6::DBus`, v2 can emit native Omarchy notifications directly over session D-Bus behind an injectable `Notifier` seam (zero shell spawning, supports `replaces_id` to update/clear a toast on reconnect).
- **Outputs stay keyboard shortcuts in v2 (Settled):** Mouse/keypad/other-device buttons act as *inputs* emitting keyboard shortcuts; remapping mouse button/wheel *outputs* is deferred to a later version.
- **Mouse pointer & unbound-button pass-through invariant (Settled):** Whenever a profile includes a mouse (such as the Basilisk V2 or a modular Razer mouse), cursor motion (`REL_X`/`REL_Y`) and unbound standard mouse buttons/scroll must continue working seamlessly across windows and monitors with or without a profile active. Exact Linux `evdev`/virtual-pointer pass-through mechanics will be settled in **ADR 0009** before Basilisk capture implementation.
- **Layers are strictly per-device (Settled):** Each device manages its own Layer 1 / Layer 2 state independently; holding a layer control on Device A never shifts layers on Device B.
- **Fail-closed safety preserved:** `LiveSession` manages `1..N` `DevicePort` instances per active profile, preserving v1's balanced virtual key release, neutral-input checks, and clean `Deactivate` returning all owned devices to factory behaviour.

---

## 5. Privilege / Password Model — Parked for Later

**Decision:** Deferred until general non-`uaccess` device binding requires settling it.

**Context captured from `input-remapper`:**
- `input-remapper` prompts for a password via `pkexec` (`input-remapper.policy`, `auth_admin_keep`) on GUI launch because it runs a temporary root `reader-service` whenever the user lacks `R_OK` on every `/dev/input/event*` node (while its permanent root systemd daemon handles injection).
- `xkeys` already lists devices via world-readable `udev`/sysfs metadata (zero password needed to open the app or browse devices) and runs unprivileged for `uaccess`/ACL devices like the Tartarus V2 and Keychron Q1 Max.
- Options saved for when we revisit this:
  - **A.** Unprivileged user daemon + opt-in per-device `uaccess` udev rules (no password prompts).
  - **B.** On-demand Polkit helper only when acquiring a device that returns `EACCES`.
  - **C.** Privileged daemon + `pkexec` reader (universal access, password on launch).

---

## 6. Behavioural Notes from `input-remapper` (Adopt vs. Diverge)

| Area | `input-remapper` approach | Proposed `xkeys` v2 direction |
| --- | --- | --- |
| Navigation hierarchy | `Devices → Presets → Editor` (1 preset = 1 device; `Editor` jumps to last edited) | `Title (600–900 ms) → Devices | Profiles` (top-left, no `Editor` jump) → `Device's Profiles` → `Profile Workspace` (1 profile = `1..N` devices) |
| Device grouping | Opens `/dev/input/event*`, groups by bus/VID/PID/uniq/phys, classifies by `EV_KEY`/`EV_REL`/`EV_ABS`, denylists YubiKey/virtuals | Same grouping/classification principles, but read-only via `udev`/sysfs metadata without opening event nodes |
| Generic device editing | List of recorded input→output mappings | Two-tier: bespoke physical map for modelled devices + bind-by-feel list for generic devices |
| Privilege on launch | `pkexec` password prompt up front if any `/dev/input/event*` lacks read access | Parked; metadata discovery stays password-free |

---

## 7. Settled Decisions & Remaining Open Items

### Settled on 2026-12-30
1. **Title screen:** 600–900 ms brief Omarchy placeholder on cold launch; click or keypress skips immediately.
2. **Entry navigation:** Top-left **`Devices`** and **`Profiles`** views (no `Editor` last-edited shortcut). Selecting a device opens a view listing the profiles that include that device.
3. **Device discovery policy:** Show all discovered physical HID devices (wired USB, 2.4 GHz wireless receivers, and Bluetooth) with honest type and access badges (`Ready` / `No access`), filtering only clear OS/virtual/security-token noise rather than fragile "is this mappable?" heuristics.
4. **Active profile concurrency:** One active profile at a time (multi-device needs live inside one profile).
5. **Expanding profiles:** Edit mode supports adding/removing devices on an existing profile.
6. **Partial hardware & mid-session disconnect notices:** Activate connected device(s) and notify via **both** in-app banner and native Omarchy desktop notification (`org.freedesktop.Notifications` over session D-Bus) on partial-device activation and mid-session device disconnect.
7. **Layers:** Strictly per-device (no cross-device layer shifting).
8. **Outputs scope:** Keyboard-shortcut outputs only for v2; mouse-button outputs deferred to a later version.
9. **Mouse cursor pass-through invariant:** Cursor movement and unbound mouse controls must work seamlessly across windows and monitors whether a profile is active or not (exact evdev/uinput pass-through seam to be captured in ADR 0009 before Basilisk capture).
10. **Target v2 hardware:** **Razer Basilisk V2** (`1532:0085`, already `rw` via `uaccess`) as the first second device, plus Matt's **changeable-side-plate Razer mouse** as a key real-world test of modular/generic bind-by-feel support.
11. **Password / privilege model:** Parked until non-`uaccess` device binding (e.g. BlackShark / Bose `rw=00` nodes) requires a concrete decision.

### Triggered ADRs / Next Steps for v2 Planning
- **ADR 0009 — Mouse capture & pointer pass-through:** Establish how `xkeysd` preserves smooth cursor motion and unbound clicks across windows/monitors while intercepting bound side/extra mouse buttons on the Basilisk V2 and modular Razer mouse.
- **ADR 0010 — Schema v3 (multi-device profiles) & IPC v4:** Define multi-device profile JSON structure, explicit v2→v3 upgrade/compatibility path, and partial-device active status snapshots.
- **ADR 0011 — Native Omarchy notifications seam:** Define the `org.freedesktop.Notifications` session D-Bus `Notifier` seam, `replaces_id` update/clear semantics, and headless test fake.
