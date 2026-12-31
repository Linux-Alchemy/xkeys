# ADR 0010 — Schema v3 multi-device profiles and IPC v4

- **Status:** Accepted
- **Date:** 2026-12-31
- **Extends:** [ADR 0002](0002-profiles.md) (profile schema), [ADR 0003](0003-input-semantics.md) (remapper semantics), and [ADR 0007](0007-device-modules.md) (`DeviceSpec` and schema v2)

## Context

`xkeys` v1 stored one top-level `"device"` string, one `"thumbLayer"` boolean, and one
two-layer binding map per profile (Schema v2), and shipped IPC wire version 3 with a
64 KiB frame cap and single-device profile metadata. Phase V2.1 added unprivileged
multi-transport device discovery (`DiscoveredDevice` IDs formatted as
`dev:<bus4>:<vid4>:<pid4>:<hash12>`), revealing real multi-peripheral setups such as a
Razer Tartarus V2 keypad paired with a Razer Basilisk V2 or modular-side-plate mouse
under a single workflow profile (for example, `Warcraft`).

Lifting profiles from one device to `1..8` devices requires:
1. A unified persistent schema covering both modelled fixed-control devices (`DeviceSpec`)
   and generic/modular bind-by-feel peripherals without branching storage or editor models.
2. Zero silent mutation of existing v1/v2 Tartarus profiles on disk when upgrading.
3. Strict fail-closed validation of device identities, generic control tokens, and
   multi-device IPC metadata and creation requests, plus an IPC frame ceiling that fits
   full 8-device profiles cleanly.

## Decision

### 1. Profile Schema v3 (`"version": 3`)

Store one JSON object per profile under the private profile directory (`0700` dir, `0600`
file, canonical lowercase UUID filename). Schema v3 requires exactly these five top-level
fields:

| Field | Value |
| --- | --- |
| `version` | Integer `3` |
| `id` | Lowercase UUID without braces |
| `name` | Valid display name (trimmed, 1–80 Unicode codepoints, no `/`, `\`, `.`, `..`, or `Other_Control`) |
| `revision` | Integer `0..9007199254740991` (`0` denotes an unsaved profile) |
| `devices` | Non-empty array of `1..8` `DeviceEntry` objects with unique `deviceId` values |

Each `DeviceEntry` object requires exactly these five fields:

| Field | Value |
| --- | --- |
| `deviceId` | Either a registered `DeviceSpec::id` (e.g. `"razer-tartarus-v2"`) or a canonical discovered device ID `dev:<bus4>:<vid4>:<pid4>:<hash12>` (with optional hash-collision disambiguator `:<n>` where `n` is a canonical unsigned decimal `2..64`, matching `DeviceDiscovery`) |
| `specId` | Either a registered `DeviceSpec::id` or `"generic"` |
| `displayName` | Trimmed string of 1–128 Unicode codepoints (`maxDeviceNameLength`), valid UTF-16, free of `QChar::Other_Control` |
| `thumbLayer` | Boolean; may be `true` only when `specId` resolves to a registered `DeviceSpec` with non-empty `layerControl` |
| `layers` | Array of exactly two layer objects mapping `ControlId` strings to `{ "label": string, "keys": [int, ...] }` bindings |

Consistency rules enforced fail-closed across `ProfileStore`, `Remapper`, and IPC:
- If `deviceId` matches a registered `DeviceSpec::id`, `specId` MUST equal `deviceId`.
- If `deviceId` is a canonical `dev:...` discovered ID, `specId` may be `"generic"` or
  any registered `DeviceSpec::id` (for example, a physical Tartarus V2 identified as
  `dev:0003:1532:022b:<hash12>` with `specId: "razer-tartarus-v2"`).
- `displayName` preserves the user-facing hardware name even while the peripheral is
  unplugged.

### 2. Fixed-spec vs. generic (`specId == "generic"`) controls

- **Registered `DeviceSpec` (`findDeviceSpec(specId) != nullptr`):** Every control in
  `spec->controls` must appear exactly once in each of the two layers (preserving ADR 0002
  and ADR 0007's dense-layer invariant). If `spec->layerControl.isEmpty()` and
  `thumbLayer == true`, validation fails closed.
- **Generic (`specId == "generic"`):** `thumbLayer` MUST be `false`. Each layer holds
  `0..64` (`maxGenericControlsPerLayer`) sparse `ControlId` entries matching the strict
  canonical token format:
  - `ev:<role>:<type>:<code>`
  - `<role>` matches `[a-z][a-z0-9_-]{0,15}` (1–16 lowercase ASCII identifier characters)
  - `<type>` is one of `key`, `rel_pos`, or `rel_neg`
  - `<code>` is a canonical unsigned decimal integer `1..65535` with no leading zeros
    (e.g., `ev:mouse:key:275`, `ev:mouse:rel_pos:8`)
  - `rel_pos` and `rel_neg` tokens behave as impulse controls in `Remapper`; `key` tokens
    behave as latched button controls.
  - Malformed or unknown generic control IDs fail closed with `ErrorCode::Invalid`.

### 3. Lossless Schema v2 read, explicit Schema v3 write

- `ProfileStore::load()`, `ProfileStore::list()`, and `profileFromJson()` read existing
  Schema v2 (`"version": 2`) files losslessly as a 1-entry `Profile` whose single
  `DeviceEntry` carries `deviceId = spec->id`, `specId = spec->id`,
  `displayName = spec->name`, `thumbLayer`, and both `layers`.
- Reading a Schema v2 file NEVER modifies or rewrites the file on disk.
- Only an explicit `ProfileStore::save()` writes Schema v3 atomically via same-directory
  temporary file, `0600` permissions, `fsync()`, and `rename()`.
- Legacy Schema v1 (`"version": 1`) and unknown versions (`version != 2 && version != 3`)
  continue to fail closed with `ErrorCode::Invalid`.

### 4. Device membership mutability on explicit Save

Unlike Schema v2 (which forbade changing a saved profile's single `device` field), Schema
v3 allows adding or removing `DeviceEntry` items on explicit `Save` (under the directory
lock and expected-revision concurrency check) so an existing 1-device profile can grow into
a multi-device profile without recreating it. Removing the last remaining device fails
closed with `ErrorCode::Invalid` because every profile must own `1..8` unique valid
devices.

### 5. IPC wire protocol v4 (`version = 4`)

- Advance the IPC wire protocol from version `3` to version `4`; reject any frame whose
  `"version"` is not integer `4` fail-closed.
- Raise `ipc::maxFrameBytes` from `65536` (64 KiB) to `1048576` (1 MiB), and separate
  the per-frame ceiling from the `sendFrame()` write-queue backpressure limit
  (`maxFrameBytes * 4` = 4 MiB). This strictly covers both:
  - A maximum-size `SaveProfile` / `LoadProfile` frame (`maxProfileBytes = 256 KiB` plus
    JSON-RPC envelope < 1 KiB), and
  - A worst-case `Operation::Profiles` reply at the directory cap (`128` profiles × `8`
    devices with 128-codepoint 4-byte UTF-8 `displayName`s and 80-codepoint UTF-8 profile
    names ≈ 693 KiB), leaving > 330 KiB of headroom so startup handshakes cannot lock out.
- Update profile list metadata (`metadataToJson()` / `validMetadata()`) to carry:
  ```json
  {
    "id": "<uuid>",
    "name": "<name>",
    "revision": 1,
    "devices": [
      {
        "deviceId": "razer-tartarus-v2",
        "specId": "razer-tartarus-v2",
        "displayName": "Razer Tartarus V2",
        "thumbLayer": false
      }
    ]
  }
  ```
- Extend `Operation::CreateProfile` (`"create"`) arguments to accept either:
  - `{ "name": string }` — creates a 1-device default Tartarus V2 blank profile, OR
  - `{ "name": string, "devices": [ { "deviceId", "specId", "displayName" }, ... ] }` —
    creates a blank multi-device profile for `1..8` unique valid device descriptors.
  Both request validation (`validArgs()`) and session execution validate descriptors
  strictly through the shared core validator.

## Consequences

### Benefits
- Single-device and multi-device profiles share one cohesive `Profile` model
  (`QList<DeviceEntry>`) with no duplicated legacy fields that could drift out of sync.
- Existing v1/v2 user profiles on disk keep working with zero manual migration and zero
  surprise side-effects on read; upgrading to Schema v3 happens only on an explicit save.
- Fixed-control specs keep dense-layer corruption detection while generic and modular
  hardware (such as swappable-side-plate mice) can store up to 64 validated bind-by-feel
  controls per layer without hardcoding vendor layouts.
- Raising `maxFrameBytes` to 1 MiB leaves > 330 KiB of headroom above both 256 KiB
  `SaveProfile`/`LoadProfile` envelopes and worst-case `128 × 8` `Profiles` list replies,
  while keeping per-frame limits distinct from queued write backpressure.

### Costs and trade-offs
- IPC v3 clients and servers cannot talk to IPC v4 peers; both `xkeys` and `xkeysd` must
  be upgraded together (intentional fail-closed protocol boundary).
- A saved Schema v3 file cannot be read by an older v1 binary; users only cross that
  boundary when they explicitly save a profile in v2.
- Live multi-device hardware acquisition and per-slot runtime snapshots are deferred to
  Phase V2.3; until then, `LiveSession::activate()` and `enterTest()` run the Tartarus V2
  entry when present and fail cleanly with an explicit error on profiles with no Tartarus
  V2 entry.

## Rejected alternatives

- **Silent on-read rewrite of Schema v2 files to v3.** Violates read-only inspection
  semantics (`list()` / `load()` must never mutate user config) and breaks downgrade safety
  before the user saves an edit.
- **Keep redundant top-level `device`/`thumbLayer`/`layers` fields on `Profile` alongside
  `devices`.** Creates a permanent dual-source-of-truth hazard where callers can mutate one
  representation without updating the other.
- **Accept arbitrary free-form strings as generic control IDs.** Weakens fail-closed file
  and IPC validation and invites key/role collisions across multi-interface peripherals.
- **Separate sidecar files per device instead of one multi-device JSON file.** Breaks
  single-file atomic revision checks (POSIX `mkostemp` + `fchmod(0600)` + `fsync()` +
  `rename()`) across devices belonging to the same profile.
