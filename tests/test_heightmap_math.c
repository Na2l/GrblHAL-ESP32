/*
  test_heightmap_math.c - host tests for the bilinear interpolation and the Z
  offset used to compensate a probed surface. No grbl, no hardware:

    cc -I main tests/test_heightmap_math.c main/heightmap_math.c -lm -o /tmp/hmtest && /tmp/hmtest
*/
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "heightmap_math.h"

static int failures = 0;

#define CHECK(cond, msg, ...) do { \
    if(!(cond)) { \
        printf("FAIL  " msg "\n", ##__VA_ARGS__); \
        failures++; \
    } else { \
        printf("PASS  " msg "\n", ##__VA_ARGS__); \
    } \
} while(0)

#define NEAR(a, b) (fabsf((a) - (b)) < 1e-4f)

int main (void)
{
    /* machine-level mirror (heightmap.c hm_mirror_x, default OFF): an involution about
       the grid centre, so a mirrored lookup and a mirrored map agree. */
    {
        float m0 = hm_mirror_x(12.5f, 0.0f, 5.0f, 6);
        CHECK(NEAR(m0, 25.0f - 12.5f), "mirror: x -> centre - x");
        CHECK(NEAR(hm_mirror_x(m0, 0.0f, 5.0f, 6), 12.5f), "mirror: involution");
        CHECK(NEAR(hm_mirror_x(0.0f, 0.0f, 5.0f, 6), 25.0f), "mirror: origin -> far edge");
        CHECK(NEAR(hm_mirror_x(7.0f, 0.0f, 0.0f, 6), 7.0f), "mirror: degenerate dx leaves x");
    }
    /* 3x3 grid, 10 mm spacing, all at machine Z = 10 (flat board). */
    float flat[9];
    for(int i = 0; i < 9; i++) flat[i] = 10.0f;

    float z = 0.0f, off = 0.0f;

    CHECK(hm_interp(3, 3, 0, 0, 10, 10, flat, 0, 0, &z) && NEAR(z, 10.0f), "flat: origin -> 10");
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, flat, 10, 10, &z) && NEAR(z, 10.0f), "flat: middle -> 10");
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, flat, 5, 5, &z) && NEAR(z, 10.0f), "flat: between points -> 10");

    /* Tilted in X only: z = 10 + x/2  ->  at x=30, z=25. */
    float tilt[9];
    for(int ix = 0; ix < 3; ix++)
        for(int iy = 0; iy < 3; iy++)
            tilt[ix * 3 + iy] = 10.0f + (float)ix * 5.0f;
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, tilt, 0, 0, &z) && NEAR(z, 10.0f), "tilt: x=0 -> 10");
    /* x=30 is one cell past the last probed point (20 mm): the edge value is HELD. */
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, tilt, 30, 0, &z) && NEAR(z, 20.0f), "tilt: x=30 -> 20 (edge held)");
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, tilt, 15, 0, &z) && NEAR(z, 17.5f), "tilt: x=15 -> 17.5 (halfway 15..20)");

    /* Bilinear at the centre of a cell: average of the four corners. */
    float mix[9] = { 0, 0, 0,
                     0, 0, 0,
                     0, 0, 0 };
    mix[0] = 0; mix[3] = 10; mix[1] = 20; mix[4] = 30;   /* cell [0..1][0..1] */
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, mix, 5, 5, &z) && NEAR(z, 15.0f), "bilinear: cell centre -> 15");

    /* Outside the probed square the edge value is HELD (Klipper: constrain(t, 0, 1)),
       never an extrapolated slope: a dome map drops steeply at its edges, and continuing
       that slope commands depths nobody measured. */
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, tilt, 25, 0, &z) && NEAR(z, 20.0f),
          "edge: 5 mm past the last point -> 20 (held, not 22.5)");
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, tilt, -5, 0, &z) && NEAR(z, 10.0f),
          "edge: 5 mm before the first point -> 10 (held, not 7.5)");
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, tilt, 999, -999, &z) && NEAR(z, 20.0f),
          "edge: far outside -> 20, never unbounded");
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, flat, 999, -999, &z) && NEAR(z, 10.0f),
          "edge: a flat board stays flat far outside -> 10");
    CHECK(hm_interp(3, 3, 0, 0, 10, 10, tilt, 20, 0, &z) && NEAR(z, 20.0f),
          "extrap: the last probed point is exact -> 20");

    /* Invalid input. */
    CHECK(!hm_interp(3, 3, 0, 0, 10, 10, flat, NAN, 0, &z), "reject NaN X");
    CHECK(!hm_interp(3, 3, 0, 0, 10, 10, NULL, 0, 0, &z), "reject NULL grid");
    CHECK(!hm_interp(1, 1, 0, 0, 10, 10, flat, 0, 0, &z), "reject n < 2");
    CHECK(!hm_interp(3, 3, 0, 0, 0, 10, flat, 0, 0, &z), "reject zero spacing");

    /* Offset: surface(machine Z) - wco. A board 0.4 mm higher than the zero point. */
    CHECK(hm_offset(10.4f, 10.0f, &off) && NEAR(off, 0.4f), "offset: 0.4 mm above zero");
    CHECK(hm_offset(10.0f, 10.0f, &off) && NEAR(off, 0.0f), "offset: at zero");
    CHECK(hm_offset(9.2f, 10.0f, &off) && NEAR(off, -0.8f), "offset: below zero");
    CHECK(!hm_offset(NAN, 10.0f, &off), "offset: reject NaN surface");
    CHECK(!hm_offset(10.0f, NAN, &off), "offset: reject NaN wco");

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "OK", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
