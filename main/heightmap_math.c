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

    fx = (x - x0) / dx;
    fy = (y - y0) / dy;

    /* The nearest cell is chosen here; its fraction is clamped to 0..1 below, so outside
       the probed square the edge value is held (no extrapolation). */
    if(fx < 0.0f) {
        ix = 0;
        dzx = fx;
    } else if(fx >= (float)(n - 1)) {
        ix = (uint8_t)(n - 2);
        dzx = fx - (float)ix;
    } else {
        ix = (uint8_t)fx;
        dzx = fx - (float)ix;
    }

    if(fy < 0.0f) {
        iy = 0;
        dzy = fy;
    } else if(fy >= (float)(n - 1)) {
        iy = (uint8_t)(n - 2);
        dzy = fy - (float)iy;
    } else {
        iy = (uint8_t)fy;
        dzy = fy - (float)iy;
    }

    /* HOLD the edge (2026-12-29, Klipper bed_mesh constrain(t, 0, 1)): outside the probed
       square the value of the nearest edge is used, never an extrapolated slope. A dome map
       drops steeply at its edges, and continuing that slope commanded depths nobody measured. */
    if(dzx < 0.0f)
        dzx = 0.0f;
    else if(dzx > 1.0f)
        dzx = 1.0f;

    if(dzy < 0.0f)
        dzy = 0.0f;
    else if(dzy > 1.0f)
        dzy = 1.0f;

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

hm_comp_decision_t hm_comp_decide (bool offset_ok, float offset_mm)
{
    if(!offset_ok || !isfinite(offset_mm))
        return Hm_Comp_Skip_NaN;

    if(fabsf(offset_mm) >= HM_COMP_LIMIT_MM)
        return Hm_Comp_Skip_Large;

    return Hm_Comp_Apply;
}

// Mirror a work X about the grid centre: the cell the machine must read for a move at x
// when the machine-level mirror flag is on. x0/dx/n describe the map's own geometry.
float hm_mirror_x (float x, float x0, float dx, uint8_t n)
{
    if(n < 2 || dx <= 0.0f) return x;
    return x0 + (float)(n - 1) * dx - x;
}
