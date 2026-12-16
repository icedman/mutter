# OBS Studio on Mutterland — why it does not work

Status: **steps 1–2 of §5 implemented, not yet run-tested** (needs `./mutterland.py` install and a fresh GDM login; the running session is unchanged). Files: `data/mutterland/{mutterland.service.in, mutterland-session.in, mutterland-shutdown.target, mutterland-portals.conf}`, installer changes in `mutterland.py`, and `import_session_environment()` in `src/compositor/plugins/default.c` (runs `dbus-update-activation-environment --systemd WAYLAND_DISPLAY DISPLAY ...` only when `MUTTERLAND_SESSION=1`, which the unit sets, so nested/test runs do not touch the real session). The session script is a **new** `Exec=` for the GDM entry and runs `mutterland.service` (`BindsTo=graphical-session.target`). The unit is `Type=notify`: the plugin imports the environment, waits for `org.gnome.Mutter.ServiceChannel`/`ScreenCast` on the bus, then runs `systemd-notify --ready`. This is needed because `xdg-desktop-portal-gnome` checks the display server once at startup: it was started at the same second as mutter (`Type=simple`), saw no `ServiceChannel` owner, logged "Non-compatible display server, exposing settings only", and never exported ScreenCast, so OBS hid "Screen Capture (PipeWire)" (portal reported `AvailableSourceTypes: 0`). The session script stops the service on logout (trap) and replaces a stale one left by a dead login session (found 2026-12-16: the service outlived GDM logout in the user manager, so the next login hit the "already running" guard and bounced to GDM). The frontend portal caches the backend's ScreenCast version once at startup, and the backend exports ScreenCast asynchronously, so a frontend started in the same second reports `version 0` (found live: backend `version 5`, `AvailableSourceTypes 7`; frontend `0`). Fix: drop-in `xdg-desktop-portal.service.d/mutterland.conf` with an `ExecStartPre` that waits for the backend's ScreenCast (no-op unless `XDG_CURRENT_DESKTOP=mutterland`). Generated files pass `sh -n` and `systemd-analyze --user verify`. Diagnosis findings were taken from the live Mutterland session on 2026-12-16 (OBS 32.1.1, xdg-desktop-portal 1.22.1, xdg-desktop-portal-gnome 50.0, xdg-desktop-portal-wlr 0.8.5, PipeWire 1.6.12, Fedora 44). Each claim is marked **verified** (observed here) or **inferred** (from docs/source, not run).

## 1. Short answer

OBS on Wayland has no direct access to the screen. It asks **xdg-desktop-portal** (`org.freedesktop.portal.ScreenCast`), which picks a backend, which asks the compositor for a PipeWire stream. Our session breaks at the first link: **the portal service never starts**. The compositor-side capture (Mutter's `org.gnome.Mutter.ScreenCast`) is already present and is not the problem.

Under gnome-shell this works because `gnome-session` brings up the user-session plumbing (`graphical-session.target`, imported environment, `XDG_CURRENT_DESKTOP=GNOME`) that the portal needs. Our session is started by GDM straight into `mutter --wayland --mutter-plugin libmutterland.so` and does none of it.

## 2. Evidence (verified)

OBS log (`~/.config/obs-studio/logs/2026-12-16 19-10-56.txt`):

```
[pipewire] No capture sources available
dbus reply error: NameHasNoOwner "Could not activate remote peer 'org.freedesktop.portal.Desktop': startup job failed"
Failed to register with host portal ...
[camera-portal] Error accessing camera: ... Could not activate remote peer 'org.freedesktop.portal.Desktop': startup job failed
```

The camera-portal error is not a camera problem. OBS's PipeWire camera source also goes through `org.freedesktop.portal.Desktop`, which does not exist, so it fails with the same message as screen capture. Every portal client in the session fails this way (journal shows `loupe` failing on Inhibit/Settings/Registry too).

Why the portal does not exist:

```
$ systemctl --user is-active graphical-session.target
inactive
$ systemctl --user cat xdg-desktop-portal.service
[Unit]
PartOf=graphical-session.target
Requisite=graphical-session.target
After=graphical-session.target
...
journal: Dependency failed for xdg-desktop-portal.service - Portal service.
```

`Requisite=graphical-session.target` means systemd refuses to start the portal unless the target is already active. Nothing in our session activates it, so D-Bus activation of `org.freedesktop.portal.Desktop` fails every time.

Session setup (from `/proc/<mutter pid>/environ` and `ps`): mutter is a child of `gdm-wayland-session`, with `XDG_CURRENT_DESKTOP=mutterland`, `DESKTOP_SESSION=mutterland`. No `gnome-session`, no `gnome-*` user units.

The systemd user manager's own environment is also not ours: `XDG_CURRENT_DESKTOP=GNOME`, `XDG_SESSION_DESKTOP=gnome`, `WAYLAND_DISPLAY=wayland-0`. Services started by systemd or D-Bus activation (the portal and its backends) read that environment, not the compositor's. Nothing in the Mutterland session imports its own values (`dbus-update-activation-environment --systemd` / `systemctl --user import-environment` are not called by `mutterland.desktop` or `mutterland.py`).

What *is* working (verified with `busctl --user list`): Mutter in this tree owns `org.gnome.Mutter.ScreenCast`, `org.gnome.Mutter.RemoteDesktop`, `DisplayConfig`, `InputCapture`. `pipewire`, `pipewire-pulse` and `wireplumber` are installed and PipeWire is running. OBS's audio (pulse) works.

## 3. Second problem, hidden behind the first: backend selection

Even with the portal running, it must choose a ScreenCast backend. It reads `portals.conf` named after `XDG_CURRENT_DESKTOP` (lowercased), then falls back to a generic `portals.conf` ([portals.conf(5)](https://man.archlinux.org/man/portals.conf.5)). Installed here: `gnome-portals.conf`, `wlroots-portals.conf`, `sway-portals.conf`, `niri-portals.conf`, `cosmic-portals.conf`. **There is no `mutterland-portals.conf` and no `~/.config/xdg-desktop-portal/portals.conf`** (verified).

Backends are also matched by `UseIn=` in `/usr/share/xdg-desktop-portal/portals/*.portal`: `gnome.portal` has `UseIn=gnome`, `wlr.portal` has `UseIn=wlroots;sway;Wayfire;river;phosh;Hyprland;`. `mutterland` is in neither list. So with `XDG_CURRENT_DESKTOP=mutterland` no ScreenCast backend is selected (inferred from the docs above; I could not run it because the portal will not start).

Mir's docs describe the same fix for a custom compositor: a `<name>-portals.conf` mapping ScreenCast to a backend ([Mir: enable screencasting](https://canonical.com/mir/docs/2.32/configuring/how-to/enable-screencasting/)).

## 4. Which backend can serve us

| Backend | What it needs from the compositor | Status in this tree |
|---|---|---|
| `xdg-desktop-portal-gnome` | `org.gnome.Mutter.ScreenCast` (exported only once that service is present — it then shows the portal), `DisplayConfig` for monitors, `org.gnome.Shell.Introspect` for the window list (from reading its `screencast.c`; Introspect is used to *restore* window streams, whether the picker dialog needs it is unconfirmed). Screenshot portal uses `org.gnome.Shell.Screenshot`. | ScreenCast, RemoteDesktop, DisplayConfig present. **`org.gnome.Shell.Introspect` and `.Screenshot` are not provided** (grep of the plugin and `src/core` finds nothing). Monitor capture should work; window capture and the Screenshot portal likely will not. Unverified. |
| `xdg-desktop-portal-wlr` | `zwlr_screencopy_manager_v1` (and output info). Monitor capture only; no window capture without toplevel-export. | `src/compositor/plugins/screencopy.c` exists, wl_shm only, off by default (`protocols.screencopy`), **not yet run-tested** (`agents/SCREENSHOT.md`). Whether xdpw accepts a shm-only compositor is unverified. |
| Neither | — | — |

Recommended first target: **the gnome backend for ScreenCast + RemoteDesktop**. It needs no new compositor code, only session plumbing and config. Window capture and the Screenshot portal are follow-up work (provide a minimal `org.gnome.Shell.Introspect`, or route Screenshot to another backend).

## 5. Fix plan

1. **Make the session systemd-aware** (the actual blocker). `graphical-session.target` has `RefuseManualStart=yes`, so it cannot be started directly. Do what niri/sway-style sessions do: ship a user unit, e.g. `mutterland.service` + `mutterland-session.target` with `BindsTo=graphical-session.target`, and start it from the session. Before that, import the environment so activated services see the right values:
   ```
   dbus-update-activation-environment --systemd WAYLAND_DISPLAY XDG_CURRENT_DESKTOP=mutterland XDG_SESSION_TYPE DISPLAY
   systemctl --user start mutterland-session.target
   ```
   Wire this into the `Exec=` wrapper generated by `mutterland.py` (today it is a bare `env ... mutter ...`) and `agents/mutterland.desktop`. Add `Wants=`/`After=` for `xdg-desktop-portal.service` if needed.
2. **Add `mutterland-portals.conf`** (install to `/usr/share/xdg-desktop-portal/` or `~/.config/xdg-desktop-portal/portals.conf` for testing):
   ```
   [preferred]
   default=gtk
   org.freedesktop.impl.portal.ScreenCast=gnome
   org.freedesktop.impl.portal.RemoteDesktop=gnome
   ```
   Alternative: `XDG_CURRENT_DESKTOP=mutterland:GNOME` (a colon-separated list is supported), which makes `gnome-portals.conf` and `gnome.portal` match with no new file. Side effect: every program keying on `GNOME` will treat this as GNOME (DMS, GTK settings), so prefer the explicit conf.
3. **Verify in order**: `systemctl --user is-active graphical-session.target` → `busctl --user get-property org.freedesktop.portal.Desktop /org/freedesktop/portal/desktop org.freedesktop.portal.ScreenCast AvailableSourceTypes` → OBS: add "Screen Capture (PipeWire)" and check the log for `[pipewire] ...` lines instead of `No capture sources available`. `journalctl --user -u xdg-desktop-portal -u xdg-desktop-portal-gnome` for backend errors.
4. **Then gaps**: window capture (Introspect), Screenshot portal, camera (should start working with step 1 alone, since it only needs the portal), and a test of `screencopy.c` against `xdpw` if the wlr route is wanted.
5. Document the session requirements in `agents/CONFIG.md` / README so other portal users (file chooser, settings, inhibit) are not surprised.

## 6. Things still unknown

- Whether `xdg-desktop-portal-gnome`'s picker dialog works without gnome-shell (it may call `org.gnome.Shell` for the dialog or Introspect for the window tab). Needs a run.
- Whether Mutter's own ScreenCast stream path has Mutterland-specific problems (e.g. the capture restriction hook added for session lock, `meta_compositor_set_capture_restricted()`, should be off when unlocked). Not exercised yet.
- NVIDIA/dmabuf negotiation issues reported elsewhere ([mutter#2532](https://gitlab.gnome.org/GNOME/mutter/-/issues/2532)) are unrelated to the failure here, because the failure is before any buffer negotiation, but could appear afterwards on NVIDIA hardware. OBS's log shows `obs-nvenc` loaded on this machine.

## Sources

- [portals.conf(5)](https://man.archlinux.org/man/portals.conf.5)
- [Mir: How to enable screencasting](https://canonical.com/mir/docs/2.32/configuring/how-to/enable-screencasting/)
- [xdg-desktop-portal-gnome `screencast.c`](https://raw.githubusercontent.com/GNOME/xdg-desktop-portal-gnome/main/src/screencast.c)
- [xdg-desktop-portal-wlr: systemd user services, pam, and environment variables](https://www.github.com/emersion/xdg-desktop-portal-wlr/wiki/systemd-user-services,-pam,-and-environment-variables)
- [Mutter issue 2532: OBS capture with NVIDIA + Wayland](https://gitlab.gnome.org/GNOME/mutter/-/issues/2532)

## Window capture: `org.gnome.Shell.Introspect`

Screen capture worked once the portal was running, but OBS's "Window Capture
(PipeWire)" listed no windows. The portal backend (xdg-desktop-portal-gnome)
builds its window picker from `org.gnome.Shell.Introspect.GetWindows` and
refreshes it on `WindowsChanged`. Mutterland did not own that name, so the
picker was empty.

`src/compositor/plugins/introspect.c` now implements the interface:

- `GetWindows` returns `a{ta{sv}}` keyed by `meta_window_get_id()`. That is the
  id `org.gnome.Mutter.ScreenCast.RecordWindow` resolves with
  `meta_display_get_window_from_id`, so a picked window maps to a stream.
  Keys: `app-id`, `title`, `wm-class`, `client-type`, `is-hidden`, `has-focus`,
  `width`, `height`. Only normal, dialog, modal-dialog and utility windows
  are listed.
- `GetRunningApplications`, plus the `version` (3), `AnimationsEnabled` and
  `ScreenSize` properties.
- `WindowsChanged` / `RunningApplicationsChanged`, debounced to 50 ms, on
  window create/unmanage, focus, title and wm-class changes.
- Access control: only the owners of `org.freedesktop.impl.portal.desktop.gnome`
  and `.gtk` may call it (as gnome-kiosk does). Set
  `MUTTERLAND_INTROSPECT_UNSAFE=1` to allow any caller, for debugging.

Test: `agents/test-introspect.sh` starts the uninstalled build headless on a
private bus. It checks access denial, an empty list, two `foot` windows listed
with title and app-id, the properties, `RecordWindow` accepting a listed id,
and `WindowsChanged` on window open and close. All checks pass.

To pick this up on the real session: reinstall the plugin
(`./mutterland.py --no-build`), then log out and back in.

Still missing: `org.gnome.Shell.Screenshot`, which the Screenshot portal uses.
