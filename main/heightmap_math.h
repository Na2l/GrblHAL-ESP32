/* heightmap_math.h - bilinear grid interpolation + Z offset (pure, testable). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Interpolate the surface machine Z at work XY (x, y); clamped to the grid. */
bool hm_interp (uint8_t n, uint8_t stride, float x0, float y0, float dx, float dy,
                const float *machine_z, float x, float y, float *out_z);

/* Z correction for a commanded work position: surface(machine Z) - work offset. */
bool hm_offset (float surface_machine_z, float wco_z, float *offset_mm);
