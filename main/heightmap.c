/*
  heightmap.c - probed surface grid for Z compensation

  Pure module, no core/hardware dependencies: safe to unit test on a host.
  See heightmap.h for the model and the coordinate conventions.
*/

#include "heightmap.h"
#include "heightmap_math.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define HEIGHTMAP_EPS 1e-4f

static heightmap_t heightmap;
static bool hm_mirror_x_on = false; // machine-level X mirror: OFF at every boot, a test switch (/api/hmflip, not stored)

void heightmap_set_mirror_x (bool on) { hm_mirror_x_on = on; }
bool heightmap_get_mirror_x (void) { return hm_mirror_x_on; }

static uint32_t hm_skipped;              // fail-open (skipped) moves of this job (R7)
static volatile bool hm_precomp;          // the running job's Z already carries the map

void heightmap_comp_set_precompensated (bool on) { hm_precomp = on; }
bool heightmap_comp_precompensated (void) { return hm_precomp; }

static bool is_finite_f (float v)
{
    return isfinite(v) != 0;
}

void heightmap_init (void)
{
    memset(&heightmap, 0, sizeof(heightmap));
    heightmap.state = Heightmap_Empty;
    hm_skipped = 0;
}

heightmap_state_t heightmap_get_state (void)
{
    return heightmap.state;
}

const char *heightmap_state_name (heightmap_state_t state)
{
    switch(state) {

        case Heightmap_Ready:
            return "ready";

        case Heightmap_Probing:
            return "probing";

        case Heightmap_Invalid:
            return "invalid";

        default:
            return "empty";
    }
}

bool heightmap_begin (uint8_t n, float x0, float y0, float dx, float dy)
{
    if(heightmap.state == Heightmap_Probing)
        return false;

    if(n < 2 || n > HEIGHTMAP_MAX_GRID)
        return false;

    if(!is_finite_f(x0) || !is_finite_f(y0) || !is_finite_f(dx) || !is_finite_f(dy))
        return false;

    if(dx <= HEIGHTMAP_EPS || dy <= HEIGHTMAP_EPS)
        return false;

    memset(&heightmap, 0, sizeof(heightmap));

    // Unmeasured cells are NaN, not 0: the probe order is serpentine, so "measured" is a
    // property of the cell (heightmap_json), never of the first `count` storage slots.
    for(uint8_t i = 0; i < HEIGHTMAP_MAX_GRID; i++)
        for(uint8_t j = 0; j < HEIGHTMAP_MAX_GRID; j++)
            heightmap.machine_z[i][j] = NAN;

    heightmap.n = n;
    heightmap.x0 = x0;
    heightmap.y0 = y0;
    heightmap.dx = dx;
    heightmap.dy = dy;
    heightmap.state = Heightmap_Probing;

    return true;
}

bool heightmap_resume_begin (void)
{
    if(heightmap.state == Heightmap_Empty || heightmap.n < 2 || heightmap.count == 0)
        return false;

    heightmap.state = Heightmap_Probing;         // points, n, x0/y0, dx/dy are kept

    return true;
}

bool heightmap_geometry_matches (const heightmap_t *hm, float x0, float y0, float dx, float dy)
{
    if(hm == NULL || hm->n < 2)
        return false;

    return fabsf(hm->x0 - x0) <= HEIGHTMAP_RESUME_TOL_MM &&
           fabsf(hm->y0 - y0) <= HEIGHTMAP_RESUME_TOL_MM &&
           fabsf(hm->dx - dx) <= HEIGHTMAP_RESUME_TOL_MM &&
           fabsf(hm->dy - dy) <= HEIGHTMAP_RESUME_TOL_MM;
}

heightmap_resume_result_t heightmap_resume_begin_ex (float x0, float y0, float dx, float dy)
{
    if(heightmap.state == Heightmap_Empty || heightmap.n < 2 || heightmap.count == 0)
        return Heightmap_Resume_NoMap;

    /* The resumed run traverses the geometry it is given; when that is not the stored
       map's, the points already measured would land at positions contradicting the
       map's own x0/y0/dx/dy - two geometries in one map. Refuse instead (R6). */
    if(!heightmap_geometry_matches(&heightmap, x0, y0, dx, dy))
        return Heightmap_Resume_Geometry;

    heightmap.state = Heightmap_Probing;         // points, n, x0/y0, dx/dy are kept

    return Heightmap_Resume_Ok;
}

void heightmap_skip_note (hm_comp_decision_t decision)
{
    if(decision != Hm_Comp_Apply)
        hm_skipped++;
}

uint32_t heightmap_skip_count (void)
{
    return hm_skipped;
}

void heightmap_skip_reset (void)
{
    hm_skipped = 0;
}

bool heightmap_add_point (uint8_t ix, uint8_t iy, float machine_z)
{
    if(heightmap.state != Heightmap_Probing)
        return false;

    if(ix >= heightmap.n || iy >= heightmap.n)
        return false;

    if(!is_finite_f(machine_z))
        return false;                            // NaN/inf is never a value: reject at the door

    heightmap.machine_z[ix][iy] = machine_z;
    heightmap.count++;

    return true;
}

bool heightmap_complete (void)
{
    uint8_t ix, iy;

    if(heightmap.state != Heightmap_Probing)
        return false;

    if(heightmap.count != (uint8_t)(heightmap.n * heightmap.n)) {
        heightmap.state = Heightmap_Invalid;
        return false;
    }

    for(ix = 0; ix < heightmap.n; ix++)
        for(iy = 0; iy < heightmap.n; iy++)
            if(!is_finite_f(heightmap.machine_z[ix][iy])) {
                heightmap.state = Heightmap_Invalid;
                return false;
            }

    // The reference is the probe at the CENTRE of the board, not an absolute coordinate: the
    // map is the deviation of the surface from that point, so the centre is 0 and the numbers
    // say what the compensation does.
    heightmap.ref_z = heightmap.machine_z[heightmap.n / 2][heightmap.n / 2];
    heightmap.state = Heightmap_Ready;

    return true;
}

bool heightmap_set_reference (float machine_z)
{
    if(heightmap.state != Heightmap_Ready || !is_finite_f(machine_z))
        return false;

    heightmap.ref_z = machine_z;

    return true;
}

void heightmap_reset (void)
{
    memset(&heightmap, 0, sizeof(heightmap));
    heightmap.state = Heightmap_Empty;
}

void heightmap_fail (void)
{
    // The points already measured are measurements, not a guess: keep them and the
    // geometry, and only say the map is not usable. Without this the state stayed
    // Probing, so heightmap_begin() and the plugin's own precondition both refused the
    // next run - the failure message said "resume available" and no resume was possible.
    if(heightmap.state == Heightmap_Probing)
        heightmap.state = Heightmap_Invalid;
}

const heightmap_t *heightmap_get (void)
{
    return heightmap.state == Heightmap_Ready ? &heightmap : NULL;
}

const heightmap_t *heightmap_get_live (void)
{
    // Reporting only (the web UI paints the grid while the probe walks it). The
    // map is incomplete here, so nothing that applies compensation may use it.
    return heightmap.state == Heightmap_Empty ? NULL : &heightmap;
}

bool heightmap_surface_z (float x, float y, float *machine_z)
{
    if(heightmap.state != Heightmap_Ready)
        return false;

    // The interpolation itself lives in heightmap_math.c so it can be unit
    // tested on the host (tests/test_heightmap_math.c).
    return hm_interp(heightmap.n, HEIGHTMAP_MAX_GRID,
                     heightmap.x0, heightmap.y0, heightmap.dx, heightmap.dy,
                     &heightmap.machine_z[0][0], x, y, machine_z);
}

bool heightmap_offset (float x, float y, float wco_z, float *offset_mm)
{
    float machine_z;

    if(offset_mm == NULL)
        return false;

    if(!heightmap_surface_z(x, y, &machine_z))
        return false;

    (void)wco_z;                       // the reference is the centre probe, not the work plane
    return hm_offset(machine_z, heightmap.ref_z, offset_mm);
}

uint32_t heightmap_checksum (void)
{
    uint32_t hash = 2166136261u;
    const uint8_t *data = (const uint8_t *)&heightmap.machine_z;
    size_t len = (size_t)heightmap.n * (size_t)heightmap.n * sizeof(float);
    size_t idx;

    for(idx = 0; idx < len; idx++) {
        hash ^= data[idx];
        hash *= 16777619u;
    }

    return hash;
}

size_t heightmap_json (const heightmap_t *hm, const char *state, float wco_z, char *buf, size_t len)
{
    size_t pos;
    uint8_t ix, iy;
    int w;

    if(hm == NULL || state == NULL || buf == NULL || len == 0)
        return 0;

    w = snprintf(buf, len, "{\"ok\":true,\"state\":\"%s\",\"n\":%u,\"count\":%u,"
                 "\"x0\":%.3f,\"y0\":%.3f,\"dx\":%.3f,\"dy\":%.3f,\"wco_z\":%.3f,"
                 "\"ref_z\":%.3f,\"flip_x\":%u,\"z\":[",
                 state, (unsigned)hm->n, (unsigned)hm->count,
                 (double)hm->x0, (double)hm->y0, (double)hm->dx, (double)hm->dy, (double)wco_z,
                 (double)hm->ref_z, (unsigned)heightmap_get_mirror_x());

    if(w < 0 || (size_t)w >= len)
        return 0;

    pos = (size_t)w;

    for(ix = 0; ix < hm->n; ix++) {

        for(iy = 0; iy < hm->n; iy++) {

            size_t k = (size_t)ix * (size_t)hm->n + (size_t)iy;

            // The probe walks the grid serpentine (hm_step_cell), so a cell is measured when
            // it holds a value - unmeasured cells are NaN (heightmap_begin) and report null.
            if(isfinite(hm->machine_z[ix][iy])) {
                float dev = hm->machine_z[ix][iy] -
                            (hm->state == Heightmap_Ready ? hm->ref_z : wco_z);
                w = snprintf(buf + pos, len - pos, "%s%.4f", k ? "," : "", (double)dev);
            } else
                w = snprintf(buf + pos, len - pos, "%snull", k ? "," : "");

            if(w < 0 || (size_t)w >= len - pos)
                return 0;

            pos += (size_t)w;
        }
    }

    w = snprintf(buf + pos, len - pos, "]}");

    if(w < 0 || (size_t)w >= len - pos)
        return 0;

    return pos + (size_t)w;
}
