#!/usr/bin/env python3
"""Apply the local grblHAL submodule patches needed by the DLC32 MAX build.

Run after `git submodule update --init --recursive` (and after updating the
submodules) so the build keeps working:

    python3 scripts/patch_submodules.py

Patches:
1. main/grbl/config.h        -> N_AXIS 4 (the driver map exposes X/Y/Z/A)
2. main/networking/ftpd.c    -> do not mount the SD card from ftpd_init()
                                (race with the startup mount crashes the board)
3. main/sdcard/fs_fatfs.c    -> map 'a' to FA_WRITE|FA_OPEN_APPEND (the logger
                                needs append; it silently created nothing before)
4. main/grbl/protocol.c      -> report the status of commands injected through
                                grbl.enqueue_gcode() (otherwise a bad command
                                from the web console fails silently)
5. main/sdcard/fs_stream.c   -> export stream_inject_rt() so a byte from the web UI
                                can reach the handler a suspended file stream installs
                                (its await_toolchange_ack) - without it the UI cannot
                                release a tool change
6. main/grbl/motion_control.c -> mc_arc() segments go through the grbl.mc_line hook
                                so heightmap Z compensation sees every arc segment (R8)
7. main/grbl/tool_change.c   -> automatic tool change parks X/Y only and keeps Z at
                                the home lift; dragging the head down to the stored
                                G30 Z left no room to change the bit (2026-12-23)
"""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def patch(path, old, new, label):
    full = os.path.join(ROOT, path)
    try:
        with open(full, "r", encoding="utf-8", errors="surrogateescape") as fh:
            src = fh.read()
    except OSError as exc:
        print(f"  SKIP {label}: {exc}")
        return False
    if new in src:
        print(f"  OK   {label} (already applied)")
        return True
    if old not in src:
        print(f"  FAIL {label}: expected text not found in {path}")
        return False
    with open(full, "w", encoding="utf-8", errors="surrogateescape") as fh:
        fh.write(src.replace(old, new, 1))
    print(f"  PATCHED {label}")
    return True


def main():
    ok = True
    print("Patching grblHAL submodules:")
    ok &= patch(
        "main/grbl/config.h",
        "#ifndef N_AXIS\n#define N_AXIS 3 // Number of axes\n#endif",
        "#ifndef N_AXIS\n#define N_AXIS 4 // Number of axes (MKS DLC32 MAX: X, Y, Z + A)\n#endif",
        "main/grbl config.h N_AXIS=4",
    )
    ok &= patch(
        "main/networking/ftpd.c",
        '#if FS_ENABLE & FS_SDCARD\n        sdcard_getfs(); // try to mount SD card\n#endif',
        '#if FS_ENABLE & FS_SDCARD\n'
        '        // Do NOT mount the SD card here: ftpd_init() can be called from the\n'
        '        // WiFi/IP event context while the SD startup mount is still pending,\n'
        '        // and a concurrent f_mount()/diskio registration crashes.\n'
        '        // The SD card is mounted by sdcard_auto_mount() at startup, by $FM,\n'
        '        // or when the card is detected; FTP picks mounts up via vfs.on_mount.\n'
        '#endif',
        "main/networking ftpd.c SD mount race",
    )
    ok &= patch(
        "main/sdcard/fs_stream.c",
        "FLASHMEM status_code_t stream_file (sys_state_t state, char *fname)",
        "// Deliver a realtime byte the way an input character arrives. While a file is\n"
        "// streaming the original stream's handler is the one that matters - the tool change\n"
        "// suspension installs await_toolchange_ack there, and hal.stream is the file stream,\n"
        "// whose handler would drop it. Without this an HTTP client cannot release a tool change.\n"
        "FLASHMEM bool stream_inject_rt (uint8_t c)\n"
        "{\n"
        "    io_stream_t *stream = stream_is_file() ? &active_stream : &hal.stream;\n"
        "\n"
        "    return stream->enqueue_rt_command ? stream->enqueue_rt_command(c)\n"
        "                                      : protocol_enqueue_realtime_command(c);\n"
        "}\n"
        "\n"
        "FLASHMEM status_code_t stream_file (sys_state_t state, char *fname)",
        "fs_stream: realtime byte injection")

    ok &= patch(
        "main/sdcard/fs_stream.h",
        "stream_job_t *stream_get_job_info (void);\nstatus_code_t stream_file (sys_state_t state, char *fname);",
        "stream_job_t *stream_get_job_info (void);\nstatus_code_t stream_file (sys_state_t state, char *fname);\nbool stream_inject_rt (uint8_t c);",
        "fs_stream: declaration")

    ok &= patch(
        "main/grbl/protocol.c",
        "            else // Parse and execute g-code block.\n"
        "                gc_execute_block(xcommand);",
        "            else if((gc_state.last_error = gc_execute_block(xcommand)) != Status_OK)\n"
        "                grbl.report.status_message(gc_state.last_error); // report to the calling stream",
        "main/grbl protocol.c report injected command errors",
    )
    ok &= patch(
        "main/sdcard/fs_fatfs.c",
        "            if (*mode == 'r')\n"
        "                flags |= FA_READ;\n"
        "            else if (*mode == 'w')\n"
        "                flags |= FA_WRITE | FA_CREATE_ALWAYS;",
        "            if (*mode == 'r')\n"
        "                flags |= FA_READ;\n"
        "            else if (*mode == 'w')\n"
        "                flags |= FA_WRITE | FA_CREATE_ALWAYS;\n"
        "            else if (*mode == 'a')\n"
        "                flags |= FA_WRITE | FA_OPEN_APPEND;     // append, create if missing",
        "main/sdcard fs_fatfs append mode",
    )
    ok &= patch(
        "main/grbl/motion_control.c",
        "            // Bail mid-circle on system abort. Runtime command check already performed by mc_line.\n"
        "            if((status = mc_line(position, pl_data)) != Status_Handled)\n"
        "                return status;\n"
        "        }\n"
        "    }\n"
        "\n"
        "    // Ensure last segment arrives at target location.\n"
        "    return mc_line(target, pl_data);",
        "            // Bail mid-circle on system abort. Runtime command check already performed by mc_line.\n"
        "            // Through the grbl.mc_line hook so the Z compensation sees every arc segment (R8).\n"
        "            if((status = grbl.mc_line(position, pl_data)) != Status_Handled)\n"
        "                return status;\n"
        "        }\n"
        "    }\n"
        "\n"
        "    // Ensure last segment arrives at target location. Through the hook, as above (R8).\n"
        "    return grbl.mc_line(target, pl_data);",
        "main/grbl motion_control.c arc through mc_line hook",
    )
    ok &= patch(
        "main/grbl/tool_change.c",
        "        if(target.values[plane.axis_linear] != change_position.values[plane.axis_linear]) {\n"
        "\n"
        "            target.values[plane.axis_linear] = change_position.values[plane.axis_linear];\n"
        "            if(!mc_line(target.values, &plan_data))\n"
        "                return Status_Reset;\n"
        "        }",
        "        /* X/Y park only: go_linear_home above already lifted Z to the home position and\n"
        "           it STAYS there, exactly like the job-start lift (phasePrepare / bit.lift). The\n"
        "           stored G30 Z is usually near the surface; dragging the head down to it leaves\n"
        "           no room to change the bit (operator report, 2026-12-23). */",
        "main/grbl tool_change.c X/Y-only park",
    )
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
