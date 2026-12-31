#!/bin/sh
# Tool-change flow (docs/TOOLCHANGE_FLOW.md) - the parts no host test can reach.
#
#   tests/test_toolchange_flow.sh
#
# The flow spans the page and the plugin: the page decides when a job may start and tells the
# controller which tool is fitted, the plugin decides whether a Z-zero keeps the heightmap.
# Neither side is host-compilable, so these are source invariants - each one is a fact that
# broke (or did not exist) before this change. Exit 0 = the flow is intact.
set -u
cd "$(dirname "$0")/.." || exit 1

ok=0
failed=0

g () { if [ "$2" -eq 0 ]; then ok=$((ok+1)); printf 'FLOW ok    %s\n' "$1"; else failed=$((failed+1)); printf 'FLOW FAIL  %s\n' "$1"; fi; }
has () { grep -qF -- "$2" "$1"; g "$3" $?; }
hasnt () { if grep -qF -- "$2" "$1"; then g "$3" 1; else g "$3" 0; fi; }
count () { grep -cF -- "$2" "$1"; }

# ---- 1. M61 takes Q, not T, in grblHAL (gcode.c: "if(!gc_block.words.q) ... missing") -------
cnt=$(count main/index.html "M61 Q")
[ "$cnt" -ge 1 ]; g "the page sends M61 Q<n> (grblHAL's syntax for a tool set)" $?
cnt=$(count main/index.html "M61 T")
[ "$cnt" -eq 0 ]; g "no M61 T<n> is left in the page (it is silently ignored)" $?

# ---- 2. the probe is the gate: no zero for this tool, no job ----------------------------------
has main/index.html 'WIZ.probed = true;'          "a successful probe records that Z0 exists" $?
# the gated expression, not just the word: the same string also drives the tooltip
has main/index.html "\${busy || !WIZ.probed ? 'disabled' : ''}" "the Start button's disabled expression is gated on the probe" $?
has main/index.html 'if (!WIZ.probed)'            "jobStartClick refuses without a probe" $?
has main/index.html 'WIZ.probed = false;'         "a new bit clears the latch" $?

# ---- 3. the lift goes to home, not 5 mm: 5 mm clears the work, not the collet ---------------
has main/index.html "G90 G53 G0 Z"                "the change-bit lift is a machine-coordinate move to home" $?
hasnt main/index.html "Lift Z 5 mm"               "the 5 mm lift button is gone" $?
hasnt main/index.html "Z is lifted 5 mm first"    "the text no longer promises 5 mm as room to change a bit" $?

# ---- 4. the page says what the operator must do with the clip --------------------------------
has main/index.html 'clip the probe lead to the new bit' "the phase page tells the operator to re-clip" $?
has main/index.html 'id="phaseprobe"'                    "the probe input state is shown on the phase page" $?

# ---- 5. a multi-tool file is called out, not run blindly -------------------------------------
has main/index.html 'fileToolChanges'                    "the page counts the tool changes in the file" $?
has main/index.html 'asks for a new tool'                "a file with more than one M6 is warned about" $?

# ---- 6. no stale line count from another file ------------------------------------------------
has main/ui.c 'ui_job_last_file'                         "the idle job answer names the file its line count belongs to" $?

# ---- 7. EVERY work-zero change invalidates the map (operator, 2026-12-30: no tool-change exception)
has main/heightmap_plugin.c 'map invalidated (work zero changed)' "a work-zero change invalidates the map, and says so" $?
! grep -qF 'hm_map_keep_next = true;' main/heightmap_plugin.c; g "no tool-change exception: nothing arms a kept map" $?
has main/heightmap_plugin.c 'heightmap_reset();'         "every other zeroing still invalidates the map" $?

# ---- 7b. NEVER compensate twice (garage-door3, 2026-12-30): the live hook adds nothing while a
#      compensated copy streams, decided from the FILE (its HMCOMP header) on every move - no flag
has main/heightmap_plugin.c 'if(hm_precomp_stream())'                 "the live hook checks the streaming file on every move" $?
has main/heightmap_plugin.c 'hal.stream.file == hm_precomp_handle'    "the mark is valid only while THAT file streams" $?
has main/heightmap_plugin.c 'grbl.on_file_open = hm_file_open;'       "every opened stream is classified by its first line" $?
hasnt main/heightmap_plugin.c 'if(heightmap_comp_precompensated())'   "the old timing flag no longer gates the hook" $?

# ---- 8. the feed ceiling is on the command line, where the clamp sees it ---------------------
has platformio.ini 'DMAX_FEED_RATE_OVERRIDE=300'         "the override ceiling is a build define planner.c/protocol.c can see" $?
hasnt main/my_machine.h 'MAX_FEED_RATE_OVERRIDE'         "and it is not left in a header those files never include" $?

printf '\n%s (%d failure%s)\n' "$([ $failed -eq 0 ] && echo OK || echo FAILED)" $failed "$([ $failed -eq 1 ] && echo '' || echo s)"
[ $failed -eq 0 ]
