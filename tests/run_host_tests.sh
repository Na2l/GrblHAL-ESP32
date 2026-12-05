#!/bin/sh
# Host tests: no board, no toolchain, just a C compiler.
#   tests/run_host_tests.sh
set -e
cd "$(dirname "$0")/.."
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_math.c main/heightmap_math.c -lm -o /tmp/hmtest
/tmp/hmtest
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_probe.c -lm -o /tmp/hmprobe
/tmp/hmprobe
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_live.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/hmlive
/tmp/hmlive
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_replay.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/hmreplay
/tmp/hmreplay
cc -std=c99 -Wall -Wextra -Werror -I main tests/test_job.c main/job.c -o /tmp/jobtest
/tmp/jobtest
