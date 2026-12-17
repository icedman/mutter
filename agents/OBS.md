# Screen capture, portals and OBS

How screen sharing (OBS, `xdg-desktop-portal`) works in a Mutterland login session, and what the session unit, portal config and `org.gnome.Shell.Introspect` service do to make it work.

**Status:** implemented. Session unit, portal backend selection and the portal drop-in were written for a real GDM login and only checked with `sh -n` and `systemd-analyze --user verify`. Screen capture through the portal was later reported working in a live session (OBS screen capture; window capture needed Introspect). `org.gnome.Shell.Introspect` is headless-tested. `org.gnome.Shell.Screenshot` (used by the Screenshot portal) is not provided.

## How it works

OBS on Wayland has no direct screen access. It calls `xdg-desktop-portal` (`org.freedesktop.portal.ScreenCast`), which picks a backend (`xdg-desktop-portal-gnome`), which asks the compositor for a PipeWire stream through `org.gnome.Mutter.ScreenCast`. Mutter in this tree already owns `org.gnome.Mutter.ScreenCast`, `RemoteDesktop`, `DisplayConfig` and `InputCapture`. What a bare `mutter --wayland` session lacks is the user-session plumbing gnome-session normally provides. Mutterland supplies it as follows.

| Piece | File (templates in `data/mutterland/`) | Why |
|---|---|---|
| User service | `mutterland.service.in` | `Type=notify`, `BindsTo=graphical-session.target`. `xdg-desktop-portal.service` has `Requisite=graphical-session.target`, which has `RefuseManualStart=yes`, so the compositor itself must be a unit that binds it. Sets `MUTTERLAND_SESSION=1`. |
| Shutdown target | `mutterland-shutdown.target` | Conflicts with `graphical-session.target` so logout tears the session down. |
| Session script | `mutterland-session.in` (installed as `bin/mutterland-session`, the `Exec=` of the GDM entry) | Sets `XDG_CURRENT_DESKTOP=mutterland`, `XDG_SESSION_DESKTOP`, `XDG_SESSION_TYPE`, imports the login environment (`dbus-update-activation-environment --systemd --all`), starts the service, stops it on logout (trap), and replaces a stale service left by a dead login session. |
| Environment import | `import_session_environment()` in `src/compositor/mutterland/default.c` | Only when `MUTTERLAND_SESSION=1`, so nested and test runs never touch the real session. Runs `dbus-update-activation-environment --systemd WAYLAND_DISPLAY DISPLAY XAUTHORITY XDG_CURRENT_DESKTOP XDG_SESSION_TYPE XDG_SESSION_DESKTOP`, waits until mutter owns `org.gnome.Mutter.ServiceChannel` and `.ScreenCast`, then `systemd-notify --ready`. Mutter itself only pushes these to `org.gnome.SessionManager`, which does not exist here. |
| Backend selection | `mutterland-portals.conf` (installed to `/usr/share/xdg-desktop-portal/`) | portals.conf is looked up by lowercased `XDG_CURRENT_DESKTOP`. Maps `ScreenCast` and `RemoteDesktop` to `gnome`, `default=gtk`. Backends are also matched by `UseIn=` in `*.portal` files and `mutterland` is in none of them, so the explicit conf is needed. |
| Portal drop-in | `xdg-desktop-portal-mutterland.conf`, installed as `xdg-desktop-portal.service.d/mutterland.conf` | `ExecStartPre` waits for the backend's ScreenCast interface (no-op unless `XDG_CURRENT_DESKTOP=mutterland`). The frontend caches the backend ScreenCast version once at startup and the backend exports it asynchronously. |
| Window list | `src/compositor/mutterland/introspect.c` | See below. |

`./mutterland.py` installs all of this ([MUTTERLAND.md](MUTTERLAND.md#build-and-install)). After changing the plugin, `./mutterland.py --no-build` reinstalls, then log out and in. Do not set `XDG_CURRENT_DESKTOP=mutterland:GNOME` as a shortcut: it makes DMS, GTK settings and others treat the session as GNOME.

### `org.gnome.Shell.Introspect`

`xdg-desktop-portal-gnome` builds its window picker from `org.gnome.Shell.Introspect.GetWindows` and refreshes on `WindowsChanged`; OBS "Window Capture (PipeWire)" is empty without it. `introspect.c` implements:

- `GetWindows` returning `a{ta{sv}}` keyed by `meta_window_get_id()` (the id `org.gnome.Mutter.ScreenCast.RecordWindow` resolves with `meta_display_get_window_from_id`). Keys: `app-id`, `title`, `wm-class`, `client-type`, `is-hidden`, `has-focus`, `width`, `height`. Only normal, dialog, modal-dialog and utility windows are listed.
- `GetRunningApplications`; properties `version` (3), `AnimationsEnabled`, `ScreenSize`.
- `WindowsChanged` and `RunningApplicationsChanged`, debounced to 50 ms, on window create/unmanage, focus, title and wm-class changes.
- Access control: only owners of `org.freedesktop.impl.portal.desktop.gnome` and `.gtk` may call it (as gnome-kiosk does). `MUTTERLAND_INTROSPECT_UNSAFE=1` allows any caller (debugging).

## Config keys

None specific. Session-related environment variables (`MUTTERLAND_SESSION`, `MUTTERLAND_INTROSPECT_UNSAFE`) are set by the unit or for debugging. Capture-related config: `protocols.screencopy` for the wlr route ([CONFIG.md](CONFIG.md#protocols), [SCREENSHOT.md](SCREENSHOT.md)). Locked sessions: [SESSION-LOCK.md](SESSION-LOCK.md).

## Source files

`src/compositor/mutterland/introspect.c/.h`, `default.c` (`import_session_environment()`), `data/mutterland/*`, `mutterland.py` (installer).

## How to test

- `agents/test-introspect.sh`: headless on a private bus. Checks access denial, an empty list, two `foot` windows listed with title and app-id, the properties, `RecordWindow` accepting a listed id, and `WindowsChanged` on open and close. All pass.
- Session plumbing needs a real GDM login after install. Verify in order: `systemctl --user is-active graphical-session.target`; `busctl --user get-property org.freedesktop.portal.Desktop /org/freedesktop/portal/desktop org.freedesktop.portal.ScreenCast AvailableSourceTypes` (non-zero); OBS "Screen Capture (PipeWire)" logs `[pipewire]` lines instead of `No capture sources available`; `journalctl --user -u xdg-desktop-portal -u xdg-desktop-portal-gnome` for backend errors.

## Backend options

| Backend | Needs from the compositor | State here |
|---|---|---|
| `xdg-desktop-portal-gnome` (used) | `org.gnome.Mutter.ScreenCast` (it exports ScreenCast only once that service exists), `DisplayConfig`, `org.gnome.Shell.Introspect` for windows; Screenshot portal uses `org.gnome.Shell.Screenshot` | ScreenCast, RemoteDesktop, DisplayConfig, Introspect present. `Screenshot` missing. |
| `xdg-desktop-portal-wlr` | `zwlr_screencopy_manager_v1`, monitor capture only | `screencopy.c` exists (wl_shm only, off by default, not run-tested). Whether xdpw accepts a shm-only compositor is unverified. |

## Known gaps / unknown

- `org.gnome.Shell.Screenshot` not provided, so the Screenshot portal likely fails; route it to another backend or implement a minimal service.
- Camera and other portal clients (file chooser, settings, inhibit) only need the portal to start; expected to work with the session unit, not separately verified.
- Unknown whether the gnome backend's picker dialog needs `org.gnome.Shell` beyond Introspect.
- `meta_compositor_set_capture_restricted()` (session lock hook) should be off when unlocked; not specifically exercised against portal streams.
- NVIDIA dmabuf negotiation issues ([mutter#2532](https://gitlab.gnome.org/GNOME/mutter/-/issues/2532)) could appear on NVIDIA hardware; OBS loaded `obs-nvenc` on the dev machine.
- Session requirements are not yet written up in CONFIG.md for other portal users.

## Agent notes

Evidence below was taken from a live session on 2026-12-16 unless marked. Machine: OBS 32.1.1, xdg-desktop-portal 1.22.1, xdg-desktop-portal-gnome 50.0, xdg-desktop-portal-wlr 0.8.5, PipeWire 1.6.12, Fedora 44. Labels: **verified** (observed), **inferred** (from docs/source, not run).

- **Original failure (verified).** OBS log: `[pipewire] No capture sources available`, `NameHasNoOwner "Could not activate remote peer 'org.freedesktop.portal.Desktop': startup job failed"`. The camera-portal error in the same log is not a camera problem: OBS's camera source also goes through `org.freedesktop.portal.Desktop`. `loupe` failed on Inhibit/Settings/Registry the same way.
- **Root cause (verified).** `graphical-session.target` was inactive; `xdg-desktop-portal.service` has `PartOf/Requisite/After=graphical-session.target`, journal: `Dependency failed for xdg-desktop-portal.service`. Mutter was a child of `gdm-wayland-session` with `XDG_CURRENT_DESKTOP=mutterland`, no `gnome-session`. The systemd user manager's own environment was `XDG_CURRENT_DESKTOP=GNOME`, `XDG_SESSION_DESKTOP=gnome`, `WAYLAND_DISPLAY=wayland-0`, and activated services read that, not the compositor's. Working already: Mutter ScreenCast/RemoteDesktop/DisplayConfig/InputCapture names (`busctl --user list`), PipeWire, wireplumber, pulse audio.
- **Backend selection (verified files, inferred behaviour).** Installed confs were `gnome`, `wlroots`, `sway`, `niri`, `cosmic`; no `mutterland-portals.conf`. `gnome.portal` has `UseIn=gnome`, `wlr.portal` has `UseIn=wlroots;sway;Wayfire;river;phosh;Hyprland;`. That no backend would be picked for `mutterland` was inferred (portal would not start to test). Mir documents the same fix for a custom compositor ([Mir: enable screencasting](https://canonical.com/mir/docs/2.32/configuring/how-to/enable-screencasting/)); format in [portals.conf(5)](https://man.archlinux.org/man/portals.conf.5).
- **Type=notify and readiness (verified).** With `Type=simple` the portal backend started the same second as mutter, saw no `ServiceChannel` owner, logged "Non-compatible display server, exposing settings only" and never exported ScreenCast, so the portal reported `AvailableSourceTypes: 0` and OBS hid screen capture. Hence the plugin waits for the bus names before `systemd-notify --ready`.
- **Portal version cache (verified).** Backend `version 5`, `AvailableSourceTypes 7`, but a frontend started in the same second reported `version 0`. Hence the `ExecStartPre` drop-in.
- **Stale service (found 2026-12-16).** The service outlived GDM logout in the user manager, so the next login hit the "already running" guard and bounced back to GDM. Hence the trap and stale-service replacement in the session script.
- **Design choice.** Modelled on niri-session: a service plus `graphical-session.target` binding rather than starting the target manually. The earlier plan named `mutterland-session.target`; the implemented pair is `mutterland.service` and `mutterland-shutdown.target`.
- **Introspect discovery.** Screen capture worked once the portal ran, but window capture listed no windows because Mutterland did not own `org.gnome.Shell.Introspect`. From reading xdg-desktop-portal-gnome's `screencast.c` (inferred): Introspect is used for window streams; whether the picker needs it is unconfirmed.
- **Verification level.** Generated session files pass `sh -n` and `systemd-analyze --user verify`.

Sources: [xdg-desktop-portal-gnome `screencast.c`](https://raw.githubusercontent.com/GNOME/xdg-desktop-portal-gnome/main/src/screencast.c), [xdg-desktop-portal-wlr systemd/env notes](https://www.github.com/emersion/xdg-desktop-portal-wlr/wiki/systemd-user-services,-pam,-and-environment-variables).
