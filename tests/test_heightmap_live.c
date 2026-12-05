/*
  host tests for the live map the web UI paints while the probe walks the grid.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_live.c main/heightmap.c -lm -o /tmp/hmlive
    /tmp/hmlive
*/
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "heightmap.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

int main (void)
{
    char buf[1024];
    const heightmap_t *hm;
    float off = 0.0f;
    size_t n;

    heightmap_init();

    /* 1. no map at all: nothing to report */
    CHECK(heightmap_get() == NULL, "empty: no complete map");
    CHECK(heightmap_get_live() == NULL, "empty: nothing to report either");

    /* 2. probing: the live view exists, compensation stays fail-closed */
    CHECK(heightmap_begin(3, -10.0f, -10.0f, 10.0f, 10.0f), "begin a 3x3 grid");
    hm = heightmap_get_live();
    CHECK(hm != NULL && hm->n == 3 && hm->count == 0,
          "probing: live map exists (n=%u, count=%u)",
          hm ? (unsigned)hm->n : 0u, hm ? (unsigned)hm->count : 0u);
    CHECK(heightmap_get() == NULL, "probing: heightmap_get() refuses a partial map");
    CHECK(!heightmap_offset(0.0f, 0.0f, -2.5f, &off), "probing: no compensation from a partial map");

    /* 3. two points probed so far (the probe walks the grid ix-major) */
    heightmap_add_point(0, 0, -2.500f);
    heightmap_add_point(0, 1, -2.400f);
    CHECK(heightmap_get_live()->count == 2, "probing: count follows the probe");

    n = heightmap_json(heightmap_get_live(), heightmap_state_name(heightmap_get_state()), -2.5f, buf, sizeof(buf));
    CHECK(n > 0 && strlen(buf) == n, "json: returns the byte count (%u)", (unsigned)n);
    CHECK(strstr(buf, "\"state\":\"probing\"") != NULL, "json: reports the state");
    CHECK(strstr(buf, "\"count\":2") != NULL, "json: reports the point count");
    CHECK(strstr(buf, "\"z\":[0.0000,0.1000,null,null,null,null,null,null,null]") != NULL,
          "json: measured points as values, the rest null");
    CHECK(strstr(buf, "\"z\":[0.0000,0.1000,0.0000") == NULL,
          "json: an unprobed point is never sent as a value");

    /* 4. a buffer that cannot hold the object reports failure, not a torn reply */
    n = heightmap_json(heightmap_get_live(), "probing", -2.5f, buf, 16);
    CHECK(n == 0, "json: too small a buffer is refused (%u)", (unsigned)n);

    /* 5. complete: values are relative to the CENTRE probe (a fresh grid: each point is
       added once, which is what the probe does) */
    {
        uint8_t ix, iy;
        heightmap_reset();
        CHECK(heightmap_begin(3, -10.0f, -10.0f, 10.0f, 10.0f), "begin a second grid");
        for(ix = 0; ix < 3; ix++)
            for(iy = 0; iy < 3; iy++)
                heightmap_add_point(ix, iy, -2.5f - 0.1f * (float)iy);
    }
    CHECK(heightmap_complete(), "complete: the map is usable");
    CHECK(heightmap_get() != NULL && heightmap_get_live() != NULL, "complete: both accessors report it");
    n = heightmap_json(heightmap_get(), "ready", -2.5f, buf, sizeof(buf));
    CHECK(n > 0 && strstr(buf, "null") == NULL, "complete: no null cells left");
    /* the centre cell is -2.6 and the corner -2.5, so the corner is +0.1 above the centre */
    CHECK(heightmap_offset(0.0f, 0.0f, -2.5f, &off) && fabsf(off) < 1e-4f,
          "complete: offset at the centre = %.4f", (double)off);
    CHECK(heightmap_offset(-10.0f, -10.0f, -2.5f, &off) && fabsf(off - 0.1f) < 1e-4f,
          "complete: corner is +0.1 mm above the centre (got %.4f)", (double)off);

    /* 6. save/load: the file holds DEVIATIONS from the centre; loading re-adds the plane and
       must reproduce the same compensation. */
    {
        const int n5 = 5;
        const float X0 = 12.8f, Y0 = 4.18f, D = 13.55f, WCO = -100.0f;
        float saved[25];
        int k = 0;
        uint8_t ix5, iy5;

        heightmap_reset();
        heightmap_begin((uint8_t)n5, X0, Y0, D, D);
        for(ix5 = 0; ix5 < n5; ix5++)
            for(iy5 = 0; iy5 < n5; iy5++)
                heightmap_add_point(ix5, iy5, WCO + 0.02f * ((float)ix5 - 2.0f) / 2.0f + 0.01f * ((float)iy5 - 2.0f) / 2.0f);
        CHECK(heightmap_complete(), "save/load: probed map completes");

        hm = heightmap_get();
        for(ix5 = 0; ix5 < n5; ix5++)
            for(iy5 = 0; iy5 < n5; iy5++)
                saved[k++] = hm->machine_z[ix5][iy5] - hm->ref_z;      /* what the file stores */
        CHECK(fabsf(saved[2 * 5 + 2]) < 1e-4f, "save/load: the centre deviation is 0 (%.4f)", (double)saved[2 * 5 + 2]);

        /* load: machine Z = plane + deviation */
        heightmap_reset();
        heightmap_begin((uint8_t)n5, X0, Y0, D, D);
        k = 0;
        for(ix5 = 0; ix5 < n5; ix5++)
            for(iy5 = 0; iy5 < n5; iy5++)
                heightmap_add_point(ix5, iy5, WCO + saved[k++]);
        CHECK(heightmap_complete(), "save/load: loaded map completes");

        {
            struct { float x, y, want; } pts[3] = {
                {12.80f, 4.18f, saved[0]},            /* corner */
                {39.90f, 58.38f, saved[2 * 5 + 4]},   /* far edge */
                {67.00f, 58.38f, saved[4 * 5 + 4]}    /* opposite corner */
            };
            int i, bad = 0;
            for(i = 0; i < 3; i++) {
                float got = 0;
                heightmap_offset(pts[i].x, pts[i].y, WCO, &got);
                if(fabsf(got - pts[i].want) > 1e-3f) {
                    printf("  save/load point %d: got %.4f want %.4f\n", i, (double)got, (double)pts[i].want);
                    bad++;
                }
            }
            CHECK(bad == 0, "save/load: compensation identical after the round trip");
        }
    }

    /* 7. cleared: back to nothing */
    heightmap_reset();
    CHECK(heightmap_get_live() == NULL && heightmap_get() == NULL, "reset: no map reported");

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
