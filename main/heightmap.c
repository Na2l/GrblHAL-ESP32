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

static bool is_finite_f (float v)
{
    return isfinite(v) != 0;
}

void heightmap_init (void)
{
    memset(&heightmap, 0, sizeof(heightmap));
    heightmap.state = Heightmap_Empty;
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

bool heightmap_add_point (uint8_t ix, uint8_t iy, float machine_z)
{
    if(heightmap.state != Heightmap_Probing)
        return false;

    if(ix >= heightmap.n || iy >= heightmap.n)
        return false;

    if(!is_finite_f(machine_z))
        return false;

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
                 "\"ref_z\":%.3f,\"z\":[",
                 state, (unsigned)hm->n, (unsigned)hm->count,
                 (double)hm->x0, (double)hm->y0, (double)hm->dx, (double)hm->dy, (double)wco_z,
                 (double)hm->ref_z);

    if(w < 0 || (size_t)w >= len)
        return 0;

    pos = (size_t)w;

    for(ix = 0; ix < hm->n; ix++) {

        for(iy = 0; iy < hm->n; iy++) {

            size_t k = (size_t)ix * (size_t)hm->n + (size_t)iy;

            // The probe walks the grid ix-major, so the first `count` points are the
            // ones that have been measured; the rest have no value to report yet.
            if(k < (size_t)hm->count)
                w = snprintf(buf + pos, len - pos, "%s%.4f", k ? "," : "",
                             // While probing there is no centre reference yet, so the live view
                             // is shown against the work plane; once complete it is the centre.
                             (double)(hm->machine_z[ix][iy] - (hm->state == Heightmap_Ready ? hm->ref_z : wco_z)));
            else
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
