# Local patches (not upstream)

The DLC32 MAX build needs small patches inside the submodules. They are not
committed to the submodule repos; re-apply them after a submodule update with:

```sh
python3 scripts/patch_submodules.py
```

## 1. `main/grbl/config.h` — 4 axes

```diff
-#define N_AXIS 3 // Number of axes
+#define N_AXIS 4 // Number of axes (MKS DLC32 MAX: X, Y, Z + A)
```

The MKS DLC32 MAX exposes X/Y/Z/A, so the core must compile with 4 axes.
(Setting this in `my_machine.h` alone is not enough: the core TUs do not see it.)

## 2. `main/networking/ftpd.c` — do not mount SD from `ftpd_init()`

```diff
 #if FS_ENABLE & FS_SDCARD
-        sdcard_getfs(); // try to mount SD card
+        // Do NOT mount the SD card here: ftpd_init() can be called from the
+        // WiFi/IP event context while the SD startup mount is still pending,
+        // and a concurrent f_mount()/diskio registration crashes.
+        // The SD card is mounted by sdcard_auto_mount() at startup, by $FM,
+        // or when the card is detected; FTP picks mounts up via vfs.on_mount.
 #endif
```

`ftpd_init()` runs from the WiFi/IP event context. With an SD card inserted it
called `sdcard_getfs()` → `sdcard_mount()` → `f_mount()` → `ff_diskio_register()`
concurrently with the startup mount, which crashed (LoadProhibited) and put the
board into a boot loop — the A/B rollback then reverted the new firmware.

## 3. `main/grbl/protocol.c` — report the status of injected commands

```diff
-            else // Parse and execute g-code block.
-                gc_execute_block(xcommand);
+            else if((gc_state.last_error = gc_execute_block(xcommand)) != Status_OK)
+                grbl.report.status_message(gc_state.last_error); // report to the calling stream
```

Commands pushed in by the web UI (`grbl.enqueue_gcode()`) had their status thrown
away, so a bad command from the console produced no output at all — while `$`
commands did report. Now `error:N` is sent to the stream that asked.

## 5. `main/sdcard/fs_stream.c` - realtime byte injection

```diff
+FLASHMEM bool stream_inject_rt (uint8_t c)
+{
+    io_stream_t *stream = stream_is_file() ? &active_stream : &hal.stream;
+
+    return stream->enqueue_rt_command ? stream->enqueue_rt_command(c)
+                                      : protocol_enqueue_realtime_command(c);
+}
```

A byte coming from the web UI has to reach whoever owns the input handler. While a
file is streaming, the tool change suspension installs `await_toolchange_ack` on the
*saved* stream (`active_stream`), while `hal.stream` is the file stream - so calling
`protocol_enqueue_realtime_command()` directly, as the UI did, dropped the `0xA3` and
a tool change could never be released from the browser.

## 6. `main/grbl/motion_control.c` — arc segments through the mc_line hook

`mc_arc()` called `mc_line()` directly, so heightmap Z compensation never saw
arc segments; it now goes through the `grbl.mc_line` hook (R8), including the
final segment to the target.

## 7. `main/grbl/tool_change.c` — X/Y-only park

The automatic tool change no longer drags the head down to the stored G30 Z:
`go_linear_home` already lifted Z and it stays there, like the job-start lift.
The stored G30 Z is usually near the surface and left no room to change the
bit (operator report, 2026-12-23).

## Patch files

Ready-to-apply diffs are kept in `patches/`:

```sh
git -C main/sdcard apply ../../patches/sdcard-stream-inject-rt.patch
git -C main/grbl apply ../../patches/grbl-naxis4.patch
git -C main/grbl apply ../../patches/grbl-report-injected-errors.patch
git -C main/grbl apply ../../patches/grbl-mc-arc-hook.patch
git -C main/grbl apply ../../patches/grbl-toolchange-park-xy.patch
git -C main/networking apply ../../patches/networking-ftpd-sd-mount.patch
```

or simply run `python3 scripts/patch_submodules.py` (idempotent).

Both submodule changes are also being prepared as forks + pull requests to the
upstream grblHAL repos.
