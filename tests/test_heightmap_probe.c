/*
  host tests for the probe arithmetic - the part that put the tool in the board.
    cc -I main tests/test_heightmap_probe.c -lm -o /tmp/hmprobe && /tmp/hmprobe
*/
#include <stdio.h>
#include "heightmap_probe.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

int main (void)
{
    /* the real machine: Z0 was set at the surface, so offset_z = -98.866 */
    const float off = -98.866f, depth = 1.0f, retract = 2.0f;

    /* 1. the window: after Probe Z the head sits 5 mm up -> allowed */
    float dz = 0;
    CHECK(hm_z_window_ok(5.0f, &dz) && dz == 5.0f, "5 mm above the surface is allowed");
    CHECK(hm_z_window_ok(0.0f, NULL), "at the surface is allowed");
    CHECK(!hm_z_window_ok(20.0f, NULL), "20 mm above is refused");
    CHECK(!hm_z_window_ok(-2.0f, NULL), "2 mm below is refused");

    /* 2. clearance height, in machine Z: work +2 -> -96.866 (2 mm above the surface) */
    const float clr = hm_clearance_machine(off, retract);
    CHECK(fabsf(clr - (-96.866f)) < 0.01f, "clearance machine Z = %.3f", clr);
    CHECK(clr > off, "clearance is above the surface (machine Z grows upwards)");

    /* 3. probe target: 1 mm BELOW the surface -> -99.866, i.e. 3 mm below the clearance */
    const float tgt = hm_probe_target_machine(off, depth);
    CHECK(fabsf(tgt - (-99.866f)) < 0.01f, "probe target machine Z = %.3f", tgt);
    CHECK(tgt < off, "probe target is below the surface");
    CHECK(fabsf((clr - tgt) - 3.0f) < 0.01f, "descent = %.2f mm (bounded, not 25)", clr - tgt);

    /* 4. with no Z offset yet (Z0 never set) nothing may go below machine 0 by luck */
    const float off0 = 0.0f;
    CHECK(fabsf(hm_probe_target_machine(off0, depth) - (-1.0f)) < 0.001f,
          "offset 0 -> target -1.000 (1 mm below machine zero)");

    /* 5. the bug that stopped the run: surface must be work 0, not -offset */
    float bad_dz = 5.0f - (-off);              /* what the broken guard computed */
    CHECK(!hm_z_window_ok(bad_dz, NULL), "the old -offset guard value (%.1f) is refused", bad_dz);
    CHECK(hm_z_window_ok(5.0f, NULL), "the correct value (5.0) is allowed");

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
