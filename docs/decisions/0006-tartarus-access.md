# ADR 0006 — Session-user Tartarus access for physical Test mode

- **Status:** Accepted (physical Tartarus Test matrix accepted 2026-12-12; standalone `--hardware-test` CLI flag subsequently retired in favour of `Test` mode inside `--live`)
- **Date:** 2026-11-15
- **Extends:** [ADR 0004](0004-device-access.md), the accepted keyboard-recording policy

## Context

The Tartarus V2 exposes three input interfaces under one physical USB parent.
Metadata-only inspection found VID/PID `1532:022b`, HID interface numbers 00, 01
and 02, with keyboard, extended keyboard and pointer/wheel capabilities. These
roles do not establish which physical button reports on which interface; that
requires supervised capture.

Host inspection found all three character devices owned by root and group
openrazer, with an existing read/write ACL for the desktop user and the uaccess
tag. OpenRazer is running. This evidence applies to the current machine; access
must be rechecked after reconnect and on other installations.

## Decision

The maintainer approved this access model on 2026-11-15 and requested capture
implementation and preparation of the button-by-button trial.

Run the physical Test service as the logged-in desktop user, using existing access
only. Keep the GUI unprivileged. Open verified event devices read-only and
nonblocking, then acquire all three with EVIOCGRAB as one transaction. A failure
closes every acquired descriptor and reports the reason. No root fallback, ACL
changes, group membership changes or new udev rules.

The development artifacts are `build/dev/bin/xkeysd` and `build/dev/bin/xkeys`,
owned/run by the desktop user. A separately requested hardware mode must be
distinct from `--demo`, which retains its existing optional keyboard-recording
helper. No automatic startup or installed service is part of this phase. Event
files retain their root ownership, existing group and ACLs. No files under `/etc`,
`/usr` or the user's desktop configuration are created or changed.

Use a separate physical-service socket at `$XDG_RUNTIME_DIR/xkeys/service.sock`.
Require a service-user-owned directory with mode 0700 and an owner-only socket
(0600); reject unsafe paths. Check SO_PEERCRED before accepting any command and
require the service's effective UID. Same-user processes are inside this trust
boundary. Retain bounded, versioned messages, exclusive Test ownership and
connection limits. The demo socket cannot issue hardware commands.

Before integrating graphical Test mode, `xkeysd --capture-pad --label LABEL`
provides the bounded foreground observation needed to establish physical mappings.
It has no socket or remote commands: it emits raw JSON events to its invoking
user's standard output and exits after one sample. It uses the same device policy,
retains grabs briefly to drain held controls at exit, and has an independent
process watchdog. This diagnostic is not the persistent Test service; it does not
claim the Test-client-disconnect or reconnect behaviour described below.

Before acquiring input, rediscover the entire USB group and verify each opened
descriptor against fresh node identity, USB-interface role and kernel capabilities.
Event numbers are temporary addresses, never persisted identities. Reject missing,
extra or ambiguous interfaces and multiple identical pads. Wait for neutral controls
before Ready. Reconnect repeats identity and permission checks.

Stop input-remapper for this pad only through its supported control interface,
during the agreed supervised session. Record the exact prior-preset restoration
command first. xkeys never stops it automatically. Existing competing grabs are
errors. Keep OpenRazer running during compatibility trials. Input-remapper autoload
may reacquire a reconnected pad; report the conflict rather than override it or
alter its configuration.

Use the common resolver with a non-injecting sink. This phase never opens
`/dev/uinput` or emits virtual keyboard events. A Test-client disconnect leaves
the service Suppressed with valid grabs retained; resume is explicit. Deactivate
closes pad descriptors and restores factory behaviour. Service death also releases
OS grabs and may expose factory events; suppression after process death cannot be
promised. Exercise that boundary in the hardware checkpoint.

Temporary recording-keyboard access remains governed by ADR 0004: explicit source
selection, existing permissions, grouped acquisition, bounded one-shot helper and
independent cancellation/watchdog. Physical Test must not expand keyboard access.

## Alternatives considered

- **Restricted privileged broker/service:** could own descriptors and pass only
  allowlisted devices to a worker, but adds privileged IPC and installation policy.
  Current ACLs make it unnecessary for this development trial.
- **Session-manager descriptor broker:** adds a dependency on compositor or
  session-controller ownership of descriptors. No such integration is established
  here; the existing session ACLs provide the narrower implementation change.
- **Input-group membership or broad permission rules:** expands access beyond the
  chosen device and is outside the agreed scope.

## Acceptance and limitations

Metadata reporting and synthetic identity tests can run before approval. They do
not prove exclusive capture, physical control sources, wheel detents, diagonals,
reconnect recovery or compositor suppression. Those remain supervised Phase 3
checks. The report explicitly says `captureReady: false`.

Current access does not settle packaged runtime, lock/suspend behaviour or output
permissions; those require their later phase checks. No persistent installation
is authorized by this ADR. Keep host paths and captures in ignored local evidence;
publish only synthetic fixtures.
