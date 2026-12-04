/*
  heightmap_math.c - bilinear surface interpolation and Z compensation offset.

  Pure math, no grbl dependencies, so it can be unit tested on the host
  (tests/test_heightmap_math.c). heightmap.c stores the probed grid; this module
  turns it into a Z offset for a given XY.
*/
#include <math.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include "heightmap_math.h"

bool hm_interp (uint8_t n, uint8_t stride, float x0, float y0, float dx, float dy,
                const float *machine_z, float x, float y, float *out_z)
{
    float fx, fy, dzx, dzy, z00, z10, z01, z11;
    uint8_t ix, iy;

    if(machine_z == NULL || out_z == NULL || n < 2 || dx <= 0.0f || dy <= 0.0f)
        return false;

    if(!isfinite(x) || !isfinite(y))
        return false;

    // Clamp to the probed area (edge hold): outside the grid the nearest edge
    // is the best available estimate of the surface.
    if(x < x0)
        x = x0;
    else if(x > x0 + dx * (float)(n - 1))
        x = x0 + dx * (float)(n - 1);

    if(y < y0)
        y = y0;
    else if(y > y0 + dy * (float)(n - 1))
        y = y0 + dy * (float)(n - 1);

    fx = (x - x0) / dx;
    fy = (y - y0) / dy;

    ix = (uint8_t)floorf(fx);
    iy = (uint8_t)floorf(fy);

    if(ix > n - 2)
        ix = n - 2;
    if(iy > n - 2)
        iy = n - 2;

    dzx = fx - (float)ix;
    dzy = fy - (float)iy;

    // stride, not n: the map lives in a fixed [HEIGHTMAP_MAX_GRID][...] array, so an n of 3
    // or 5 with a packed n*n index reads the wrong rows - zeros for everything past the first.
    z00 = machine_z[(size_t)ix * stride + iy];
    z10 = machine_z[(size_t)(ix + 1) * stride + iy];
    z01 = machine_z[(size_t)ix * stride + iy + 1];
    z11 = machine_z[(size_t)(ix + 1) * stride + iy + 1];

    if(!isfinite(z00) || !isfinite(z10) || !isfinite(z01) || !isfinite(z11))
        return false;

    *out_z = z00 * (1.0f - dzx) * (1.0f - dzy) +
             z10 * dzx * (1.0f - dzy) +
             z01 * (1.0f - dzx) * dzy +
             z11 * dzx * dzy;

    return isfinite(*out_z);
}

bool hm_offset (float surface_machine_z, float wco_z, float *offset_mm)
{
    if(offset_mm == NULL || !isfinite(surface_machine_z) || !isfinite(wco_z))
        return false;

    // Work Z = machine Z - work offset, so the surface height relative to the
    // current work zero is simply the difference.
    *offset_mm = surface_machine_z - wco_z;

    return isfinite(*offset_mm);
}
