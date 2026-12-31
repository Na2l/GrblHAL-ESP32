/*
  Host test for the Phase B resume seam (card pb, requirement R6): resume must not
  mix geometries.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_rb_resume.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/rbresume
    /tmp/rbresume

  The seam under test (tests/plan/RB_plan.md, section R6 - the developer, card tb,
  implements exactly these in main/heightmap.h + main/heightmap.c):

    typedef enum { Heightmap_Resume_Ok, Heightmap_Resume_NoMap,
                   Heightmap_Resume_Geometry } heightmap_resume_result_t;

    bool heightmap_geometry_matches (const heightmap_t *hm, float x0, float y0,
                                     float dx, float dy);
    heightmap_resume_result_t heightmap_resume_begin_ex (float x0, float y0,
                                                         float dx, float dy);

  PINNED behaviour (RB_plan.md R6): a resume REFUSES a geometry that differs from the
  stored map's (Heightmap_Resume_Geometry, state and points untouched); it never
  rewrites the stored geometry and never lets a run traverse the stored points at
  new coordinates. A geometry within HEIGHTMAP_RESUME_TOL_MM (1e-3 mm) per value is
  the same geometry and resumes.

  This file deliberately references the seam WITHOUT declaring it: on the current
  tree it must fail to COMPILE with missing-symbol errors (implicit declaration /
  undeclared identifier naming the seam) - that is the expected pre-fix failure, a
  missing-symbol failure of the E0432/E0433 class, never a type error or a crash.
  Once the seam exists it compiles and the assertions below must pass.
*/
#include <math.h>
#include <stdio.h>

#include "heightmap.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

/* A partial 3x3 run on a known plane, geometry A: x0=10, y0=20, dx=dy=5,
   z = -90 + 0.5*ix - 0.25*iy, five points probed (ix-major), then the run failed:
   state Invalid, the five points kept. This is exactly the state a resume starts from. */
static void seed_partial_map (void)
{
    heightmap_init();
    if(!heightmap_begin(3, 10.0f, 20.0f, 5.0f, 5.0f)) {
        printf("FATAL  heightmap_begin rejected the seed map\n");
        fails++;
        return;
    }
    heightmap_add_point(0, 0, -90.00f);
    heightmap_add_point(0, 1, -90.25f);
    heightmap_add_point(0, 2, -90.50f);
    heightmap_add_point(1, 0, -89.50f);
    heightmap_add_point(1, 1, -89.75f);
    heightmap_fail();                    // the run stopped: Invalid, points kept
}

/* (a) resume with IDENTICAL geometry is allowed, and the resumed map interpolates. */
static void case_identical_geometry (void)
{
    seed_partial_map();
    CHECK(heightmap_get_state() == Heightmap_Invalid,
          "A: the failed run left the map Invalid with its points");

    CHECK(heightmap_resume_begin_ex(10.0f, 20.0f, 5.0f, 5.0f) == Heightmap_Resume_Ok,
          "A: resume with the SAME geometry is allowed");
    CHECK(heightmap_get_state() == Heightmap_Probing,
          "A: an allowed resume re-opens the run (state Probing)");

    const heightmap_t *hm = heightmap_get_live();
    CHECK(hm != NULL && hm->count == 5 && hm->n == 3 &&
          hm->x0 == 10.0f && hm->y0 == 20.0f && hm->dx == 5.0f && hm->dy == 5.0f,
          "A: the stored geometry (10/20/5/5) and the five measured points survive the resume");

    /* finish the grid on the SAME area: the resumed run probes the remaining points */
    heightmap_add_point(1, 2, -90.00f);
    heightmap_add_point(2, 0, -89.00f);
    heightmap_add_point(2, 1, -89.25f);
    heightmap_add_point(2, 2, -89.50f);
    CHECK(heightmap_complete(), "A: the resumed run completes");

    /* (c) the resumed map interpolates as bilinear - on this plane the bilinear value
           is the exact plane value at every point, known by hand:
           offset(x,y) = surface(x,y) - ref_z, ref_z = z[1][1] = -89.75. */
    float off = 12345.0f;
    CHECK(heightmap_offset(10.0f, 20.0f, -90.0f, &off) && fabsf(off - (-0.25f)) < 1e-4f,
          "A: offset at the near probed corner (10,20) = -0.250 (got %.4f)", (double)off);
    CHECK(heightmap_offset(15.0f, 25.0f, -90.0f, &off) && fabsf(off) < 1e-4f,
          "A: offset at the centre (15,25) = 0.000 (got %.4f)", (double)off);
    CHECK(heightmap_offset(12.5f, 22.5f, -90.0f, &off) && fabsf(off - (-0.125f)) < 1e-4f,
          "A: offset at a cell midpoint (12.5,22.5) = -0.125 (got %.4f)", (double)off);
    CHECK(heightmap_offset(20.0f, 30.0f, -90.0f, &off) && fabsf(off - 0.25f) < 1e-4f,
          "A: offset at the far probed corner (20,30) = +0.250 (got %.4f)", (double)off);
}

/* (b) resume with a DIFFERENT geometry is refused - and the refusal changes nothing. */
static void case_changed_geometry (void)
{
    const struct { float x0, y0, dx, dy; const char *what; } diffs[] = {
        { 30.0f, 20.0f,  5.0f,  5.0f, "x0" },
        { 10.0f, 40.0f,  5.0f,  5.0f, "y0" },
        { 10.0f, 20.0f,  6.0f,  5.0f, "dx" },
        { 10.0f, 20.0f,  5.0f,  4.0f, "dy" },
    };
    const unsigned n = sizeof(diffs) / sizeof(diffs[0]);

    for(unsigned i = 0; i < n; i++) {
        seed_partial_map();
        CHECK(heightmap_resume_begin_ex(diffs[i].x0, diffs[i].y0, diffs[i].dx, diffs[i].dy)
                  == Heightmap_Resume_Geometry,
              "B: resume with a different %s refuses (Heightmap_Resume_Geometry)", diffs[i].what);
        CHECK(heightmap_get_state() == Heightmap_Invalid,
              "B: the %s refusal leaves the state untouched (Invalid, never Probing)", diffs[i].what);
        const heightmap_t *hm = heightmap_get_live();
        CHECK(hm != NULL && hm->count == 5 && hm->x0 == 10.0f && hm->y0 == 20.0f,
              "B: the %s refusal keeps every stored point and the stored geometry", diffs[i].what);
    }

    /* the tolerance: within HEIGHTMAP_RESUME_TOL_MM (1e-3 mm) it IS the stored geometry */
    seed_partial_map();
    const heightmap_t *hm = heightmap_get_live();
    CHECK(heightmap_geometry_matches(hm, 10.0f, 20.0f, 5.0f, 5.0f),
          "B: the exact stored geometry matches");
    CHECK(heightmap_geometry_matches(hm, 10.0005f, 20.0f, 5.0f, 5.0f),
          "B: a 0.5 um difference is within the 1e-3 mm tolerance - same geometry");
    CHECK(!heightmap_geometry_matches(hm, 10.002f, 20.0f, 5.0f, 5.0f),
          "B: a 2 um difference is outside the tolerance - refused");
    CHECK(!heightmap_geometry_matches(NULL, 0.0f, 0.0f, 1.0f, 1.0f),
          "B: no map, no match");

    /* the tolerance holds through the seam itself */
    seed_partial_map();
    CHECK(heightmap_resume_begin_ex(10.0005f, 20.0f, 5.0f, 5.0f) == Heightmap_Resume_Ok,
          "B: a within-tolerance geometry resumes");
    CHECK(heightmap_get_state() == Heightmap_Probing,
          "B: the within-tolerance resume re-opens the run");
}

/* nothing stored (or nothing measured yet): there is nothing to resume. */
static void case_no_map (void)
{
    heightmap_init();
    CHECK(heightmap_resume_begin_ex(10.0f, 20.0f, 5.0f, 5.0f) == Heightmap_Resume_NoMap,
          "C: with no map at all there is nothing to resume");
    CHECK(heightmap_get_state() == Heightmap_Empty,
          "C: the NoMap answer leaves the module Empty");

    heightmap_begin(3, 10.0f, 20.0f, 5.0f, 5.0f);     // a fresh run, no points yet
    CHECK(heightmap_resume_begin_ex(10.0f, 20.0f, 5.0f, 5.0f) == Heightmap_Resume_NoMap,
          "C: a run with no measured points yet cannot be resumed");
}

int main (void)
{
    case_identical_geometry();
    case_changed_geometry();
    case_no_map();

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}