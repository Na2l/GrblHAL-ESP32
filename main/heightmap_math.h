/* heightmap_math.h - bilinear grid interpolation + Z offset (pure, testable). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Interpolate the surface machine Z at work XY (x, y); clamped to the grid. */
bool hm_interp (uint8_t n, uint8_t stride, float x0, float y0, float dx, float dy,
                const float *machine_z, float x, float y, float *out_z);

/* Z correction for a commanded work position: surface(machine Z) - work offset. */
bool hm_offset (float surface_machine_z, float wco_z, float *offset_mm);

/* The implausibility limit for a compensation offset, in mm: an offset at or above
   this is never applied - the move runs uncorrected and the skip is counted (R7). */
#define HM_COMP_LIMIT_MM 5.0f

/* What the compensation hook does with one move's offset. */
typedef enum {
    Hm_Comp_Apply = 0,     //!< The offset is finite and plausible: apply it.
    Hm_Comp_Skip_NaN,      //!< The surface lookup failed or the offset is not finite.
    Hm_Comp_Skip_Large     //!< |offset| >= HM_COMP_LIMIT_MM: implausible.
} hm_comp_decision_t;

/* Pure decision table - no global state, so the hook's behaviour is exactly this
   function and it is unit-testable on the host (tests/test_rb_comp.c). offset_ok is
   the success of the surface lookup (heightmap_offset()); offset_mm is the offset it
   produced and is only read when offset_ok is true. */
hm_comp_decision_t hm_comp_decide (bool offset_ok, float offset_mm);

float hm_mirror_x (float x, float x0, float dx, uint8_t n);
