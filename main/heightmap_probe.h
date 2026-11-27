/*
  heightmap_probe.h - the arithmetic the probe run depends on, isolated so it can
  be unit tested on the host (tests/test_heightmap_probe.c).

  Two frames are in play:
    work Z   : 0 at the probed surface (Z0), + up
    machine Z: work Z + offset, offset = gc_get_offset(Z)
  Getting these mixed up is what drove the tool into the board.
*/
#pragma once

#include <stdbool.h>
#include <math.h>

/* Is the head close enough to the surface to start probing? Z0 is the surface, so
   its work Z is 0 and the clearance is small (a couple of mm, up to 6). */
static inline bool hm_z_window_ok (float z_work, float *dz)
{
    const float up_max = 6.0f, down_max = 0.5f;

    if(dz)
        *dz = z_work;

    return z_work <= up_max && z_work >= -down_max;
}

/* Machine Z the probe descends to: 1 mm below the surface, i.e. offset - depth. */
static inline float hm_probe_target_machine (float offset_z, float depth)
{
    return offset_z - depth;
}

/* Machine Z of the clearance height: work (surface + retract) + offset. */
static inline float hm_clearance_machine (float offset_z, float retract)
{
    return retract + offset_z;
}
