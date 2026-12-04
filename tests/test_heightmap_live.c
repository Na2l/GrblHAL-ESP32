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

    /* 6. cleared: back to nothing */
    heightmap_reset();
    CHECK(heightmap_get_live() == NULL && heightmap_get() == NULL, "reset: no map reported");

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
