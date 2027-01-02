# xkeys v2 — Orchestrated Build Plan

> **Companion to:** [v2-design-outline.md](v2-design-outline.md) (the what, why, and settled v2 decisions)
> **Baseline:** Builds atop accepted Tartarus v1 (`master`, Phases 1–8) and [ADR 0007](decisions/0007-device-modules.md) (`DeviceSpec` + shared `evdev_group`)
> **Build mode:** `orchestrated` · **Executor:** `vitruvius` · **Independent audit:** `code-auditor`
> **Glossary:** [GLOSSARY.md](../GLOSSARY.md) (extended as v2 terms settle)

**How to use this file:** Work top to bottom, one approved unit at a time.
Addresses use `V2.Phase.Task.Block` (e.g., `V2.1.2.1`) and are never recycled.
Do not cross any Phase Checkpoint until the engineering gate, independent
`code-auditor` gate, and Matt's hands-on gate all pass.

---

## Agent Delegation Protocol

When handed approved block addresses (e.g., "dispatch V2.1.1"):
1. Read the Phase header, Task header, [v2-design-outline.md](v2-design-outline.md), [OUTLINE.md](../OUTLINE.md), and [GLOSSARY.md](../GLOSSARY.md) first. Execute ONLY the approved block(s).
2. Respect the task's Don't Touch list. No wandering, no opportunistic refactors.
3. Ask first before: adding or upgrading any dependency, changing any declared public Skeleton/Interface, modifying files outside the named task, or touching schema/IPC formats outside the named ADR task.
4. Never: commit secrets, edit vendored code, or copy/translate source from referenced projects (`input-remapper` / `OpenRazer` supply behavioural evidence only).
5. Report completion with evidence: exact commands run and actual output. "Done ✓" is not evidence.
6. If blocked (missing prerequisite, contract ambiguity, terminology conflict), report by address and stop. Do not improvise around it.
7. Stop at every phase checkpoint. Matt must run and accept the build before any block of the next phase begins.
8. Work on one named branch per approved unit and open a PR. Never commit feature work to `master`, never merge without explicit authorization, and never force-push without approval.
9. Never suppress a warning, skip a test, or weaken a check to make a gate green.
10. Keep modules deep: prefer one cohesive module behind a small interface over scattered pass-through wrappers (apply the Deletion Test).
11. **Seam-First Red-Green TDD:** Write failing contract tests against the public seam first (*Red*), confirm they fail for the right reason, then implement the module body (*Green*).
12. **Active Glossary Discipline:** Use canonical terms from [GLOSSARY.md](../GLOSSARY.md) and Domain Terms below. Challenge any synonym clash before naming types or files.

---

## Build-Wide Quality Contract

Every engineering gate runs the full quality contract from the repository root (exit `0`, zero warnings/diagnostics, non-empty suites):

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

Hardware tests stay labelled `hardware` and excluded from default presets; default CTest uses fake devices, fake D-Bus/notifications, and temporary storage.

---

## System Shape

```mermaid
flowchart LR
    subgraph UI["xkeys Editor (Qt Quick / QML)"]
        Nav["TitleScreen → Devices | Profiles → Workspace"]
        Ctrl["Controller + ServiceClient"]
        Nav --> Ctrl
    end

    subgraph Daemon["xkeysd Service (Session User)"]
        Srv["ServiceServer (SO_PEERCRED, IPC v4)"]
        Sess["LiveSession (1 Active Profile, 1..N DeviceSlots)"]
        Store["ProfileStore (Schema v3, v2 compat)"]
        Remap["Per-Device Remapper Instances"]
        Srv --> Sess
        Sess --> Store
        Sess --> Remap
    end

    subgraph Seams["OS-Boundary Seams (Injectable)"]
        Disc["DeviceDiscovery (udev/sysfs metadata)"]
        Port["DevicePort (Tartarus / Mouse / Generic)"]
        OutKbd["OutputDevice (/dev/uinput keyboard)"]
        OutPtr["PointerPassThrough (/dev/uinput pointer)"]
        Notif["Notifier (org.freedesktop.Notifications)"]
        Sleep["SleepMonitor (logind PrepareForSleep)"]
    end

    Ctrl <-->|"Private Unix Socket"| Srv
    Sess --> Disc
    Sess --> Port
    Sess --> OutKbd
    Port --> OutPtr
    Sess --> Notif
    Sess --> Sleep
```

### Key Seams

| Seam | Pure Side (Caller) | Messy Side (Adapter) | How We Test Across It |
| :--- | :--- | :--- | :--- |
| Device Discovery | `LiveSession` / `Controller` | `UdevDeviceDiscovery` (sysfs/udev metadata, zero event opens) | `FakeDeviceDiscovery` with USB, 2.4 GHz receiver, Bluetooth, and `rw=00` fixtures |
| Multi-Device Persistence | `LiveSession` / `Controller` | `ProfileStore` (atomic `QSaveFile`, Schema v3 + v2 read) | Temp dir + v2/v3/corrupt/concurrent revision fixtures |
| Device Acquisition | `LiveSession` (`DeviceSlot`) | `TartarusDevicePort`, `MouseDevicePort`, `GenericDevicePort` | Fake `DevicePort` / synthetic pipe backends per slot |
| Pointer Pass-Through | `MouseDevicePort` | `UinputPointerDevice` (`/dev/uinput` relative pointer) | `FakePointerDevice` recording forwarded motion & unbound clicks vs intercepted bound buttons |
| Desktop Notifications | `LiveSession` | `DbusNotifier` (`org.freedesktop.Notifications` over session D-Bus) | `FakeNotifier` verifying `Notify` / `replaces_id` / `CloseNotification` without host D-Bus |

### File Map (Additive & Modified v2 Layout)

```text
docs/decisions/
  0009-mouse-passthrough.md        # Mouse capture + pointer/unbound-button pass-through
  0010-multi-device-profiles.md    # Schema v3 multi-device profiles & IPC v4
  0011-omarchy-notifications.md    # Native org.freedesktop.Notifications seam
src/core/
  device_spec.{h,cpp}              # DeviceSpec registry + GenericDeviceSpec + LayoutKind
  profile_store.{h,cpp}            # Schema v3 (1..N device entries) + explicit v2 compatibility
  remapper.{h,cpp}                 # Unchanged pure per-device layer resolver
src/linux/
  device_discovery.{h,cpp}         # General metadata-only USB/wireless/Bluetooth discovery
  mouse_port.{h,cpp}               # Mouse/generic DevicePort + pointer pass-through
  uinput_pointer.{h,cpp}           # Virtual pointer pass-through (/dev/uinput)
  notifier.{h,cpp}                 # Injectable Notifier seam + DbusNotifier (Qt6::DBus)
src/service/
  session.{h,cpp}                  # LiveSession managing 1..N DeviceSlots + partial activation
src/ipc/
  protocol.{h,cpp}                 # IPC v4 (discovered devices, multi-device profiles, per-slot status)
qml/
  TitleScreen.qml                  # 600-900 ms skippable cold-launch placeholder (polished in V2.5)
  DevicesView.qml                  # Discovered devices grid/list with type + Ready/No-access badges
  DeviceProfilesView.qml           # Profiles containing a chosen device + pre-checked New Profile
  ProfilesView.qml                 # All profiles with device badges + New Profile
  NewProfileDialog.qml             # Name + multi-select device checklist (also reused for Manage Devices)
  GenericControlList.qml           # Bind-by-feel control list for non-mapped / modular devices
  Main.qml                         # Top-left Devices | Profiles nav + adaptive Profile Workspace
```

---

## Domain Terms (Additions for `GLOSSARY.md`)

| Term | Canonical Meaning | Explicitly NOT |
| :--- | :--- | :--- |
| **Discovered Device (`DeviceInfo`)** | A grouped physical HID peripheral discovered via read-only `udev`/sysfs metadata (USB, 2.4 GHz receiver, or Bluetooth), carrying stable identity, capability class, and `Ready` / `No access` status. | An `/dev/input/eventN` number or an acquired grab handle. |
| **Device Binding Entry (`DeviceEntry`)** | One device's slice inside a multi-device `Profile`: device identity/spec, `thumbLayer` flag (if applicable), and two per-device binding layers. | A separate profile or global layer state. |
| **Device Slot (`DeviceSlot`)** | Runtime ownership state inside `LiveSession` for one `DeviceEntry` of the active profile (`Active`, `Waiting`, `Fault`, `Suppressed`), with its own `DevicePort` and `Remapper`. | A separate concurrent profile. |
| **Pass-Through Control** | An unbound control on a pointer device (cursor motion, standard clicks, scroll) forwarded untouched through virtual pointer output rather than silenced. | A keypad `Blank` slot (which suppresses factory input). |
| **Mapped vs. Generic View** | **Mapped:** bespoke physical layout (`Keypad.qml`) for modelled hardware (`Tartarus V2`). **Generic:** bind-by-feel control list (`GenericControlList.qml`) for arbitrary or modular-plate hardware. | A hardcoded device-specific screen for every vendor. |

---

## Critical Files

| File | Why It Exists | What Tends to Break There |
| :--- | :--- | :--- |
| `src/linux/device_discovery.cpp` | Groups multi-interface USB, wireless-dongle, and Bluetooth nodes deterministically without opening `/dev/input`. | Duplicate identical models swapping keys across reboots; Bluetooth nodes lacking USB parent sysfs paths. |
| `src/core/profile_store.cpp` | Persists Schema v3 multi-device profiles while honouring existing v2 Tartarus profiles. | Silent data loss during v2→v3 upgrade; duplicate device IDs inside one profile; partial writes. |
| `src/service/session.cpp` | Orchestrates 1 active profile across `1..N` `DeviceSlot`s with partial activation, hot-attach, and disconnect cleanup. | One disconnecting device tearing down healthy sibling devices, or failing to release only its own virtual keys. |
| `src/linux/mouse_port.cpp` | Intercepts bound mouse buttons while passing cursor motion and unbound clicks smoothly. | Cursor stutter/freeze, dropped button-up events on mode switch, or double-emitted clicks if grab/pass-through desyncs. |
| `qml/Main.qml` | Coordinates cold-launch title screen, top-left `Devices \| Profiles` nav, and adaptive 1-vs-N device workspace. | Title screen replaying on `omarchy-launch-or-focus`, stale tab index when removing a device, or mode drift on navigation. |

---

## Supporting Documents Backlog

- `docs/decisions/0009-mouse-passthrough.md` — Mouse capture & seamless cursor/unbound-button pass-through (Phase V2.4).
- `docs/decisions/0010-multi-device-profiles.md` — Schema v3 multi-device profiles & IPC v4 (Phase V2.2).
- `docs/decisions/0011-omarchy-notifications.md` — Native Omarchy session D-Bus notifications seam (Phase V2.3).
- `GLOSSARY.md` — Updated with settled v2 domain terms as each phase lands.

---

## Phase V2.1: General Metadata Discovery & App Entry Shell

**Phase goal:** Let `xkeys` discover every physical HID peripheral on the machine without opening event nodes or prompting for passwords, and establish the real front door (`Title Screen → Devices | Profiles → Device Profiles → Workspace`) without breaking any v1 Tartarus workflow.
**User-visible result:** Launching `xkeys` shows a brief 600–900 ms Omarchy placeholder title screen (click/keypress skips), then lands on **`Devices`** showing your real Tartarus V2, Basilisk V2, Keychron Q1 Max, Blue Microphones, BlackShark V3 Pro, and Bose QuietComfort Earbuds with honest type/transport and `Ready` / `No access` badges; top-left switches cleanly between **`Devices`** and **`Profiles`**; clicking Tartarus opens your existing Tartarus profiles and enters the working v1 workspace.
**Architectural lens:** *Read-only discovery seam & view-navigation separation* — separating metadata discovery (`DeviceDiscovery`) from hardware acquisition (`DevicePort`) lets the UI enumerate arbitrary USB/wireless/Bluetooth gear with zero grabs and zero privilege escalation.
**Files created / modified:** `src/linux/device_discovery.{h,cpp}`, `src/ipc/protocol.{h,cpp}`, `src/service/session.{h,cpp}`, `src/ui/controller.{h,cpp}`, `qml/{Main,TitleScreen,DevicesView,DeviceProfilesView,ProfilesView}.qml`, `tests/integration/device_discovery_test.cpp`, `tests/ui/navigation_test.cpp`, `CMakeLists.txt`.
**Phase constraint:** No Schema v3 changes yet, no Basilisk grabbing yet, no notifications yet; Tartarus v1 `Activate`/`Test`/`Edit` behaviour stays identical.

---

### Task V2.1.1: Unprivileged Multi-Transport Device Discovery (`DeviceDiscovery`)

**Files:** `src/linux/device_discovery.{h,cpp}`, `src/ipc/protocol.{h,cpp}`, `src/service/session.{h,cpp}`, `tests/integration/device_discovery_test.cpp`, `CMakeLists.txt`

**Skeleton:**
```cpp
namespace xkeys::pad {

enum class DeviceTransport { Usb, WirelessReceiver, Bluetooth, Other };
enum class DeviceClass { Keypad, Keyboard, Mouse, Gamepad, Touchpad, Tablet, Media, Other };
enum class AccessState { Ready, NoAccess, PartialAccess };

struct DiscoveredDevice {
    QString id;                 // Deterministic stable hardware group ID (never eventN)
    QString specId;             // Registered DeviceSpec ID if modelled (e.g. "razer-tartarus-v2"), else empty
    QString name;               // Shortest clean hardware group name (disambiguated deterministically)
    quint16 vendor = 0;
    quint16 product = 0;
    DeviceTransport transport = DeviceTransport::Other;
    DeviceClass deviceClass = DeviceClass::Other;
    AccessState access = AccessState::NoAccess;
    int interfaceCount = 0;
};

class DeviceDiscovery : public QObject {
    Q_OBJECT
  public:
    explicit DeviceDiscovery(QObject *parent = nullptr) : QObject(parent) {}
    virtual Result<QList<DiscoveredDevice>> list() const = 0;
  signals:
    void devicesChanged();
};

std::unique_ptr<DeviceDiscovery> createUdevDeviceDiscovery(QObject *parent = nullptr);

} // namespace xkeys::pad
```

**Contract:** `list()` enumerates `/sys/class/input` via `libudev` metadata only — it NEVER calls `open()` on any `/dev/input/event*` node. Groups multi-interface devices deterministically by `bustype + vendor + product + uniq + parent-topology` across USB, 2.4 GHz receivers, and Bluetooth (`bus=0005`), sorting deterministically so identical devices preserve stable IDs. Computes `AccessState` via `access(path, R_OK)` metadata without opening descriptors. Filters out `xkeys virtual keyboard`, `input-remapper*`, `Power Button`, `Video Bus`, `PC Speaker`, `ALSA` jack nodes, cameras, capability-less nodes, and security tokens (YubiKey). Exposes read-only `Devices` list over IPC to the editor (and updates on udev topology events).

**Test seam:** Pure grouping/classification/filtering functions + `FakeDeviceDiscovery` injected into `LiveSession` / `DemoSession`. Must test USB multi-interface grouping (Tartarus + Basilisk + Keychron), Bluetooth (`bus=0005`), identical duplicate disambiguation, `Ready`/`NoAccess`/`PartialAccess`, and noise/YubiKey/virtual-device exclusion.

**Don't touch:** `ProfileStore` schema, `TartarusDevicePort` grab logic, or QML views.

**Blocks:**
- [x] **V2.1.1.1** — Write failing contract tests (`tests/integration/device_discovery_test.cpp`, label `discovery`) covering grouping, Bluetooth, duplicates, access badges, and noise filtering (Red).
- [x] **V2.1.1.2** — Implement `UdevDeviceDiscovery` and wire read-only `Devices` listing through `Session` / IPC (Green).
- [x] **V2.1.1.3** — Verify: `ctest --test-dir build/dev -L discovery --output-on-failure --no-tests=error` and read-only host smoke check confirming Tartarus, Basilisk, Keychron, Blue Mic, BlackShark, and Bose appear cleanly.

---

### Task V2.1.2: Entry UI Shell — Title Screen, `Devices | Profiles` Navigation & Device-Filtered Profiles

**Files:** `src/ui/controller.{h,cpp}`, `qml/Main.qml`, `qml/TitleScreen.qml`, `qml/DevicesView.qml`, `qml/DeviceProfilesView.qml`, `qml/ProfilesView.qml`, `tests/ui/navigation_test.cpp`, `CMakeLists.txt`

**Skeleton:**
```cpp
// Controller additions (Q_PROPERTY / Q_INVOKABLE):
QVariantList discoveredDevices() const;
QString currentView() const;            // "title" | "devices" | "deviceProfiles" | "profiles" | "workspace"
QString inspectedDeviceId() const;
Q_INVOKABLE void dismissTitle();
Q_INVOKABLE void showDevices();
Q_INVOKABLE void showProfiles();
Q_INVOKABLE void openDevice(const QString &deviceId);
Q_INVOKABLE void openProfile(const QString &profileId);
```

**Contract:** Cold launch displays `TitleScreen.qml` (Omarchy-themed placeholder, auto-transitions to `DevicesView` after 750 ms; any mouse click or keypress skips immediately). Focusing an already-running window never replays `TitleScreen`. Top-left navigation exposes **`Devices`** and **`Profiles`** only (no `Editor` jump-back button). `DevicesView` lists all discovered devices with class/transport icons and `Ready` / `No access` badges; selecting a device navigates to `DeviceProfilesView` showing profiles that include that device. `ProfilesView` lists all saved profiles with device badges and active status. Opening a profile enters the existing Profile Workspace cleanly without activating it or changing live service mode; an active profile banner remains visible across every view.

**Test seam:** Offscreen Qt Quick `navigation_test.cpp` (`-L navigation`) verifying title timeout + click/key skip, top-left `Devices` ↔ `Profiles` switching, device drill-down filtering, zero unintended activation during navigation, Omarchy theme reactivity, and existing `layout`/`profiles`/`binding_editor` suites staying green.

**Don't touch:** `ProfileStore` schema (still v2 single-device here), `LiveSession` activation semantics, or `src/linux/*`.

**Blocks:**
- [x] **V2.1.2.1** — Write failing UI navigation contract tests (`tests/ui/navigation_test.cpp`, label `navigation`) covering title auto-skip/key-skip, `Devices | Profiles` nav, device filtering, and active-banner persistence (Red).
- [x] **V2.1.2.2** — Implement `TitleScreen.qml`, `DevicesView.qml`, `DeviceProfilesView.qml`, `ProfilesView.qml`, and `Main.qml` navigation + `Controller` wiring (Green).
- [x] **V2.1.2.3** — Verify full quality contract + `ctest --test-dir build/dev -L navigation --output-on-failure --no-tests=error` and capture contrasting dark/light screenshots under `build/review/`.

---

### Phase V2.1 Checkpoint

- [x] **Engineering gate:** Full Build-Wide Quality Contract green (`dev`, `asan`, `clang-tidy`, `format-check`, `qml-check`, `-L discovery`, `-L navigation`).
- [x] **Independent audit (`code-auditor`):** Mode A Dual-Axis audit passes on both Spec & Principles and Architecture & Security.
- [x] **Matt gate (Venustas & acceptance):** Launch `xkeys` on your desk, judge the 600–900 ms title screen pacing & click/key skip, inspect all six of your real devices on the `Devices` view (including badges), drill into Tartarus → open an existing profile, switch to `Profiles`, and verify `omarchy-launch-or-focus` refocuses without replaying the title screen.

---

## Phase V2.2: Schema v3 Multi-Device Profiles & Adaptive Workspace UI

**Phase goal:** Evolve profiles from single-device to `1..N` devices with clean v2 compatibility, multi-select device creation, expandable device membership in Edit mode, adaptive 1-device vs tabbed multi-device workspace, and a generic bind-by-feel control list for non-mapped/modular hardware.
**User-visible result:** Create a `Warcraft` profile with **Tartarus V2 + Basilisk V2** checked; switch tabs between the Tartarus visual map and Basilisk bind-by-feel list inside one profile; expand an existing 1-device profile in Edit mode with a second device; open a 1-device profile (`TopstepX`) and see zero device tabs cluttering the screen.
**Architectural lens:** *Data-driven schema evolution & adaptive view polymorphism* — lifting `Profile` from one `device` field to `QList<DeviceEntry>` behind `ProfileStore` (ADR 0010) keeps single-device and multi-device profiles unified in one deep model instead of branching storage or editor state machines.
**Files created / modified:** `docs/decisions/0010-multi-device-profiles.md`, `src/core/{types.h,device_spec.*,profile_store.*}`, `src/ipc/protocol.{h,cpp}`, `src/service/session.{h,cpp}`, `src/ui/controller.{h,cpp}`, `qml/{Main,NewProfileDialog,GenericControlList,BindingEditor}.qml`, `tests/core/profile_test.cpp`, `tests/ui/multi_device_ui_test.cpp`, `CMakeLists.txt`.
**Phase constraint:** Do not change live hardware grabbing yet (live multi-device execution lands in V2.3, Basilisk hardware capture in V2.4).

---

### Task V2.2.1: ADR 0010, Schema v3 Multi-Device `ProfileStore` & Generic Control Support

**Files:** `docs/decisions/0010-multi-device-profiles.md`, `src/core/{types.h,device_spec.*,profile_store.*}`, `src/ipc/protocol.{h,cpp}`, `src/service/session.{h,cpp}`, `tests/core/profile_test.cpp`

**Skeleton:**
```cpp
namespace xkeys {

struct DeviceEntry {
    QString deviceId;          // Stable DiscoveredDevice::id or registered spec ID (e.g. "razer-tartarus-v2")
    QString specId;            // Registered DeviceSpec::id if modelled, else "generic"
    QString displayName;       // Saved friendly name (shown even when device is unplugged)
    bool thumbLayer = false;   // Per-device layer control toggle (only valid if spec has layerControl)
    std::array<LayerBindings, 2> layers;
};

struct Profile {
    ProfileId id;
    QString name;
    Revision revision = 0;
    QList<DeviceEntry> devices; // 1..8 unique deviceIds per profile
};

} // namespace xkeys
```

**Contract:** Record ADR 0010 settling Schema v3 JSON and IPC v4. `ProfileStore` reads existing Schema v2 files losslessly as 1-entry `Profile`s (never silently rewriting on read) and saves atomic Schema v3 files on explicit `save()`. Rejects empty device lists, duplicate `deviceId`s within one profile, invalid control IDs/chords, or unknown schema versions fail-closed. Supports both fixed-control `DeviceSpec`s (Tartarus V2) and dynamic/generic control maps (`specId == "generic"`, where control IDs are stable `(interfaceRole, evType, evCode)` tokens added via bind-by-feel). Supports adding/removing a `DeviceEntry` during `Edit` + `Save` (rejecting removal of the last remaining device).

**Test seam:** `tests/core/profile_test.cpp` (`-L profiles`) verifying v2 lossless read + v3 round-trip save, multi-device validation, duplicate-device rejection, adding/removing a device entry, generic dynamic control bindings, and IPC v4 serialization/rejection.

**Don't touch:** `src/linux/*` hardware drivers or QML layout styling.

**Blocks:**
- [x] **V2.2.1.1** — Draft and record `docs/decisions/0010-multi-device-profiles.md` and write failing Schema v3 / v2-compat / IPC v4 tests (Red).
- [x] **V2.2.1.2** — Implement `DeviceEntry`, Schema v3 `ProfileStore`, generic control validation, and IPC v4 framing (Green).
- [x] **V2.2.1.3** — Verify `ctest --test-dir build/dev -L profiles --output-on-failure --no-tests=error` and full `dev` + `asan` suite.

---

### Task V2.2.2: Multi-Device Picker, Expandable Profiles & Adaptive Tabbed / Generic Workspace UI

**Files:** `src/ui/controller.{h,cpp}`, `qml/NewProfileDialog.qml`, `qml/GenericControlList.qml`, `qml/Main.qml`, `qml/BindingEditor.qml`, `tests/ui/multi_device_ui_test.cpp`, `CMakeLists.txt`

**Skeleton:**
```cpp
// Controller additions:
QString activeDeviceTabId() const;
Q_INVOKABLE void createProfileForDevices(const QString &name, const QStringList &deviceIds);
Q_INVOKABLE void setActiveDeviceTab(const QString &deviceId);
Q_INVOKABLE void addDeviceToEditDraft(const QString &deviceId);
Q_INVOKABLE void removeDeviceFromEditDraft(const QString &deviceId);
```

**Contract:** `NewProfileDialog` lets Matt name a profile and check `1..N` discovered devices (pre-checking the selected device when opened from `DeviceProfilesView`) before clicking **Create Profile**. Inside `Profile Workspace`: when `profile.devices.size() == 1`, no device tab bar is rendered; when `>= 2`, a clean Omarchy-themed device tab strip switches between devices (showing unplugged/offline badges if a device isn't currently connected). In **Edit** mode, a **Manage Devices** action allows adding another discovered device or removing an extra device (keeping at least 1) as part of the draft saved with **Save**. Devices with a modelled layout render their visual map (`Keypad.qml`); generic/modular devices render `GenericControlList.qml` (bound controls list + press/add control target feeding the shared `BindingEditor`).

**Test seam:** Offscreen `multi_device_ui_test.cpp` (`-L multi-device`) verifying 1-device (tab bar hidden), 2-device (tab bar visible, tab switching updates editor & layer independently), adding/removing a device in Edit mode, and `GenericControlList` editing/saving with zero QML warnings.

**Don't touch:** `src/linux/*` hardware capture or `SleepMonitor`.

**Blocks:**
- [x] **V2.2.2.1** — Write failing UI tests (`tests/ui/multi_device_ui_test.cpp`, label `multi-device`) covering multi-select creation, tabless 1-device vs tabbed 2-device workspace, device expansion, and `GenericControlList` (Red).
- [x] **V2.2.2.2** — Implement `NewProfileDialog.qml`, `GenericControlList.qml`, adaptive workspace tabs, and `Controller` multi-device draft management (Green).
- [x] **V2.2.2.3** — Verify full quality contract + `-L multi-device` and capture dark/light screenshots of 1-device, 2-device tabbed, and generic-list views.

---

### Phase V2.2 Checkpoint

- [x] **Engineering gate:** Full Build-Wide Quality Contract green (`dev`, `asan`, `clang-tidy`, `format-check`, `qml-check`, `-L profiles`, `-L multi-device`).
- [x] **Independent audit (`code-auditor`):** Mode A Dual-Axis audit passes on both axes.
- [x] **Matt gate (Venustas & acceptance):** Create a 1-device profile (confirm zero tabs), create a 2-device `Warcraft` profile (Tartarus + Basilisk, confirm clean tab switching and generic control list), and expand the 1-device profile in Edit mode with a second device.

---

## Phase V2.3: Multi-Device Runtime Session, Partial Activation & Omarchy Notifications

**Phase goal:** Upgrade `LiveSession` to run `1..N` independent `DeviceSlot`s under one active profile with partial-hardware activation, hot-attach on neutral reconnect, per-device layers, and native Omarchy desktop notifications alongside in-app banners.
**User-visible result:** Activate a 2-device profile while one device is missing → connected device activates immediately while both an in-app banner and an Omarchy desktop notification name the missing device; disconnect an active device mid-session (even with the editor closed) → its virtual keys release cleanly and an Omarchy toast pops up; reconnect neutral → device attaches automatically and the toast updates/clears.
**Architectural lens:** *Per-slot isolation & native OS notification seam* — isolating each device inside a `DeviceSlot` (its own `DevicePort` + `Remapper` + `SlotState`) prevents a single unplugged peripheral from collapsing sibling devices, while `Notifier` keeps `org.freedesktop.Notifications` cleanly behind an injectable D-Bus seam (ADR 0011).
**Files created / modified:** `docs/decisions/0011-omarchy-notifications.md`, `src/linux/notifier.{h,cpp}`, `src/service/{session.*,main.cpp}`, `src/ipc/protocol.{h,cpp}`, `src/ui/controller.{h,cpp}`, `qml/Main.qml`, `tests/integration/multi_device_session_test.cpp`, `CMakeLists.txt`.
**Phase constraint:** No Basilisk mouse pointer pass-through hardware driver yet (proven across fake multi-device ports here; real Basilisk hardware driver lands in V2.4).

---

### Task V2.3.1: ADR 0011 & Native Omarchy Notifications Seam (`Notifier`)

**Files:** `docs/decisions/0011-omarchy-notifications.md`, `src/linux/notifier.{h,cpp}`, `tests/integration/multi_device_session_test.cpp`, `CMakeLists.txt`

**Skeleton:**
```cpp
namespace xkeys::pad {

enum class NotificationUrgency { Low, Normal, Critical };

struct Notification {
    QString key;                // Logical slot/event key mapped to replaces_id for in-place updates
    QString summary;
    QString body;
    NotificationUrgency urgency = NotificationUrgency::Normal;
    bool transient = true;
};

class Notifier : public QObject {
    Q_OBJECT
  public:
    explicit Notifier(QObject *parent = nullptr) : QObject(parent) {}
    virtual void notify(const Notification &notification) = 0;
    virtual void clear(const QString &key) = 0;
};

std::unique_ptr<Notifier> createOmarchyDbusNotifier(QObject *parent = nullptr);

} // namespace xkeys::pad
```

**Contract:** Record ADR 0011. `DbusNotifier` calls `org.freedesktop.Notifications.Notify` and `CloseNotification` directly over `QDBusConnection::sessionBus()` (zero shell spawning, non-blocking async calls with bounded timeout, graceful no-op when session bus is absent). Tracks `key -> uint32 replaces_id` so repeated updates for the same device replace in place rather than spamming, and `clear(key)` closes/updates cleanly on reconnect or `Deactivate`. Sets `app_name = "xkeys"`, `urgency`, and `transient` hints compatible with Omarchy's notification daemon.

**Test seam:** `FakeNotifier` + missing-session-bus graceful-degradation test on `createOmarchyDbusNotifier()`.

**Don't touch:** `ProfileStore`, QML files, or `SleepMonitor`.

**Blocks:**
- [ ] **V2.3.1.1** — Draft `docs/decisions/0011-omarchy-notifications.md` and write failing `Notifier` contract tests (Red).
- [ ] **V2.3.1.2** — Implement `DbusNotifier` using `Qt6::DBus` (already linked `PRIVATE` in `xkeys_pad_capture`) (Green).
- [ ] **V2.3.1.3** — Verify `dev` and `asan` suites with zero host D-Bus side effects.

---

### Task V2.3.2: Multi-Device `LiveSession` (`DeviceSlot`s), Partial Activation & In-App Banners

**Files:** `src/service/{session.*,main.cpp}`, `src/ipc/protocol.{h,cpp}`, `src/ui/controller.{h,cpp}`, `qml/Main.qml`, `tests/integration/multi_device_session_test.cpp`

**Skeleton:**
```cpp
// Per-device runtime state inside IPC Snapshot (v4):
struct DeviceSlotSnapshot {
    QString deviceId;
    QString displayName;
    Mode status = Mode::Inactive; // Active | Test | Edit | Waiting | Fault | Suppressed
    int activeLayer = 1;          // Strictly per-device
    QStringList heldControls;
    QString reason;
};
```

**Contract:** Strictly one active profile globally. On `Activate` for a `1..N`-device profile: acquire every connected device that passes identity & neutrality checks; if at least 1 device succeeds and 1+ devices are absent/disconnected, enter `Active` with missing slots in `Waiting`, surface an in-app banner listing the missing device(s), emit a `Notifier` toast, and auto-attach missing slots once plugged in and neutral (clearing/updating the toast). If *zero* devices in the profile can be acquired, fail closed and stay `Inactive`. Each `DeviceSlot` owns its own `Remapper` (layers never cross between devices); mid-session loss of one slot releases only that slot's owned virtual keys (never stuck keys, never disturbing healthy sibling slots), enters `Fault` for that slot, and fires a desktop notification. `Deactivate` and suspend/resume cleanly tear down and recover all slots together.

**Test seam:** `tests/integration/multi_device_session_test.cpp` (`-L multi-session`) with fake multi-slot ports, fake output, `FakeSleepMonitor`, and `FakeNotifier` covering: 2-device full activation, 2-device partial activation + hot-attach + toast clear, all-missing fail-closed, mid-session 1-device unplug leaving sibling active + key release + toast, independent per-device Layer 2 isolation, suspend/resume across 2 slots, and `Deactivate` releasing all slots.

**Don't touch:** Mouse hardware capture (`src/linux/mouse_port.*` — Phase V2.4).

**Blocks:**
- [ ] **V2.3.2.1** — Write failing multi-slot session & notification contract tests (`-L multi-session`) (Red).
- [ ] **V2.3.2.2** — Refactor `LiveSession` to own `QList<DeviceSlot>` + `DevicePortFactory` seam + `Notifier`, and surface per-slot missing/fault banners in `Controller` / `Main.qml` (Green).
- [ ] **V2.3.2.3** — Verify full quality contract + `ctest --test-dir build/dev -L multi-session --output-on-failure --no-tests=error`.

---

### Phase V2.3 Checkpoint

- [ ] **Engineering gate:** Full Build-Wide Quality Contract green (`-L multi-session`, `-L recovery`, `-L install`, `dev`, `asan`, `clang-tidy`, `format-check`, `qml-check`).
- [ ] **Independent audit (`code-auditor`):** Mode A Dual-Axis audit passes on both axes.
- [ ] **Matt gate (Venustas & acceptance):** Test a 2-device profile (Tartarus + a simulated/disconnected second device) on your desktop: verify Tartarus activates immediately, both the in-app banner and native Omarchy desktop toast report the missing device cleanly, and unplugging Tartarus mid-session triggers a clean Omarchy disconnect toast even with the editor closed.

---

## Phase V2.4: Mouse Capture & Seamless Pointer Pass-Through (Basilisk V2 & Modular Mouse)

**Phase goal:** Add real Linux hardware capture for mice and generic/modular HID devices with smooth cursor and unbound-button pass-through across windows and monitors, proving live multi-device remapping on **Tartarus V2 + Razer Basilisk V2** and Matt's **swappable-side-plate Razer mouse**.
**User-visible result:** Activate a single `Warcraft` profile owning both your **Razer Tartarus V2** and **Razer Basilisk V2**; move the mouse smoothly across games, windows, and monitors, left/right/middle-click and scroll normally, press bound side buttons to fire keyboard shortcuts, and swap side plates on your modular Razer mouse using bind-by-feel with zero broken mappings.
**Architectural lens:** *Selective interception with virtual pass-through seam* — isolating pointer forwarding (`UinputPointerDevice`) behind a dedicated adapter lets `MouseDevicePort` preserve native desktop cursor fidelity for unbound inputs while cleanly intercepting bound controls into the existing keyboard `Remapper`.
**Files created / modified:** `docs/decisions/0009-mouse-passthrough.md`, `src/linux/{uinput_pointer.*,mouse_port.*,device_port_factory.*}`, `src/service/main.cpp`, `tests/integration/mouse_passthrough_test.cpp`, `docs/testing.md`, `CMakeLists.txt`.
**Phase constraint:** Outputs remain keyboard shortcuts only (no mouse-button output remapping yet); privilege/password model remains unchanged (unprivileged `uaccess` devices only).

---

### Task V2.4.1: Supervised Basilisk V2 Capture Evidence & ADR 0009 (Pointer Pass-Through)

**Files:** `docs/decisions/0009-mouse-passthrough.md`, `docs/testing.md`

**Skeleton:**
```cpp
namespace xkeys::pad {

// Injectable virtual pointer pass-through seam for mouse/composite devices.
class PointerPassThrough : public QObject {
    Q_OBJECT
  public:
    explicit PointerPassThrough(QObject *parent = nullptr) : QObject(parent) {}
    virtual Result<void> open(const PointerCapabilities &caps) = 0;
    virtual Result<void> forward(const InputEvent &event) = 0;
    virtual Result<void> sync() = 0;
    virtual void releaseHeldButtons() = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
};

} // namespace xkeys::pad
```

**Contract:** Inspect Matt's Razer Basilisk V2 (`1532:0085`, 3 interfaces `event13/15/260`) via a bounded supervised capture check (identical discipline to Phase 3's Tartarus trial) to verify which interface carries pointer motion (`REL_X`/`REL_Y`), wheel, standard clicks, and side/clutch buttons. Record **ADR 0009** settling:
- Pointer motion (`REL_X`/`REL_Y`/`REL_WHEEL`/`REL_WHEEL_HI_RES`/`REL_HWHEEL`) and **unbound** mouse buttons pass through untouched via `"xkeys virtual pointer"` (`/dev/uinput`) with balanced button-release tracking on loss/deactivate.
- **Bound** mouse/side controls are intercepted (never forwarded as raw mouse buttons) and routed to `Remapper` → `"xkeys virtual keyboard"`.
- Contrast explicitly with keypad semantics (`Keypad Blank = suppress factory input` vs `Mouse Unbound = pass through`).

**Test seam:** ADR review & Matt sign-off before implementing `MouseDevicePort`.

**Don't touch:** Any production runtime code until ADR 0009 is accepted by Matt.

**Blocks:**
- [ ] **V2.4.1.1** — Run bounded read-only + supervised Basilisk V2 interface/button inspection with Matt and record exact capabilities.
- [ ] **V2.4.1.2** — Write `docs/decisions/0009-mouse-passthrough.md` and get Matt's explicit sign-off on pointer pass-through and unbound-button semantics.

---

### Task V2.4.2: Implement `UinputPointerDevice`, `MouseDevicePort` / `GenericDevicePort` & Wire Multi-Device Factory

**Files:** `src/linux/{uinput_pointer.*,mouse_port.*,device_port_factory.*}`, `src/service/main.cpp`, `tests/integration/mouse_passthrough_test.cpp`, `docs/testing.md`, `CMakeLists.txt`

**Skeleton:**
```cpp
namespace xkeys::pad {

std::unique_ptr<PointerPassThrough> createLinuxPointerPassThrough(QObject *parent = nullptr);
std::unique_ptr<DevicePort> createDevicePortFor(const DiscoveredDevice &device,
                                                QObject *parent = nullptr);

} // namespace xkeys::pad
```

**Contract:** `MouseDevicePort` acquires all verified interfaces of a mouse/composite USB device atomically, opens `UinputPointerDevice` mirroring the device's relative/button capabilities (excluding `xkeys virtual pointer` from future `DeviceDiscovery`), forwards `EV_REL` motion and any unbound button/wheel event with zero perceptible lag and balanced held-button cleanup on unplug/suspend/`SYN_DROPPED`/`Deactivate`, and intercepts bound controls into `controlEvent` (and `EditSelect` for bind-by-feel without blocking pointer clicks used to interact with the editor!). Fails closed if any interface is busy (`input-remapper`) or lacks access (`NoAccess`).

**Test seam:** `tests/integration/mouse_passthrough_test.cpp` (`-L mouse`) using fake backend + `FakePointerPassThrough` verifying: `REL_X`/`REL_Y` pass-through, unbound `BTN_LEFT`/`BTN_RIGHT` pass-through, bound `BTN_SIDE`/`BTN_EXTRA` interception without raw leak, balanced pointer-button release on unplug/`SYN_DROPPED`/suspend/`Deactivate`, and bind-by-feel in `Edit` mode without locking Matt out of clicking the UI!

**Don't touch:** `TartarusDevicePort` v1 mapping table or `ProfileStore` schema.

**Blocks:**
- [ ] **V2.4.2.1** — Write failing contract tests (`tests/integration/mouse_passthrough_test.cpp`, label `mouse`) covering pass-through, interception, Edit-mode click safety, and recovery button release (Red).
- [ ] **V2.4.2.2** — Implement `UinputPointerDevice`, `MouseDevicePort` / `GenericDevicePort`, and `DevicePortFactory`, wiring into `xkeysd --live` (Green).
- [ ] **V2.4.2.3** — Verify full quality contract + `ctest --test-dir build/dev -L mouse --output-on-failure --no-tests=error`.

---

### Phase V2.4 Checkpoint

- [ ] **Engineering gate:** Full Build-Wide Quality Contract green (`-L mouse`, `-L multi-session`, `-L recovery`, `dev`, `asan`, `clang-tidy`, `format-check`, `qml-check`).
- [ ] **Independent audit (`code-auditor`):** Mode A Dual-Axis audit passes on both axes (paying special attention to Edit-mode pointer click lockout prevention and balanced pointer-button release on loss).
- [ ] **Matt gate (Venustas & acceptance):** Live multi-device trial with **Razer Tartarus V2 + Razer Basilisk V2** under one `Warcraft` profile (cursor movement across windows/monitors, normal left/right click & scroll, bound mouse side buttons + Tartarus keys emitting shortcuts, per-device layers independent, unplug/replug & disconnect toast), PLUS live bind-by-feel test with your **swappable-side-plate Razer mouse** across at least two side plates!

---

## Phase V2.5: Title Screen Polish, Privilege Checkpoint & v2 Acceptance

**Phase goal:** Upgrade the placeholder title screen to a polished Omarchy intro, sync documentation/glossary, run a periodic `code-auditor` Mode B Repo Entropy check, and formally decide whether non-`uaccess` devices require a privilege ADR or stay out of v2.
**User-visible result:** Polished end-to-end multi-device `xkeys` v2 ready for daily use across your Tartarus V2 and mice, with clean docs and zero structural cruft.
**Architectural lens:** *Entropy check & boundary discipline* — running a Mode B repo-entropy audit before closing v2 ensures multi-device growth didn't leave shallow adapters or scattered state behind.
**Files created / modified:** `qml/TitleScreen.qml`, `GLOSSARY.md`, `README.md`, `docs/testing.md`, `docs/development-baseline.md`.
**Phase constraint:** No speculative new features (mouse-button outputs and root/polkit daemons stay outside v2 unless explicitly promoted via a new ADR).

---

### Task V2.5.1: Title Screen Polish, Docs/Glossary Sync & Privilege Re-Evaluation

**Files:** `qml/TitleScreen.qml`, `GLOSSARY.md`, `README.md`, `docs/testing.md`, `docs/development-baseline.md`

**Contract:** Refine `TitleScreen.qml` (still 600–900 ms skippable on click/key, never replayed on refocus, honoring live Omarchy theme & typography). Sync `GLOSSARY.md`, `README.md`, and `docs/testing.md` to match actual accepted v2 behaviour. Document the explicit privilege boundary (unprivileged `uaccess` devices ready out of the box; `No access` devices clearly badged) and record Matt's decision on whether non-`uaccess` privilege escalation belongs in v2.1 / v3. Run `code-auditor` Mode B Repo Entropy Audit and resolve any approved deepening items.

**Test seam:** Full Build-Wide Quality Contract + staged install/uninstall check + dark/light screenshot verification of polished `TitleScreen.qml`.

**Don't touch:** Core remapping or hardware acquisition unless an approved Mode B deepening refactor is scheduled.

**Blocks:**
- [ ] **V2.5.1.1** — Polish `TitleScreen.qml` with Matt's visual direction and sync `GLOSSARY.md` + docs.
- [ ] **V2.5.1.2** — Run `code-auditor` Mode B Repo Entropy Audit and full Build-Wide Quality Contract.

---

### Phase V2.5 Checkpoint

- [ ] **Engineering gate:** Full Build-Wide Quality Contract green on clean build (`dev`, `asan`, `clang-tidy`, `format-check`, `qml-check`, `-L install`).
- [ ] **Independent audit (`code-auditor`):** Mode A Gate Audit (Pass/Pass) + Mode B Repo Entropy summary delivered.
- [ ] **Matt gate (Venustas & acceptance):** Full end-to-end daily-driver walkthrough on Omarchy across single-device (`TopstepX`) and multi-device (`Warcraft`) profiles, confirming v2 acceptance before merging to `master`.

---

## Quick Reference: Don't Touch List

| Phase | Explicitly Off-Limits |
| :--- | :--- |
| V2.1 | Schema v3, Basilisk grabbing, desktop notifications, privilege changes |
| V2.2 | Live hardware acquisition changes, pointer pass-through, desktop notifications |
| V2.3 | Real mouse hardware capture / `UinputPointerDevice`, privilege changes |
| V2.4 | Mouse-button outputs (keyboard outputs only), root/polkit daemons |
| V2.5 | Unapproved new features or silent privilege escalation |

---

## Change Log

| Date | Change | Why |
| :--- | :--- | :--- |
| 2026-12-30 | Initial v2 orchestrated build plan drafted (`docs/v2-plan.md`) | Built against settled `docs/v2-design-outline.md` on `design/v2-multi-device-and-entry` |
| 2026-12-30 | Clarify Pass accepted by Matt | Confirmed lossless v2 profile read with v3 write only on explicit Save (no silent rewrites), and explicit `Keypad Blank = suppress` vs `Mouse Unbound = pass-through` split |
| 2027-01-01 | Phase V2.2 accepted with performance & de-verbosity pass | Matt decided `NewProfileDialog` starts at `0 / 8` selected from Profiles/Workspace (no implicit Tartarus auto-select); direct sysfs discovery + netlink cache cut cold daemon connect/scan from ~436 ms to ~38.6 ms; extracted `ThemedButton`, `ThemedDialog`, `StatusBadge` primitives and unified `sameProfileDevice` across Core/IPC/UI |
