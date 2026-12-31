#!/bin/sh
# Host tests: no board, no toolchain, just a C compiler.
#   tests/run_host_tests.sh
set -e
cd "$(dirname "$0")/.."
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_math.c main/heightmap_math.c -lm -o /tmp/hmtest
/tmp/hmtest
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_probe.c -lm -o /tmp/hmprobe
/tmp/hmprobe
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_frames.c -lm -o /tmp/hmframes
/tmp/hmframes
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_lg_ring.c main/lg_ring.c -o /tmp/lgring
/tmp/lgring
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_lg_cfg.c main/lg_cfg.c -o /tmp/lgcfg
/tmp/lgcfg
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_lg_gate.c main/lg_cfg.c main/lg_ring.c -o /tmp/lggate
/tmp/lggate
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_lg_record.c main/lg_record.c -o /tmp/lgrec
/tmp/lgrec

# LOG_MAX_LEVEL as a number (plan L14): one TU, three compiles, marker strings counted.
# Design §7: info/debug compile to nothing at 2 and at 0; err/warn always remain.
cc -std=c99 -Wall -Wextra -Werror -I main -DLOG_MAX_LEVEL=4 -c tests/test_lg_maxlevel.c -o /tmp/lg4.o
cc -std=c99 -Wall -Wextra -Werror -I main -DLOG_MAX_LEVEL=2 -c tests/test_lg_maxlevel.c -o /tmp/lg2.o
cc -std=c99 -Wall -Wextra -Werror -I main -DLOG_MAX_LEVEL=0 -c tests/test_lg_maxlevel.c -o /tmp/lg0.o
m4=$(strings -a /tmp/lg4.o | grep -c LGMARK)
m2=$(strings -a /tmp/lg2.o | grep -c LGMARK)
m0=$(strings -a /tmp/lg0.o | grep -c LGMARK)
r4=$(size -A /tmp/lg4.o | awk '/\.rodata/ {print $2}')
r2=$(size -A /tmp/lg2.o | awk '/\.rodata/ {print $2}')
r0=$(size -A /tmp/lg0.o | awk '/\.rodata/ {print $2}')
echo "PASS  LOG_MAX_LEVEL: marker strings 4/$m4 2/$m2 0/$m0, .rodata $r4/$r2/$r0 B (expect 4, 2, 2 and r0=r2<r4)"
[ "$m4" -eq 4 ] && [ "$m2" -eq 2 ] && [ "$m0" -eq 2 ] && [ "$r0" -le "$r2" ] && [ "$r2" -lt "$r4" ]
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_live.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/hmlive
/tmp/hmlive
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_hm_gcode.c main/hm_gcode.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/hmgcode
/tmp/hmgcode
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_serpentine.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/hmserp
/tmp/hmserp
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_replay.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/hmreplay
/tmp/hmreplay
# Phase B seams (card pb): geometry-checked resume (R6) + counted fail-open skips (R7).
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_rb_resume.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/rbresume
/tmp/rbresume
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_rb_comp.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/rbcomp
/tmp/rbcomp
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_ui_seq.c main/ui_seq_plan.c -lm -o /tmp/uiseq

# The tool-change flow spans the page and the plugin: source invariants, no board needed.
sh tests/test_toolchange_flow.sh

/tmp/uiseq

cc -std=c99 -Wall -Wextra -Werror -I main tests/test_job.c main/job.c -o /tmp/jobtest
/tmp/jobtest

# Source guards (not tests): the call sites and single definitions no host test can see.
tests/test_source_invariants.sh
