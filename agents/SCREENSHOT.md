# Screenshots — `wlr-screencopy` support and how DMS takes screenshots

Status: **implemented in `src/compositor/plugins/screencopy.c` (wl_shm only, off by default via `protocols.screencopy`); not yet run-tested.** The text below is the original design. `agents/DMS.md` lists `zwlr_screencopy_manager_v1` as missing. This document records how DMS captures the screen and how to add the protocol in-tree, as `src/compositor/plugins/screencopy.c`, following the pattern of `gamma-control.c` and `data-control.c`.

Findings come from `dms screenshot --help`, `strings /usr/bin/dms`, and `/usr/share/quickshell/dms/` (`DMSShellIPC.qml`, `Common/KeybindActions.js`, `Common/PopoutManager.qml`). I did not capture a trace of the protocol traffic, so request ordering below is inferred from the symbols and the protocol XML, not observed.

---

## 1. How DMS takes a screenshot

Screenshots are done by the **`dms` Go binary**, not by QML. The `dms screenshot` subcommand is a Wayland client that talks to the compositor directly. The shell is only involved for UI.

Subcommands: `region` (default), `full` (focused output), `all` (all outputs combined), `output -o NAME`, `window`, `last`, `scroll`. Flags include `--cursor=on`, `--format png|jpg|ppm`, `--no-clipboard`, `--no-file`, `--no-confirm`, `-g` (print geometry), `--json`.

Keybindings are plain spawns (`Common/KeybindActions.js`): `spawn dms screenshot`, `spawn dms screenshot full`, `spawn dms screenshot all`, `spawn dms screenshot window`.

### Protocols the binary uses

| Protocol | Purpose |
|---|---|
| `zwlr_screencopy_manager_v1` (v3, symbols `ZwlrScreencopyFrameV1Buffer/BufferDone/LinuxDmabuf/Flags/Ready/Failed/Damage`) | Pixel capture |
| `wl_shm` | Buffer for the copy. The binary logs `wl_shm not available` when it is absent |
| `zwlr_layer_shell_v1` | Full-screen overlay for the region selector (`dms-niri-probe`, "region selection", "ack configure failed") |
| `wp_viewporter` | Scales the frozen frame onto the overlay |
| `wl_data_device` / clipboard | Copy result to the clipboard (`--no-clipboard` disables it) |
| `ext_data_control` | Used by the clipboard service, not by screenshots |

`strings` shows no `ext_image_copy_capture` or `ext_image_capture_source` symbols. **ext-image-copy-capture is not a substitute for DMS today.**

### Flow (region mode)

1. `dms screenshot` runs `dms ipc screenshot begin`. This sets `PopoutManager.screenshotActive = true` in the shell. The shell closes popouts and drops keyboard focus (`KeyboardFocus.qml`, `ModalManager.qml`). `getSurfaces` returns the shell's own surfaces as JSON. `end` clears the flag. This handshake uses the shell's own IPC, so it does not depend on the compositor.
2. For each `wl_output`, the client calls `capture_output(overlay_cursor, output)` and then `copy(wl_buffer)`. It reads the `buffer` / `linux_dmabuf` / `buffer_done` events first, and allocates a `wl_shm` buffer matching the advertised format, width, height and stride.
3. On `ready` it has a frozen frame per output. It creates a layer-shell surface on the overlay layer for each output, draws the frozen frame on it, and lets the user drag a rectangle.
4. On confirmation it crops from the frozen frames. Outputs are combined in compositor coordinates for `all`. It encodes png/jpg/ppm, writes the file (`dms-window-%d.png` style names), and copies the result to the clipboard.
5. `failed` aborts with `screencopy failed` / `frame copy failed`.

`full`, `all`, `output` and `last` skip steps 1 and 3. They capture and encode.

### What DMS does not do on this compositor

- **`window` mode** is documented as "Hyprland/Mango/niri". It queries the compositor's own IPC for the focused window geometry, and has no generic backend. On Mutterland it will not work with only screencopy. Either do nothing, or provide a way for it to work (see §5).
- **Scroll capture** uses repeated screencopy plus input injection or scroll synthesis, depending on the compositor. Not investigated.
- DMS identifies the compositor by `/proc/<pid>/comm` and env vars (`agents/DMS.md`), so it takes the generic path here. Generic still includes screenshots by output and region.

---

## 2. Protocol to implement

`zwlr_screencopy_manager_v1` **version 3**, XML at `wlr-screencopy-unstable-v1.xml`. A copy exists in `~/.cargo/registry/src/index.crates.io-*/wayland-protocols-wlr-0.3.12/wlr-protocols/unstable/` and in `~/Developer/system/hyprlock/protocols/`. Copy it to `protocol/` like the other `wlr-*` files and register it in `src/meson.build` next to `wlr-gamma-control-unstable-v1`:

```meson
['wlr-screencopy-unstable-v1', 'private', ],
```

Interface summary:

| Request / event | Behaviour to implement |
|---|---|
| `capture_output(frame, overlay_cursor, output)` | Create a frame for the whole output |
| `capture_output_region(frame, overlay_cursor, output, x, y, w, h)` | Same, for a rect in **output-local logical coordinates**. Clamp to the output. Empty after clamping → `failed` |
| `frame.buffer(format, w, h, stride)` | Send for `wl_shm` first |
| `frame.linux_dmabuf(fourcc, w, h)` (v3) | Optional. Skip at first |
| `frame.buffer_done` (v3) | Always send after the buffer events. Required for v3 clients |
| `frame.copy(buffer)` / `copy_with_damage` | Validate and capture |
| `frame.flags(y_invert)` | `0` for this implementation |
| `frame.damage(x,y,w,h)` | Send before `ready` for `copy_with_damage`. Whole frame is allowed |
| `frame.ready(tv_sec_hi, tv_sec_lo, tv_nsec)` | Capture timestamp |
| `frame.failed` | Any error. Includes output removed before copy |

Protocol errors (`wl_resource_post_error`): `already_used` (second `copy`), `invalid_buffer` (wrong size, stride, format, or not `wl_shm`).

### Capture mechanism

`clutter_stage_paint_to_buffer()` (`clutter/clutter/clutter-stage.h:185`) renders the stage into CPU memory. This is what gnome-shell's screenshot does. It does not need `wl_shm` write support from Cogl, because we pass the mapped `wl_shm_buffer` memory straight in:

```c
wl_shm_buffer_begin_access (shm);
ok = clutter_stage_paint_to_buffer (stage, &rect, scale,
                                    wl_shm_buffer_get_data (shm),
                                    wl_shm_buffer_get_stride (shm),
                                    COGL_PIXEL_FORMAT_BGRA_8888_PRE, /* = WL_SHM_FORMAT_ARGB8888 */
                                    color_state, paint_flags, &error);
wl_shm_buffer_end_access (shm);
```

Details:

- **Rect and scale.** Take the monitor's logical rect from `MetaMonitor` / `MetaLogicalMonitor`, then offset by the region. Use `clutter_stage_get_capture_final_size()` to find the size the buffer must have. Advertise that size in `buffer`, so the client allocates the right thing. With fractional scale, the physical size is the logical size × scale, and the region must be rounded the same way.
- **Cursor.** `overlay_cursor == 0` → `CLUTTER_PAINT_FLAG_NO_CURSORS`. Otherwise `CLUTTER_PAINT_FLAG_FORCE_CURSORS`.
- **Color state.** Use the stage view's output color state (see how `meta-screen-cast-monitor-stream-src.c` and gnome-shell's screenshot obtain it), otherwise colors differ on HDR or calibrated outputs.
- **Format.** Advertise only `ARGB8888` and `XRGB8888`. Both are required by every `wl_shm` client.
- **Timing.** Capturing inside the `copy` request handler is simplest and what the first implementation should do. `copy_with_damage` can wait for the next frame of that output (hook `ClutterStageView` `after-paint`, or the stage `after-paint`). Until then, answer immediately with full damage.
- **Layer-shell overlays.** The region selector puts its own overlay on top. When capturing the next output the frozen frames are already taken, so it is not in the image. DMS uses the `begin` handshake only to hide shell popouts.
- **Session lock.** While `session-lock.c` has a lock active, `copy` must send `failed` so a client cannot read what is behind the lock screen.
- **Privacy.** A screen reader can see everything. Gate the global the same way as `data_control` (off by default), via `meta_plugin_config_protocol_enabled ("screencopy", FALSE)` and document it in `agents/CONFIG.md` next to `gamma` and `data_control`. If DMS screenshots should work without any edit, default to `TRUE`, which is a decision for the owner (see §6).

### Skeleton

Follow `gamma-control.c`:

```c
/* screencopy.h */
typedef struct _MetaScreencopy MetaScreencopy;
MetaScreencopy * meta_screencopy_new  (MetaPlugin     *plugin);
void             meta_screencopy_free (MetaScreencopy *self);
```

- `meta_screencopy_new`: return `NULL` when `!meta_plugin_config_protocol_enabled ("screencopy", …)`. Otherwise `wl_global_create (wl_display, &zwlr_screencopy_manager_v1_interface, 3, self, bind)`.
- Per frame: `struct { resource, MetaMonitor *monitor (weak), MtkRectangle rect, gboolean overlay_cursor, gboolean used; }`.
- Resolve `wl_output` → monitor with `meta_wayland_output_from_resource` (see how `gamma-control.c` and `output-management.c` do it).
- Invalidate frames on `monitors-changed` (as gamma-control does).
- Free in `default.c` next to `gamma_control`.
- Files to touch: `protocol/wlr-screencopy-unstable-v1.xml`, `src/meson.build`, `src/compositor/plugins/{screencopy.c,screencopy.h,meson.build,default.c}`, `agents/CONFIG.md`, `agents/DMS.md` (change the "No" rows).

---

## 3. What about `ext-image-copy-capture-v1`?

The system has `/usr/share/wayland-protocols/staging/ext-image-copy-capture` and `ext-image-capture-source`. These are the standardised replacement, used by newer `grim`, xdg-desktop-portal-wlr and OBS. DMS does not use them, so they are **not required for DMS** and are a second phase. If added later, the same paint-to-buffer code is reused. Only the session and source object model differs.

Mutter already has PipeWire screencast (`src/backends/meta-screen-cast*.c`) behind `org.gnome.Mutter.ScreenCast`. That serves xdg-desktop-portal-gnome and does not help `wlr-screencopy` clients.

---

## 4. Verification plan

1. Build, then run nested as in `agents/test-run.sh` with `protocols.screencopy: true` in the config.
2. `grim /tmp/a.png` (grim uses wlr-screencopy) and `grim -g "10,10 200x200" /tmp/b.png`. Check dimensions and that the content is not blank.
3. `grim -c` for cursor overlay. `grim -o NAME`.
4. `dms screenshot full --no-clipboard` and `dms screenshot region` under the nested compositor with DMS running. Check that the selector overlay appears (layer-shell) and the output file is non-empty.
5. Lock the session (`agents/SESSION-LOCK.md`), run `grim`, expect failure.
6. Run with a scaled output (e.g. 1.5×) and compare buffer size against what `wl_output` advertises.
7. Run under `valgrind`/ASan for resource destruction while a frame is pending (client disconnect before `ready`, monitor unplug).

Headless note: in `agents/DMS.md` a headless run could not verify bar rendering. `grim` on a headless run would give that check, so this feature also helps testing.

---

## 5. Window screenshots (optional)

DMS `window` mode needs a compositor-specific IPC. Options:

- Leave it unsupported (default). Users can bind `grim -g "$(...)"` with geometry from `agents/IPC.md`'s D-Bus `org.mutterland.Compositor1`.
- Add a `captureWindow` command or IPC method that calls `clutter_actor_paint_to_buffer` style capture of one `MetaWindowActor`. It is independent of `wlr-screencopy`.
- Longer term, `ext-foreign-toplevel-image-capture-source-manager-v1` (staging) allows per-toplevel capture through ext-image-copy-capture.

## 6. Open questions for the owner

- Default for `protocols.screencopy`: `false` like `data_control` (safer) or `true` like `gamma` (DMS works immediately)?
- Is `wl_shm`-only acceptable? DMS handles it. Some clients (OBS) prefer dmabuf and fall back to shm.
- Implement ext-image-copy-capture in the same pass, or only after DMS works?
- Should `window` mode be made to work, and by which route in §5?
