# ADR 0008 — Read-only Omarchy theme, rounding, and text-size integration

- **Status:** Accepted (Phase 6)
- **Date:** 2026-12-27

## Context

`xkeys` is a native C++/Qt Quick desktop app for Omarchy/Hyprland. Hard-coded dark slate
colours diverge from the active Omarchy theme (including light themes such as Catppuccin
Latte), ignore Hyprland's window corner rounding, and ignore Omarchy's desktop text size.
At the same time, theme reloading must never touch Omarchy-owned files, import private
Quickshell modules, execute shell scripts, or interrupt active Tartarus mappings in `xkeysd`.

## Decision

Isolate all desktop presentation integration behind a read-only UI seam in `src/ui/theme.{h,cpp}`
(`ThemeSnapshot`, `ThemeReader`, and the QML-exposed `Theme` `QObject`):

1. **Supported palette source & data-only parsing.** Respect `$XDG_STATE_HOME` (falling back
   to `~/.local/state`) and read `omarchy/current/theme/colors.toml` strictly as bounded UTF-8
   data (64 KiB cap) using a zero-dependency line-by-line key/value parser matching Omarchy's
   own desktop apps:
   - Accepts quoted, bare, or `#`-commented `#rrggbb` hex values plus `mode` / `theme_type`
     (`light` / `dark`), sibling `light.mode`, or background RGB luminance fallback
     (`r + g + b > 382`).
   - Resolves standard Omarchy palette aliases (`bg`/`color0`, `fg`/`color7`, `color1`–`color8`,
     `selection_background`, `lighter_background`, `dark_foreground`, `orange`→`yellow`).
   - Computes WCAG relative-luminance contrast (`accentForeground`: black or white) so
     highlighted Material controls remain readable on every accent colour.
   - Derives clean surface, hover, and border tokens from `background`, `foreground`,
     `lighter_background`, and `selection` so both dark and light themes stay legible.
2. **Typography source.** Respect `$XDG_CONFIG_HOME` (falling back to `~/.config`) and read
   `[font] base-size` (clamped 10–24 px, default 12 px) from `omarchy/shell.toml`, falling back
   to the active theme's `shell.toml` when present.
3. **Corners follow Hyprland rounding without polling.** Query `decoration:rounding` via
   trusted absolute `hyprctl` (shared `resolveTrustedHyprctl()` across `HyprlandContext` and
   `Theme`, bounded 16 KiB stdout, null stdin/stderr, 500 ms timeout) on startup and re-query
   only when Hyprland's `.socket2.sock` (validated private user-owned `XDG_RUNTIME_DIR`,
   strict single-segment `HYPRLAND_INSTANCE_SIGNATURE`, `SO_PEERCRED`-verified same-UID peer,
   and bounded 8 KiB event line framing) emits `configreloaded>>`. Default to `0` (sharp
   Omarchy corners) outside Hyprland.
4. **Live watching & fault preservation.** Watch the nearest existing ancestor (only while
   the theme path is absent), symlinked theme directory, `colors.toml`, and `shell.toml` with
   `QFileSystemWatcher` + 80 ms debounce, re-arming after every change to survive symlink or
   parent-directory swaps during `omarchy-theme-set`.
   - When no Omarchy theme exists yet, supply a legible Matte-Black fallback palette
     (`#0e0e10` background, `#e6e6e9` foreground, `#FFD60A` accent) and an honest status string.
   - When an invalid, partial, or malformed file arrives after a valid theme was loaded,
     preserve the last valid `ThemeSnapshot` and surface an honest status rather than flashing
     broken colours.
5. **Qt Quick Controls Material style & test isolation.** Set `QQuickStyle::setStyle("Material")`
   in `src/ui/main.cpp`, bind `Material.theme`, `Material.accent`, `Material.background`, and
   `Material.foreground` on the root window, and drive custom control/dialog `background`
   rectangles directly from `theme.radius` and `theme.*` tokens (avoiding `Material.roundedScale`
   enum coercion and unthemed translucent Material dialog chrome). `Theme` is `QML_UNCREATABLE`;
   its default constructor stays strictly offline (fallback palette only, zero host I/O) for
   isolated tests, while `Theme::createHostTheme()` binds the live host environment in `main.cpp`.

## Consequences

- Zero new external dependencies (no third-party TOML library required) and zero shell execution.
- `Theme` runs strictly in the `xkeys` UI process; `xkeysd`, `Remapper`, `ServiceClient`, and
  active Tartarus mappings are completely unaffected by theme switches or reload errors.
- Tests inject temporary `stateRoot`/`configRoot` directories, fake `hyprctl` fixtures, and
  synthetic local event sockets—never touching the host user's Omarchy config or Hyprland.
- Compatibility boundary: if a future Omarchy release moves theme tokens out of
  `omarchy/current/theme/colors.toml` or `[font] base-size` out of `omarchy/shell.toml`, only
  `ThemeReader` needs updating.

## Rejected alternatives

- **Pulling in a third-party TOML library (e.g., `toml++`):** Unnecessary build/packaging
  dependency for flat `key = "#rrggbb"` and `[font] base-size` data already parsed directly
  by Omarchy's own C++/Qt apps.
- **Importing private Quickshell / Omarchy shell QML modules:** Couples `xkeys` to internal
  shell APIs outside the app's contract.
- **Polling `colors.toml` or `hyprctl` on a timer:** Violates Omarchy's event-driven guideline
  and adds unnecessary wakeups.
