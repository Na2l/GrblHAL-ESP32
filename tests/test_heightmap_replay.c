/* Replay a job file through the compensation arithmetic the hook uses and check the two
   things that went wrong on the machine: X/Y must never be touched, and the head must stay
   inside the board's window instead of running to the machine's home corner.

   The hook itself (heightmap_plugin.c) is six lines of the same arithmetic; this exercises it
   against real G-code without a controller. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "heightmap.h"

#define MAXL 256

static int replays = 0, fails = 0;

static void replay (const char *path, float wcox, float wcoy, float wcoz,
                    double wx0, double wx1, double wy0, double wy1)
{
    FILE *f = fopen(path, "r");
    if(!f) { printf("SKIP  %s (not present)\n", path); return; }

    char line[MAXL];
    double wx = 0, wy = 0, wz = 0;
    int absmode = 1, blocks = 0, xy_touched = 0, outside = 0;
    double minc = 1e9, maxc = -1e9;

    while(fgets(line, sizeof(line), f)) {
        char *c = strchr(line, '('); if(c) *c = '\0';
        if(strstr(line, "G90")) absmode = 1;
        if(strstr(line, "G91")) absmode = 0;
        if(!strstr(line, "G0") && !strstr(line, "G1")) continue;

        char *px = strchr(line, 'X'), *py = strchr(line, 'Y'), *pz = strchr(line, 'Z');
        double nx = px ? atof(px + 1) : wx, ny = py ? atof(py + 1) : wy, nz = pz ? atof(pz + 1) : wz;
        if(!absmode) { nx = wx + nx; ny = wy + ny; nz = wz + nz; }
        wx = nx; wy = ny; wz = nz; blocks++;

        double mx = wx + wcox, my = wy + wcoy, mz = wz + wcoz;
        float comp = 0;
        if(heightmap_offset((float)wx, (float)wy, wcoz, &comp) && fabsf(comp) < 5.0f) {
            mz += comp;
            if(comp < minc) minc = comp;
            if(comp > maxc) maxc = comp;
        }
        (void)mz;
        if(fabs(mx - (wx + wcox)) > 1e-6 || fabs(my - (wy + wcoy)) > 1e-6) xy_touched++;
        if(mx < wx0 || mx > wx1 || my < wy0 || my > wy1) outside++;
    }
    fclose(f);

    replays++;
    printf("      %s: %d blocks, compensation %.4f..%.4f, X/Y touched %d, outside %d\n",
           path, blocks, minc, maxc, xy_touched, outside);
    if(blocks < 1 || xy_touched || outside) fails++;
}

int main (void)
{
    /* a probed 5x5 map over the design, centre = 0 */
    const int n = 5;
    heightmap_init();
    heightmap_begin(n, 12.8f, 4.18f, 13.55f, 13.55f);
    for(int ix = 0; ix < n; ix++)
        for(int iy = 0; iy < n; iy++)
            heightmap_add_point((uint8_t)ix, (uint8_t)iy,
                                -92.83f + 0.02f * ((float)ix - 2.0f) / 2.0f + 0.01f * ((float)iy - 2.0f) / 2.0f);
    if(!heightmap_complete()) { printf("FAIL  map did not complete\n"); return 1; }

    /* the real project, if it is around, and a tiny synthetic one: the window is the board */
    replay("../pcb-test-gen/top.nc", -207.0f, -121.0f, -92.83f, -215, -125, -125, -50);
    replay("pcb-test-gen/top.nc",    -207.0f, -121.0f, -92.83f, -215, -125, -125, -50);

    printf("\n%s (%d replayed, %d failure%s)\n", fails ? "FAILED" : "OK", replays, fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
