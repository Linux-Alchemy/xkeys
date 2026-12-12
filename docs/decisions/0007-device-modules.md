# ADR 0007 — Device-agnostic core, modular device seam, and profile `device` field

- **Status:** Accepted
- **Date:** 2026-12-07
- **Extends:** [ADR 0002](0002-profiles.md) (profile schema) and [ADR 0003](0003-input-semantics.md) (remapper semantics)

## Context

Earlier phases embedded Razer Tartarus V2 assumptions directly in `src/core/` and `src/ipc/`:
the 28 provisional controls (`demoControls()`), notch-tap names (`wheelUp`/`wheelDown`),
and the layer-switch name (`thumb`) were hardcoded inside `Remapper`, `ProfileStore`, and
the IPC validator, while saved profile JSON carried no device identifier. Meanwhile,
`src/linux/` duplicated `libudev`/`libevdev` acquisition logic across keyboard capture and
Tartarus observation, causing safety fixes (`SYN_DROPPED` sync handling, setuid guards,
node limits) to drift between copies.

V1 remains Tartarus V2-only per `OUTLINE.md`, but the architecture should keep Core,
ProfileStore, Remapper, and Session device-agnostic so future peripherals (e.g., a Razer
Basilisk V2 mouse) plug in as additive device modules rather than requiring a core rewrite.

## Decision

1. **Data-driven `DeviceSpec` in `src/core/device_spec.{h,cpp}`.**
   Define a leaf `DeviceSpec` describing a hardware family's `id`, display `name`,
   ordered controls (`id`, `label`, `kind: Button | Impulse`), and optional `layerControl`.
   `tartarusV2Spec()` (`id: "razer-tartarus-v2"`) is the initial registered spec for v1.
   `Remapper` and `ProfileStore` read control kinds and the layer-switch control from the
   profile's resolved `DeviceSpec` instead of matching hardcoded control names. This also
   removes the `profile_store` ↔ `remapper` circular dependency.

2. **Profile schema version 2 with required `device` field.**
   Advance the profile JSON schema from version 1 to version 2 and require a top-level
   `"device"` string matching a registered `DeviceSpec::id` (for v1: `"razer-tartarus-v2"`).

   | Field | Value |
   | --- | --- |
   | `version` | Integer `2` |
   | `device` | Registered device ID (e.g. `"razer-tartarus-v2"`) |
   | `id` | Lowercase UUID without braces |
   | `name` | Valid display name |
   | `revision` | Integer through `9007199254740991`. Zero denotes an unsaved profile. |
   | `thumbLayer` | Boolean, initially `false` |
   | `layers` | Exactly two objects containing a binding for every control in `device`'s `DeviceSpec` |

   Include `"device"` in IPC profile metadata and advance the IPC wire protocol from
   version 2 to version 3 so frontends can identify a profile's target device without
   loading its full binding map and older/newer peers fail cleanly on handshake. Reject
   missing or unknown `device` IDs and unsupported schema versions (including unmigrated
   version 1 files) with an explicit error, preserving ADR 0002's fail-closed rule.

3. **Shared Linux acquisition mechanism (`src/linux/evdev_group.{h,cpp}`).**
   Unify `udev` enumeration, sysfs capability bitmap decoding, `lstat` node verification,
   `EvdevHandle` RAII (`O_NOFOLLOW`, `fstat`/`EVIOCGID`, `CLOCK_MONOTONIC`, `SYN_DROPPED`
   sync draining, `EVIOCGKEY`/`EVIOCGABS` neutrality), and `EINTR`-safe bounded frame
   writes into one shared mechanism module supporting `N` interfaces. Keep device-specific
   policy (Keychron Q1 Max routes, Tartarus V2 three-interface roles, future peripherals)
   in separate thin device modules above it.

4. **Compile-time device seam, not a runtime plugin loader.**
   Devices remain detached by default and attach only when explicitly requested by a
   profile or trial. Dynamic `.so` loading is deferred until multiple independent device
   families justify runtime discovery.

## Consequences

- `src/core/` no longer mentions Tartarus control names or hardcoded 3-interface counts.
- Existing pre-release version 1 demo profile JSON files in local developer directories
  are rejected as unsupported version 1 and must be recreated or migrated by adding
  `"version": 2` and `"device": "razer-tartarus-v2"`.
- Adding a second device in a post-v1 milestone requires registering a new `DeviceSpec`,
  adding a device adapter on top of `evdev_group`, and providing a UI map view — without
  changing `Remapper`, `ProfileStore`, or `Session` logic.

## Rejected alternatives

- **Runtime dynamic plugin loading (`dlopen`/`.so`).** Adds ABI versioning, discovery
  security surface, and packaging complexity while only one device exists in v1.
- **Keep version 1 schema without `device`.** Defers schema evolution until after real
  profiles accumulate and forces implicit Tartarus assumptions across `ProfileStore`.
- **Silent auto-migration of version 1 files.** Contradicts ADR 0002's explicit-migration
  and fail-closed validation posture; no v1 release exists yet.
