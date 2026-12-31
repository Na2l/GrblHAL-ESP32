/*
  host test: the serpentine probe order (hm_step_cell) changes only the ORDER the grid is
  visited, never where a value is stored - so the matrix, the JSON and the compensation are
  identical to the column-by-column order, and a partial / resumed sweep reports exactly
  the cells it measured.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_heightmap_serpentine.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/hmserp
    /tmp/hmserp
*/
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "heightmap.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

#define N 9
#define X0 3.0f
#define Y0 1.0f
#define DX 9.0f
#define DY 7.5f

/* a known, non-symmetric surface (tilt + dome) in machine Z */
static float surf (uint8_t ix, uint8_t iy)
{
    float x = X0 + DX * ix, y = Y0 + DY * iy;
    return -92.5f + 0.002f * x - 0.001f * y - 0.00003f * ((x - 40.0f) * (x - 40.0f) + (y - 30.0f) * (y - 30.0f));
}

static void sweep (bool serpentine, unsigned from, unsigned to)
{
    for(unsigned k = from; k < to; k++) {
        uint8_t ix, iy;
        if(serpentine)
            hm_step_cell(k, N, &ix, &iy);
        else {
            ix = (uint8_t)(k / N);
            iy = (uint8_t)(k % N);
        }
        heightmap_add_point(ix, iy, surf(ix, iy));
    }
}

static char json_a[4096], json_b[4096];
static float mat_a[N][N];

int main (void)
{
    /* 1. the mapping visits every cell exactly once, odd columns top-down */
    {
        int seen[N][N] = {{0}};
        bool ok = true;
        for(unsigned k = 0; k < N * N; k++) {
            uint8_t ix, iy;
            hm_step_cell(k, N, &ix, &iy);
            if(ix >= N || iy >= N) { ok = false; break; }
            seen[ix][iy]++;
        }
        for(int i = 0; i < N; i++) for(int j = 0; j < N; j++) ok = ok && seen[i][j] == 1;
        CHECK(ok, "hm_step_cell: every cell exactly once (9x9)");

        uint8_t ix, iy;
        hm_step_cell(N - 1, N, &ix, &iy);
        CHECK(ix == 0 && iy == N - 1, "step %u = top of column 0 (%u,%u)", N - 1, ix, iy);
        hm_step_cell(N, N, &ix, &iy);
        CHECK(ix == 1 && iy == N - 1, "step %u = top of column 1: next X, no diagonal (%u,%u)", N, ix, iy);
        hm_step_cell(2 * N - 1, N, &ix, &iy);
        CHECK(ix == 1 && iy == 0, "step %u = bottom of column 1 (%u,%u)", 2 * N - 1, ix, iy);
        hm_step_cell(0, N, &ix, &iy);
        CHECK(ix == 0 && iy == 0, "step 0 = (0,0): the resume reference cell is unchanged");
    }

    /* 2. full sweep: serpentine == column order, value for value */
    heightmap_init();
    heightmap_begin(N, X0, Y0, DX, DY);
    sweep(false, 0, N * N);
    CHECK(heightmap_complete(), "column order: map complete");
    memcpy(mat_a, heightmap_get()->machine_z, sizeof(mat_a));
    heightmap_json(heightmap_get(), "ready", -92.5f, json_a, sizeof(json_a));
    float ref_a = heightmap_get()->ref_z, off_a = 0.0f;
    heightmap_offset(37.3f, 22.1f, 0.0f, &off_a);

    heightmap_reset();
    heightmap_begin(N, X0, Y0, DX, DY);
    sweep(true, 0, N * N);
    CHECK(heightmap_complete(), "serpentine: map complete");
    {
        bool same = true;
        for(int i = 0; i < N; i++) for(int j = 0; j < N; j++)
            same = same && heightmap_get()->machine_z[i][j] == mat_a[i][j];
        CHECK(same, "serpentine: stored matrix identical to column order");
    }
    heightmap_json(heightmap_get(), "ready", -92.5f, json_b, sizeof(json_b));
    CHECK(strcmp(json_a, json_b) == 0, "serpentine: JSON identical to column order");
    CHECK(heightmap_get()->ref_z == ref_a, "serpentine: centre reference identical");
    {
        float off_b = 1.0f;
        heightmap_offset(37.3f, 22.1f, 0.0f, &off_b);
        CHECK(off_b == off_a, "serpentine: compensation identical (%.5f)", (double)off_b);
    }

    /* 3. partial sweep: exactly the probed cells are values, the rest null */
    heightmap_reset();
    heightmap_begin(N, X0, Y0, DX, DY);
    sweep(true, 0, N + 2);                 /* column 0 + top two of column 1 */
    heightmap_json(heightmap_get_live(), "probing", -92.5f, json_b, sizeof(json_b));
    {
        /* column 1 is z[9..17]; probed: iy 8 and 7 -> indices 17 and 16 */
        const char *z = strstr(json_b, "\"z\":[");
        int idx = 0, vals = 0, wrong = 0;
        for(const char *p = z ? z + 5 : NULL; p && *p && *p != ']'; idx++) {
            bool isnull = strncmp(p, "null", 4) == 0;
            bool want = idx < N || idx == 16 || idx == 17;
            if(!isnull) vals++;
            if(isnull == want) wrong++;
            p = strchr(p, ',');
            if(p) p++;
        }
        CHECK(z && idx == N * N && vals == N + 2 && wrong == 0,
              "partial: %d values at the probed cells, the rest null (cells %d, wrong %d)", vals, idx, wrong);
    }
    CHECK(!heightmap_complete(), "partial: map refused as incomplete");

    /* 4. resume at count: the finished map equals a single full sweep */
    {
        unsigned start = heightmap_get_live()->count;
        CHECK(start == N + 2, "resume: count = %u", start);
        CHECK(heightmap_resume_begin_ex(X0, Y0, DX, DY) == Heightmap_Resume_Ok, "resume accepted");
        sweep(true, start, N * N);
        CHECK(heightmap_complete(), "resume: map complete");
        bool same = true;
        for(int i = 0; i < N; i++) for(int j = 0; j < N; j++)
            same = same && heightmap_get()->machine_z[i][j] == mat_a[i][j];
        CHECK(same, "resume: matrix identical to a full sweep");
    }

    printf(fails ? "\nFAILED (%d)\n" : "\nOK\n", fails);
    return fails ? 1 : 0;
}
