# Screenshots: `wlr-screencopy`

`zwlr_screencopy_manager_v1` v3 in the Mutterland plugin, so `grim` and `dms screenshot` work.

**Status:** implemented in `src/compositor/mutterland/screencopy.c` (wl_shm only, off by default via `protocols.screencopy`); `grim` capture verified against the headless compositor (used by [test-visual.sh](VISUAL-CHECKS.md)); no dedicated screencopy test yet.

## What it does

- Global `zwlr_screencopy_manager_v1` v3, created only when `protocols.screencopy` is true.
- `capture_output` and `capture_output_region` (rect in output-local logical coordinates, clamped; empty after clamping gives `failed`), optional cursor overlay.
- `wl_shm` buffers only. No `linux_dmabuf` event is sent; dmabuf buffers are rejected with `invalid_buffer`. `buffer_done` is sent for v3 clients.
- Capture is synchronous inside `copy` with `clutter_stage_paint_to_buffer()` (the primitive the screen-cast monitor source uses), writing straight into the mapped `wl_shm` memory.
- `copy_with_damage` reports the whole frame as damaged and does not wait for the next frame.
- Frames resolve to a monitor at creation and are re-checked at `copy`; monitor removed or resized gives `failed`.
- Copies fail while the session is locked ([SESSION-LOCK.md](SESSION-LOCK.md)).

## Config

`protocols.screencopy` (bool, default `false`): see [CONFIG.md](CONFIG.md#protocols). Off by default because any client that binds it can read everything on screen.

## Source files

`src/compositor/mutterland/screencopy.c/.h`, hooked from `default.c` next to `gamma_control`; protocol `wlr-screencopy-unstable-v1` (private) in the `src/meson.build` protocol table.

## How to test

No automated test. Manual plan, nested as in `agents/test-run.sh` with `protocols.screencopy: true`:

1. `grim /tmp/a.png`, `grim -g "10,10 200x200" /tmp/b.png`: check dimensions and non-blank content.
2. `grim -c` (cursor), `grim -o NAME`.
3. `dms screenshot full --no-clipboard` and `dms screenshot region` with DMS running: the layer-shell selector overlay appears, output file non-empty.
4. Lock the session, run `grim`, expect failure.
5. Scaled output (e.g. 1.5x): buffer size matches what `wl_output` advertises.
6. valgrind/ASan: client disconnect before `ready`, monitor unplug with a pending frame.

`grim` in a headless run would also give a rendering check that [DMS.md](DMS.md) could not do for the bar.

## Reference

### Protocol behaviour

| Item | Behaviour |
|---|---|
| `frame.buffer(format, w, h, stride)` | sent for `wl_shm`; formats `ARGB8888` and `XRGB8888` |
| `frame.flags` | `y_invert` = 0 |
| `frame.ready` | capture timestamp |
| Protocol errors | `already_used` (second `copy`), `invalid_buffer` (wrong size, stride, format, or not `wl_shm`) |
| `overlay_cursor` | 0: `CLUTTER_PAINT_FLAG_NO_CURSORS`; otherwise `FORCE_CURSORS` |

### Capture details

- Rect and scale come from the monitor's logical rect plus the region offset; the buffer size is the capture final size (`clutter_stage_get_capture_final_size()`), which with fractional scale is logical size times scale, rounded the same way for regions.
- Color: the implementation passes a NULL color state to `clutter_stage_paint_to_buffer()`. Using the stage view's output color state (as `meta-screen-cast-monitor-stream-src.c` does) may be needed for correct colors on HDR or calibrated outputs; untested.
- Layer-shell overlays such as the DMS region selector: the frozen frames are taken before the overlay is shown, so it is not in the image.

### How DMS takes screenshots

`dms screenshot` is a Go Wayland client; QML is only the UI. Subcommands: `region` (default), `full` (focused output), `all`, `output -o NAME`, `window`, `last`, `scroll`; flags `--cursor=on`, `--format png|jpg|ppm`, `--no-clipboard`, `--no-file`, `--no-confirm`, `-g`, `--json`. Keybindings are plain spawns of `dms screenshot ...`.

| Protocol | Purpose |
|---|---|
| `zwlr_screencopy_manager_v1` v3 | pixel capture |
| `wl_shm` | copy buffer (the binary logs `wl_shm not available` without it) |
| `zwlr_layer_shell_v1` | region-selector overlay |
| `wp_viewporter` | scales the frozen frame onto the overlay |
| `wl_data_device` | clipboard copy |

Region flow: `dms ipc screenshot begin` (shell closes popouts and drops keyboard focus, via the shell's own IPC); per output `capture_output` then `copy` into a matching shm buffer; on `ready` draw frozen frames on layer-shell overlays; the user drags a rectangle; crop, encode, write the file, copy to clipboard; `failed` aborts. `full`, `all`, `output`, `last` skip the overlay.

## Known gaps / not implemented

- `linux_dmabuf` buffers (OBS and others prefer dmabuf and fall back to shm).
- `copy_with_damage` does not wait for real damage.
- Not run-tested with `grim` or `dms`.
- DMS `window` mode: it uses compositor-specific IPC (Hyprland/Mango/niri) and has no generic backend, so it does not work here. Options: leave unsupported (bind `grim -g` with geometry from [IPC.md](IPC.md)), add a window-capture command based on painting one `MetaWindowActor`, or later `ext-foreign-toplevel-image-capture-source-manager-v1`.
- `scroll` capture not investigated.
- `ext-image-copy-capture-v1` is not implemented (see notes).

## Agent notes

- **DMS findings** came from `dms screenshot --help`, `strings /usr/bin/dms` and `/usr/share/quickshell/dms/` (`DMSShellIPC.qml`, `Common/KeybindActions.js`, `Common/PopoutManager.qml`). No protocol trace was captured; request ordering is inferred from symbols and the protocol XML. `strings` showed no `ext_image_copy_capture` symbols, so ext-image-copy-capture is not a substitute for DMS today. It is the standardised successor (used by newer grim, xdg-desktop-portal-wlr, OBS) and a possible second phase reusing the same paint-to-buffer code. DMS picks the compositor by `/proc/<pid>/comm` and env vars, so Mutterland gets the generic path (output and region screenshots).
- **Rejected/deferred.** Mutter's PipeWire screencast (`org.gnome.Mutter.ScreenCast`) serves xdg-desktop-portal-gnome ([OBS.md](OBS.md)) and does not help wlr-screencopy clients. dmabuf deferred to keep the first version simple. Capturing synchronously in `copy` was chosen as simplest; a per-output `after-paint` hook is the route for real `copy_with_damage`.
- **Pattern.** Modelled on `gamma-control.c` and `data-control.c` (resolve `wl_output` with `meta_wayland_output_from_resource`, invalidate frames on `monitors-changed`, free in `default.c`).
- **Protocol XML** copies exist in `~/.cargo/registry/src/index.crates.io-*/wayland-protocols-wlr-0.3.12/wlr-protocols/unstable/` and in hyprlock's `protocols/`.
- **Open owner decisions** from the design phase: default for `protocols.screencopy` (kept `false` like `data_control`; `true` would make DMS work without a config edit); whether to add ext-image-copy-capture; whether and how to support `window` mode.
- **Commit 0b3ee8527c** ("plugins: Implement wlr-screencopy and org.gnome.Shell.Introspect") added this feature. [DMS.md](DMS.md) already lists the protocol as "Now yes, not yet tested".
