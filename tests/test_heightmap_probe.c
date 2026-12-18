/*
  host tests for the probe arithmetic - the part that put the tool in the board.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_probe.c -lm -o /tmp/hmprobe
    /tmp/hmprobe

  Two numbers with two jobs (docs/DESIGN_PROBE_SAFETY.md D2), and the guard that is the clamp:
    travel = HEIGHTMAP_PROBE_TRAVEL_MM  a REACH below the START
    depth  = HEIGHTMAP_PROBE_DEPTH_MM   a FLOOR below the run's MEASURED reference
    floor_mz  = hm_probe_floor(ref_mz, depth)
    target_mz = hm_probe_target_clamped(start_mz, travel, floor_mz) = max(start - travel, floor)

  The fixture is the board the mocks model (tests/test_heightmap_frames.c:29-31): machine Z of the
  work origin -90.958, travel 3.000, depth 0.200, so floor_mz = -91.158. Work Z -> machine is
  machine = work - 90.958.
*/
#include <math.h>
#include <stdio.h>

#include "heightmap_probe.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 1e-4f)

/* the firmware's numbers (main/heightmap_plugin.c) */
static const float TRAVEL = 3.0f, DEPTH = 0.2f;
/* the fixture: the machine Z of the work origin, and the latched reference touch (both -90.958) */
static const float Z0_MZ = -90.958f, REF_MZ = -90.958f;

int main (void)
{
    const float floor_mz = hm_probe_floor(REF_MZ, DEPTH);

    /* ---- P1: the floor is a helper, and the depth is a real number ------ */
    CHECK(NEAR(hm_probe_floor(-90.958f, 0.2f), -91.158f), "floor: ref -90.958 - depth 0.200 = %.3f",
          (double)hm_probe_floor(-90.958f, 0.2f));
    CHECK(NEAR(hm_probe_floor(-90.958f, 0.0f), -90.958f), "floor: a zero depth means the reference itself (%.4f)",
          (double)hm_probe_floor(-90.958f, 0.0f));
    CHECK(NEAR(hm_probe_floor(-80.958f, 0.2f), -81.158f), "floor: another setup -80.958 - 0.200 = %.3f (not a constant)",
          (double)hm_probe_floor(-80.958f, 0.2f));

    /* ---- P3: the window is 0 .. +6 mm above the surface (Z0) ------------ */
    float dz = 0;
    CHECK(hm_z_window_ok(5.0f, &dz) && NEAR(dz, 5.0f), "5 mm above the surface is allowed");
    CHECK(!hm_z_window_ok(-0.5f, NULL), "the window refuses a start %.3f mm below the surface (old bound, now refused)",
          (double)0.5f);
    CHECK(!hm_z_window_ok(-0.01f, NULL), "the window refuses a start %.3f mm below the surface", (double)0.01f);
    CHECK(hm_z_window_ok(0.0f, NULL) && hm_z_window_ok(0.001f, NULL),
          "the window allows a start at the surface (0.000) and 0.001 above it");
    CHECK(hm_z_window_ok(6.0f, NULL), "the window allows the top of the range (%.3f mm above)", (double)6.0f);
    CHECK(!hm_z_window_ok(6.01f, NULL) && !hm_z_window_ok(-2.0f, NULL) && !hm_z_window_ok(20.0f, NULL),
          "the window refuses 6.010 mm above, 2 mm below and 20 mm above (unchanged)");
    CHECK(NEAR(hm_probe_target_clamped(Z0_MZ - 0.5f - TRAVEL, TRAVEL, floor_mz), floor_mz),
          "defence in depth: a -0.5 mm start would still land on the floor (%.3f)", (double)floor_mz);

    /* the bug that stopped the run: surface must be work 0, not -offset */
    CHECK(!hm_z_window_ok(5.0f - 98.866f, NULL), "the old -offset guard value (%.1f) is refused", (double)(5.0f - 98.866f));

    /* ---- P2 + P4: the start-height table, and no target under the floor -- */
    {
        static const float start_work[5] = { 6.0f, 5.0f, 2.0f, 0.5f, 0.0f };
        float target[5], start_m[5], max_depth = 0.0f;
        int n = 0, below = 0, above = 0;
        float min_rel = 0.0f;

        for(int i = 0; i < 5; i++) {
            start_m[i] = start_work[i] + Z0_MZ;
            target[i] = hm_probe_target_clamped(start_m[i], TRAVEL, floor_mz);
        }

        CHECK(NEAR(target[0], -87.958f), "start +6.000: target %.3f is %.3f mm above the surface (no clamp)",
              (double)target[0], (double)(target[0] - REF_MZ));
        CHECK(NEAR(target[1], -88.958f), "start +5.000: target %.3f is %.3f mm above the surface (no clamp)",
              (double)target[1], (double)(target[1] - REF_MZ));
        CHECK(NEAR(target[2], floor_mz), "start +2.000: target %.3f is %.3f mm below the surface (was 1.000)",
              (double)target[2], (double)(REF_MZ - target[2]));
        CHECK(NEAR(target[3], floor_mz), "start +0.500: target %.3f is %.3f mm below the surface, clamped from %.3f",
              (double)target[3], (double)(REF_MZ - target[3]), (double)(start_m[3] - TRAVEL));
        CHECK(NEAR(target[4], floor_mz), "start +0.000: target %.3f is %.3f mm below the surface, clamped from %.3f",
              (double)target[4], (double)(REF_MZ - target[4]), (double)(start_m[4] - TRAVEL));

        /* a build that drops the clamp returns start - travel, which IS the bug */
        CHECK(!NEAR(target[2], start_m[2] - TRAVEL) && !NEAR(target[3], start_m[3] - TRAVEL)
              && !NEAR(target[4], start_m[4] - TRAVEL),
              "the clamp is what stops the misses: start - travel would be %.3f / %.3f / %.3f into the board",
              (double)(start_m[2] - TRAVEL), (double)(start_m[3] - TRAVEL), (double)(start_m[4] - TRAVEL));

        /* the sweep: every start the window allows, 25 of them in 0.25 mm steps */
        for(float w = 0.0f; w <= 6.0f + 1e-4f; w += 0.25f) {
            float sm = w + Z0_MZ;
            float t = hm_probe_target_clamped(sm, TRAVEL, floor_mz);

            n++;
            if(t < floor_mz - 1e-4f) below++;              // under the floor: the failure
            if(t > sm + 1e-4f) above++;                    // above the start: a probe climbs
            if(t - REF_MZ < min_rel) min_rel = t - REF_MZ;
            if(REF_MZ - t > max_depth) max_depth = REF_MZ - t;
        }
        CHECK(n == 25 && below == 0 && above == 0,
              "sweep: %d starts in 0.000..6.000 keep every target at or above the floor (min %.3f mm below the reference)",
              n, (double)min_rel);
        CHECK(NEAR(max_depth, DEPTH),
              "miss from the clearance: the 1.000 mm penetration of row 6 does not occur at any start (max depth %.3f)",
              (double)max_depth);
    }

    /* ---- P4: row 6's number, from the standard clearance ---------------- */
    {
        const float start = 2.0f + Z0_MZ;                  /* work +2 = surface + PCB_CLEARANCE_MM */
        const float target = hm_probe_target_clamped(start, TRAVEL, floor_mz);

        CHECK(NEAR(target, -91.158f), "miss from the clearance: target %.3f is %.3f mm below the surface, not %.3f",
              (double)target, (double)(REF_MZ - target), (double)(REF_MZ - (start - TRAVEL)));
    }

    /* ---- P6: the clamp fires, does not fire, and the retract is clamped - */
    {
        const float fires = hm_probe_target_clamped(floor_mz + TRAVEL - 1.0f, TRAVEL, floor_mz);   /* floor - 1 */
        const float legal = hm_probe_target_clamped(floor_mz + 0.5f + TRAVEL, TRAVEL, floor_mz);   /* floor + 0.5 */
        const float exact = hm_probe_target_clamped(floor_mz + TRAVEL, TRAVEL, floor_mz);          /* == floor */
        const float touch = -91.158f;
        const float lift  = touch + 2.0f;                          /* hm_move_up(+2) from the touch */
        const float clamped_lift = hm_probe_target_clamped(touch, 5.0f, floor_mz);   /* hm_move_up(-5) */

        CHECK(NEAR(fires, floor_mz), "guard: a target %.3f mm under the floor (%.3f) is clamped to %.3f",
              (double)1.0f, (double)(floor_mz - 1.0f), (double)fires);
        CHECK(NEAR(legal, -90.658f), "guard: a legitimate target %.3f mm above the floor (%.3f) is untouched",
              (double)0.5f, (double)legal);
        CHECK(NEAR(exact, floor_mz) && !NEAR(exact, floor_mz - 0.001f),
              "guard: a target exactly on the floor (%.3f) is left alone - no clamp to report", (double)exact);

        CHECK(NEAR(lift, -89.158f), "retract: a lift of +2.000 from the touch lands at %.3f (clearance above the surface)",
              (double)lift);
        CHECK(NEAR(clamped_lift, floor_mz),
              "retract: a negative lift (-5.000) is clamped to the floor (%.3f), not %.3f",
              (double)clamped_lift, (double)(touch - 5.0f));
    }

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
