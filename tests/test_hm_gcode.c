/*
  host test: the compensated-file generator (main/hm_gcode.c) against the real map code.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_hm_gcode.c main/hm_gcode.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/hmgcode
    /tmp/hmgcode [path/to/top.nc]
*/
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "heightmap.h"
#include "hm_gcode.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

#define N 9
#define X0 0.0f
#define Y0 0.0f
#define DX 10.0f
#define DY 10.0f
#define REF (-92.5f)

/* a dome: centre high, edges up to ~0.2 mm lower */
static float dome (float x, float y)
{
    float cx = X0 + DX * 4, cy = Y0 + DY * 4;
    return REF - 0.2f * ((x - cx) * (x - cx) + (y - cy) * (y - cy)) / (2.0f * 40.0f * 40.0f);
}

static bool off_fn (float x, float y, float *o, void *ctx)
{
    (void)ctx;
    return heightmap_offset(x, y, 0.0f, o);
}

/* collected output */
static char out[200000][64];
static unsigned nout;
static bool wr (const char *line, void *ctx)
{
    (void)ctx;
    if(nout >= sizeof(out) / sizeof(out[0])) return false;
    snprintf(out[nout++], sizeof(out[0]), "%s", line);
    return true;
}

static bool run (const char **lines, unsigned n, hmg_t *g, char *err, size_t errlen)
{
    nout = 0;
    hmg_init(g, off_fn, NULL, wr, NULL);
    for(unsigned i = 0; i < n; i++)
        if(!hmg_line(g, lines[i], i + 1, err, errlen))
            return false;
    return true;
}

static bool parse (const char *l, unsigned *nn, float *x, float *y, float *z)
{
    const char *p;
    if(sscanf(l, "N%u", nn) != 1) return false;
    if(!(p = strstr(l, " X")))
        return false;
    *x = strtof(p + 2, NULL);
    if(!(p = strstr(l, " Y")))
        return false;
    *y = strtof(p + 2, NULL);
    if(!(p = strstr(l, " Z")))
        return false;
    *z = strtof(p + 2, NULL);
    return true;
}

int main (int argc, char **argv)
{
    char err[96];
    hmg_t g;

    heightmap_init();
    heightmap_begin(N, X0, Y0, DX, DY);
    for(uint8_t ix = 0; ix < N; ix++)
        for(uint8_t iy = 0; iy < N; iy++)
            heightmap_add_point(ix, iy, dome(X0 + DX * ix, Y0 + DY * iy));
    CHECK(heightmap_complete(), "9x9 dome map ready (ref = centre)");

    /* 1. a long trace across the dome follows the surface everywhere */
    {
        const char *src[] = { "G21", "G90", "G00 Z0.8", "G00 X0 Y40", "G01 F90", "G01 Z-0.1",
                              "G01 F400 X80 Y40", "G00 Z0.8" };
        bool ok = run(src, 8, &g, err, sizeof(err));
        CHECK(ok, "long trace compensates (%s)", ok ? "ok" : err);
        float worst = 0.0f, x, y, z;
        unsigned on_trace = 0, nn;
        for(unsigned i = 0; i < nout; i++)
            if(parse(out[i], &nn, &x, &y, &z) && nn == 7) {
                on_trace++;
                float want = -0.1f + (dome(x, y) - REF);
                if(fabsf(z - want) > worst) worst = fabsf(z - want);
            }
        CHECK(on_trace > 10, "the 80 mm trace is split into %u pieces", on_trace);
        CHECK(g.splits + 1 == on_trace, "pieces = splits + end point (%u + 1)", g.splits);
        /* between two emitted pieces the planner runs a straight line; check the chord error
           at 0.25 mm steps along the whole trace against the true surface */
        float sag = 0.0f, px = 0, py = 40, pz = -0.1f + (dome(0, 40) - REF);
        for(unsigned i = 0; i < nout; i++)
            if(parse(out[i], &nn, &x, &y, &z) && nn == 7) {
                for(float t = 0; t <= 1.0f; t += 0.0125f) {
                    float qx = px + (x - px) * t, qy = py + (y - py) * t, qz = pz + (z - pz) * t;
                    float o = 0;
                    heightmap_offset(qx, qy, 0, &o);
                    if(fabsf(qz - (-0.1f + o)) > sag) sag = fabsf(qz - (-0.1f + o));
                }
                px = x; py = y; pz = z;
            }
        CHECK(sag <= HMG_TOL_MM + 0.002f, "cut depth follows the map along the trace: worst %.4f mm (tol %.3f)",
              (double)sag, (double)HMG_TOL_MM);
        CHECK(worst < 0.004f, "emitted points sit on the dome (worst %.4f, bilinear vs true dome)", (double)worst);
        CHECK(strstr(out[0], "G21") && strncmp(out[0], "N1 ", 3) == 0, "non-motion lines copied with N<source line>");
        bool f_once = false;
        for(unsigned i = 0; i < nout; i++)
            if(strstr(out[i], "N7 ") == out[i] && strstr(out[i], " F400")) { f_once = true; break; }
        CHECK(f_once, "feed from the source line is kept on its first piece");
    }

    /* 2. the centre (Z0) point gets exactly 0; a plunge is compensated where it happens */
    {
        const char *src[] = { "G90", "G00 Z1", "G00 X40 Y40", "G01 Z-0.1", "G00 X0 Y0", "G01 Z-0.1" };
        bool ok = run(src, 6, &g, err, sizeof(err));
        unsigned nn; float x, y, z, zc = 9, ze = 9;
        for(unsigned i = 0; i < nout; i++)
            if(parse(out[i], &nn, &x, &y, &z)) { if(nn == 4) zc = z; if(nn == 6) ze = z; }
        CHECK(ok && fabsf(zc - -0.1f) < 1e-4f, "centre plunge: Z -0.1000 (offset 0) -> %.4f", (double)zc);
        CHECK(fabsf(ze - (-0.1f + dome(0, 0) - REF)) < 1e-3f, "corner plunge: Z %.4f = -0.1 + corner offset", (double)ze);
    }

    /* 3. edge is HELD outside the grid */
    {
        float a = 0, b = 0;
        heightmap_offset(-5.0f, 40.0f, 0, &a);
        heightmap_offset(0.0f, 40.0f, 0, &b);
        CHECK(fabsf(a - b) < 1e-6f, "outside the grid the edge value is held (%.4f == %.4f)", (double)a, (double)b);
    }

    /* 4. refusals */
    {
        struct { const char *l; const char *why; } bad[] = {
            { "G02 X10 Y10 I5 J0", "arc" }, { "G91", "G91" }, { "G20", "G20" }, { "G92 X0", "G92" },
            { "G01 X[1+2]", "expression" }, { "G01 A5", "A axis" }, { "G53 G0 X0", "G53" },
        };
        for(unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            const char *src[] = { "G90", bad[i].l };
            bool ok = run(src, 2, &g, err, sizeof(err));
            CHECK(!ok, "refuses %s (%s)", bad[i].why, err);
        }
        const char *again[] = { "(HMCOMP v1 src=/x/top.nc)", "G90" };
        CHECK(!run(again, 2, &g, err, sizeof(err)), "refuses an already compensated file (%s)", err);
        const char *early[] = { "G90", "G01 X5 Y5" };
        CHECK(!run(early, 2, &g, err, sizeof(err)), "refuses a cut before Z is known (%s)", err);
    }

    /* 5. a real FlatCAM file runs through, every line accounted for */
    {
        const char *path = argc > 1 ? argv[1] : "pcb-test-gen/top.nc";
        FILE *f = fopen(path, "r");
        if(!f) { printf("SKIP  %s not found\n", path); }
        else {
            /* map over that file's X/Y range */
            heightmap_reset();
            heightmap_begin(N, 3.0f, 1.0f, 74.0f / 8, 61.0f / 8);
            for(uint8_t ix = 0; ix < N; ix++)
                for(uint8_t iy = 0; iy < N; iy++)
                    heightmap_add_point(ix, iy, REF - 0.002f * ix - 0.0015f * iy * iy);
            heightmap_complete();
            hmg_init(&g, off_fn, NULL, wr, NULL);
            nout = 0;
            char buf[512];
            unsigned ln = 0, maxn = 0;
            bool ok = true;
            while(ok && fgets(buf, sizeof(buf), f)) {
                buf[strcspn(buf, "\r\n")] = 0;
                ok = hmg_line(&g, buf, ++ln, err, sizeof(err));
            }
            fclose(f);
            for(unsigned i = 0; i < nout; i++) { unsigned nn; if(sscanf(out[i], "N%u", &nn) == 1 && nn > maxn) maxn = nn; }
            CHECK(ok, "%s: %u lines -> %u output lines, %u pieces (%u from splitting), offsets %.4f..%.4f (%s)",
                  path, ln, nout, g.pieces, g.splits, (double)g.off_min, (double)g.off_max, ok ? "ok" : err);
            CHECK(maxn <= ln, "line numbers stay those of the source (max N%u of %u)", maxn, ln);
        }
    }

    printf(fails ? "\nFAILED (%d)\n" : "\nOK\n", fails);
    return fails ? 1 : 0;
}
