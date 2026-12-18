/*
  heightmap_probe.h - the pure helpers the probe run depends on, compiled on the host too
  (tests/test_heightmap_probe.c, tests/test_heightmap_frames.c).

  Two frames are in play:
    work Z   : 0 at the probed surface (Z0), + up
    machine Z: work Z + offset, offset = gc_get_offset(Z)
  Getting these mixed up is what drove the tool into the board. The helpers below are the
  only arithmetic this header offers; the plugin's moves are host-testable through them.
*/
#pragma once

#include <stdbool.h>
#include <math.h>
#include <stdint.h>

/* Is the head close enough to the surface to start probing? Z0 is the surface, so
   its work Z is 0 and the clearance is small (a couple of mm, up to 6).

   The lower bound is 0, not -0.5: starting below Z0 means probing from inside the material,
   which is not a legitimate starting point. The upper bound is the UI probe's search window
   (UI_PROBE_SEARCH_MM): a start the probe cannot reach would make every point miss.

   Both bounds are named because the abort message and the page state them to the operator:
   tests/test_source_invariants.sh reads the numbers out of here and fails if the prose in
   heightmap_plugin.c or main/index.html carries a different one. */
static inline bool hm_z_window_ok (float z_work, float *dz)
{
    const float up_max = 6.0f;         // the most above Z0 a run may start
    const float down_max = 0.0f;       // never below Z0

    if(dz)
        *dz = z_work;

    return z_work <= up_max && z_work >= down_max;
}

/* The floor a descent may never go below: `depth` under the run's MEASURED reference
   (hm_ref_mz, one touch per run), never under a work offset. */
static inline float hm_probe_floor (float ref_mz, float depth)
{
    return ref_mz - depth;
}

/* The Z a search is commanded to: the start-relative REACH, but never below the floor.
   max() on purpose - travel and depth are two numbers with two jobs, so editing the travel
   cannot change penetration and editing the depth cannot shorten the search. A reference
   that is too high only shortens the search; it can never deepen the descent. */
static inline float hm_probe_target_clamped (float start_mz, float travel, float floor_mz)
{
    float reach = start_mz - travel;

    return reach > floor_mz ? reach : floor_mz;
}

/* steps -> machine mm, one axis per array slot. `pos` is sys.position (steps, always the
   current machine position) and `steps` is settings.axis[i].steps_per_mm. mc_line() takes
   machine coordinates, so this is how a move that keeps an axis gets that axis' target. */
static inline void hm_machine_now (float *out, const int32_t *pos, const float *steps, unsigned n)
{
    for(unsigned i = 0; i < n; i++)
        out[i] = (float)pos[i] / steps[i];
}

/* Z is slot 2 in every axis array of this driver. grbl's nuts_bolts.h defines it as a macro
   (#define Z_AXIS 2); the host tests include this header alone, so the fallback keeps the one
   spelling and there is still only one definition of Z in the host build. */
#ifndef Z_AXIS
#define Z_AXIS 2
#endif

/* The probe target, as ONE composition - not re-implemented by a test (docs/FIXBUG.md R2: a
   test that composes the helpers itself certifies only itself):
     every axis -> the CURRENT MACHINE position (pos = sys.position)
     Z only     -> hm_probe_target_clamped(), the start-relative reach, never below the floor
   X and Y come out EQUAL to the current machine X/Y, so the core's axis mask carries the Z bit
   alone and no work offset can drag the head sideways (row 9). No offset is read here at all. */
static inline void hm_probe_target (float *out, const int32_t *pos, const float *steps, unsigned n,
                                    float travel, float floor_mz)
{
    hm_machine_now(out, pos, steps, n);
    out[Z_AXIS] = hm_probe_target_clamped(out[Z_AXIS], travel, floor_mz);
}

/* The ONLY place a work coordinate becomes a machine coordinate: work + its own offset.
   Calling it on a value that is already machine (gc_state.position) adds the offset twice -
   that is what turned "keep Z" into a ~96 mm plunge. */
static inline float hm_work_to_machine (float work, float offset)
{
    return work + offset;
}
