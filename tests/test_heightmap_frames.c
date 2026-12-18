/*
  host tests for the two frame conversions every heightmap move is built from.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_frames.c -lm -o /tmp/hmframes
    /tmp/hmframes

  heightmap_plugin.c cannot be compiled on the host (grbl, FreeRTOS, the planner), so the
  arithmetic it uses to build a machine target was moved into main/heightmap_probe.h as
  hm_machine_now() / hm_work_to_machine(). The composition below is the one
  hm_move_to() does, in the same order: take the CURRENT MACHINE position, then convert each
  requested axis from WORK exactly once.

  The numbers are the board's: it homes at the max end, so machine coordinates are negative
  and machine = work + offset. The offset is deliberately non-zero on all three axes - with
  offset 0 every frame bug hides.
*/
#include <math.h>
#include <stdio.h>

#include "heightmap_probe.h"

#define AXES 3

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

/* steps/mm and work offsets of the mock board (scripts/lib/mock-controller.mjs:155-157) */
static const float SPM[AXES] = { 796.79f, 798.45f, 641.03f };
static const float WCO[AXES] = { -215.0f, -120.0f, -90.958f };

static int32_t pos[AXES];                       // sys.position, in steps

static void machine_at (float x, float y, float z)
{
    pos[0] = (int32_t)lroundf(x * SPM[0]);
    pos[1] = (int32_t)lroundf(y * SPM[1]);
    pos[2] = (int32_t)lroundf(z * SPM[2]);
}

/* hm_move_to(): keep = NAN, everything else is a WORK coordinate converted once */
static void move_to (float *target, float x, float y, float z)
{
    hm_machine_now(target, pos, SPM, AXES);
    if(!isnan(x))
        target[0] = hm_work_to_machine(x, WCO[0]);
    if(!isnan(y))
        target[1] = hm_work_to_machine(y, WCO[1]);
    if(!isnan(z))
        target[2] = hm_work_to_machine(z, WCO[2]);
}

int main (void)
{
    float t[AXES] = { 0 };

    /* work (0,0,0) here: the head sits exactly on the work origin */
    machine_at(-215.0f, -120.0f, -90.958f);

    /* 1. keep everything - this is the traverse's "X/Y only, do not move Z". The row-8 bug
          was target = machine_position + offset, i.e. one whole offset below the board. */
    move_to(t, NAN, NAN, NAN);
    CHECK(fabsf(t[2] - (-90.958f)) < 1e-3,
          "keep: machine Z %.4f stays %.4f with offset %.4f (not %.4f)",
          (double)(-90.958f), (double)t[2], (double)WCO[2], (double)(-90.958f + WCO[2]));

    /* 2. the kept X/Y are untouched too - the offset belongs to the WORK argument only */
    CHECK(fabsf(t[0] - (-215.0f)) < 1e-3 && fabsf(t[1] - (-120.0f)) < 1e-3,
          "keep: X and Y unchanged at %.4f, %.4f", (double)t[0], (double)t[1]);

    /* 3. X only: work 10 -> machine -205, the offset applied ONCE */
    move_to(t, 10.0f, NAN, NAN);
    CHECK(fabsf(t[0] - (-205.0f)) < 1e-3,
          "X only: work %.4f -> machine %.4f (offset %.1f applied once, not %.4f)",
          (double)10.0f, (double)t[0], (double)WCO[0], (double)(10.0f + 2.0f * WCO[0]));
    CHECK(fabsf(t[1] - (-120.0f)) < 1e-3 && fabsf(t[2] - (-90.958f)) < 1e-3,
          "X only: Y and Z unchanged at %.4f, %.4f", (double)t[1], (double)t[2]);

    /* 4. Y only */
    move_to(t, NAN, 40.0f, NAN);
    CHECK(fabsf(t[1] - (-80.0f)) < 1e-3,
          "Y only: work %.4f -> machine %.4f (offset %.1f applied once, not %.4f)",
          (double)40.0f, (double)t[1], (double)WCO[1], (double)(40.0f + 2.0f * WCO[1]));

    /* 5. Z only: a work depth of -2.5 below the surface */
    move_to(t, NAN, NAN, -2.5f);
    CHECK(fabsf(t[2] - (-93.458f)) < 1e-3,
          "Z only: work %.4f -> machine %.4f (offset %.3f applied once, not %.4f)",
          (double)-2.5f, (double)t[2], (double)WCO[2], (double)(-2.5f + 2.0f * WCO[2]));

    /* 6. X+Y together, Z kept - the grid traverse to a point */
    move_to(t, 10.0f, 40.0f, NAN);
    CHECK(fabsf(t[0] - (-205.0f)) < 1e-3 && fabsf(t[1] - (-80.0f)) < 1e-3 &&
          fabsf(t[2] - (-90.958f)) < 1e-3,
          "X+Y: work (%.4f, %.4f) -> machine (%.4f, %.4f), Z kept %.4f",
          (double)10.0f, (double)40.0f, (double)t[0], (double)t[1], (double)t[2]);

    /* 7. the conversion itself: work 0 becomes the offset, never twice the offset */
    {
        float m = hm_work_to_machine(0.0f, 100.0f);
        CHECK(fabsf(m - 100.0f) < 1e-3,
              "work %.4f with offset %.4f -> machine %.4f, not %.4f",
              (double)0.0f, (double)100.0f, (double)m, (double)200.0f);
    }

    /* 8. the PROBE target - the array hm_probe_z() hands to mc_probe_cycle() ---------------
          Row 9: every axis comes from the CURRENT MACHINE position and only Z is replaced, so X
          and Y in the target equal the machine X/Y and the core's axis mask carries the Z bit
          alone. The old code built it from the parser cache and added the offset to EVERY axis,
          which with these numbers makes X -430 and drags the head sideways. */
    machine_at(-215.0f, -120.0f, -90.958f);
    hm_probe_target(t, pos, SPM, AXES, 3.0f, -91.158f);
    CHECK(fabsf(t[0] - (-215.0f)) < 1e-3,
          "probe target: X %.4f == machine X (offset %.1f added 0 times, not %.4f)",
          (double)t[0], (double)WCO[0], (double)(-215.0f + WCO[0]));
    CHECK(fabsf(t[1] - (-120.0f)) < 1e-3,
          "probe target: Y %.4f == machine Y (offset %.1f added 0 times, not %.4f)",
          (double)t[1], (double)WCO[1], (double)(-120.0f + WCO[1]));
    CHECK(fabsf(t[2] - (-91.158f)) < 1e-3,
          "probe target: Z %.4f from start %.4f - travel %.3f clamped to the floor (not %.4f)",
          (double)t[2], (double)(-90.958f), (double)3.0f, (double)(-90.958f - 3.0f));
    CHECK(fabsf(t[0] - (-215.0f)) < 1e-3 && fabsf(t[1] - (-120.0f)) < 1e-3 && t[2] < -90.958f,
          "probe target: the array the plugin passes to mc_probe_cycle has Z as its only changed axis");

    /* and the reach is left alone when it is above the floor: a probe from work +6 never climbs */
    machine_at(-215.0f, -120.0f, -84.958f);                 /* work Z +6, the top of the window */
    hm_probe_target(t, pos, SPM, AXES, 3.0f, -91.158f);
    CHECK(fabsf(t[2] - (-87.958f)) < 1e-3,
          "probe target: from work +6 the target is %.4f = start - travel (the reach, no clamp)",
          (double)t[2]);

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
