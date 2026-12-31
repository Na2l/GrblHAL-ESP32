/*
  heightmap.h - probed surface grid for Z compensation

  Part of grblHAL ESP32 driver (MKS DLC32 MAX / ESP32-S3)

  Purpose: store a probed surface grid in machine coordinates, so the
  compensation offset for any XY position can be computed as

      offset_work_z(x, y) = surface_machine_z(x, y) - wco_z_now

  which is the true height of the surface relative to the current work
  Z=0 plane.  Storing machine Z (instead of offsets relative to the first
  probe) keeps the map valid if the work zero is changed after probing.

  The module is pure (no hardware/core dependencies) and fail-closed:
  interpolation is only allowed when the map is complete and every value
  is finite.
*/

#ifndef __HEIGHTMAP_H__
#define __HEIGHTMAP_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "heightmap_math.h"

#ifndef HEIGHTMAP_ENABLE
#define HEIGHTMAP_ENABLE 0
#endif

/// Maximum grid size (N x N probed points).
#define HEIGHTMAP_MAX_GRID 9

/// Probe step k (0..n*n-1) -> grid cell. Serpentine: even columns run +Y, odd columns -Y,
/// so the head steps to the next X instead of travelling back diagonally. Storage stays
/// machine_z[ix][iy]: only the visiting ORDER changes, never where a value lives.
static inline void hm_step_cell (unsigned k, uint8_t n, uint8_t *ix, uint8_t *iy)
{
    unsigned j = k % n;

    *ix = (uint8_t)(k / n);
    *iy = (uint8_t)((*ix & 1u) ? n - 1u - j : j);
}

/// Machine-level X mirror of the surface map (operator flag, default ON): the lookup
/// mirrors the work X about the grid centre, and every display mirrors with it.
void heightmap_set_mirror_x (bool on);
bool heightmap_get_mirror_x (void);

float hm_mirror_x (float x, float x0, float dx, uint8_t n);

typedef enum {
    Heightmap_Empty = 0,   //!< No map (never probed or cleared).
    Heightmap_Probing,     //!< Probing in progress (map incomplete).
    Heightmap_Ready,       //!< Complete map, usable for compensation.
    Heightmap_Invalid      //!< Probing failed/aborted; must be re-probed.
} heightmap_state_t;

typedef struct {
    heightmap_state_t state;
    uint8_t n;                                                       //!< Grid size (points per axis).
    uint8_t count;                                                   //!< Number of stored points.
    float x0, y0;                                                    //!< Work XY of grid origin (point [0][0]).
    float dx, dy;                                                    //!< Work XY spacing between points.
    float machine_z[HEIGHTMAP_MAX_GRID][HEIGHTMAP_MAX_GRID];         //!< Probed surface Z, machine coords (mm).
    float ref_z;                                                     //!< Machine Z the map is relative to: the probed run's Z0 (or the centre cell).
} heightmap_t;

/// Initialize the heightmap data module (called from the plugin init).
void heightmap_init (void);

/// Register settings/M-codes; called from the driver init.
void heightmap_plugin_init (void);

// Probe area supplied by the UI (work coordinates): centre plus the width (sx) and the
// height (sy) to cover. A RECTANGULAR area, not just a size: a square grid over a
// rectangular design has to be sized by the short side to keep its corner points on
// copper, which left 18 mm of this 72.5 x 60.3 mm board with no measurement at all and
// the compensation frozen at the last probed column. sx/sy <= 1 restores the legacy
// behaviour (square HEIGHTMAP_PROBE_SIZE_MM grid anchored at the current tool position).
void heightmap_plugin_set_area (float x, float y, float sx, float sy);

/// Resume the next probe run at the stored count instead of point 0 (the points already
/// measured are kept; see heightmap_resume_begin()).
void heightmap_plugin_set_resume (bool resume);

/// The last run's /api/hmlog page (PROBE+HMRUN lines of the logger ring, plain strings,
/// capped at LG_HMLOG_MAX). Returns the number of matching lines the cap left out - the
/// handler answers with it in X-LG-Omitted (design §2 v4).
unsigned heightmap_plugin_log_json (char *buf, size_t len);

// Load a map from the text format written by the UI ("HM1 n=.. x0=.. y0=.. dx=.. dy=.." then
// n*n machine Z values). Returns false and fills err when the text is not a usable map.
bool heightmap_plugin_load_text (const char *txt, char *err, size_t errlen);

// What the compensation applied: the last offset, how many moves it touched, and the range.
float heightmap_comp_last (void);
uint32_t heightmap_comp_count (void);
void heightmap_comp_range (float *lo, float *hi);
void heightmap_comp_reset (void);
void heightmap_comp_summary (void);   // per-job COMP line (design §5 row 8), safe to call twice

/// The running job is a compensated COPY (hm_gcode.c built its Z from the map): the live
/// hook must not add the map a second time. Set by the job start, cleared at job end.
void heightmap_comp_set_precompensated (bool on);
bool heightmap_comp_precompensated (void);

/// True while the SD stream's open file is a compensated copy (its first line is the HMCOMP
/// header). Decided per move from the file itself - the live hook adds nothing then.
bool hm_precomp_stream (void);

/// Record one compensation decision for the running job: a Skip decision counts a
/// fail-open move (the move ran uncorrected); Apply records nothing here (R7).
void heightmap_skip_note (hm_comp_decision_t decision);

/// How many moves this job ran without compensation because the offset was unusable
/// (fail-open). What the job verdict reports next to the applied count.
uint32_t heightmap_skip_count (void);

/// Zero the skip counter. heightmap_comp_reset() calls it at job end, so the count
/// is per job.
void heightmap_skip_reset (void);

heightmap_state_t heightmap_get_state (void);
const char *heightmap_state_name (heightmap_state_t state);

/// Start a new map. Returns false if a probe is already running or parameters
/// are out of range. Any previous map is invalidated.
bool heightmap_begin (uint8_t n, float x0, float y0, float dx, float dy);

/// Re-open the stored grid (state -> Probing) keeping every point already measured, so a run
/// that stopped can continue at `count`. False when there is nothing to resume.
bool heightmap_resume_begin (void);

/// The outcome of a geometry-checked resume (heightmap_resume_begin_ex).
typedef enum {
    Heightmap_Resume_Ok = 0,        //!< Requested geometry == stored map's: resumed.
    Heightmap_Resume_NoMap,         //!< Nothing stored to resume.
    Heightmap_Resume_Geometry       //!< Requested geometry differs from the stored map's: refused.
} heightmap_resume_result_t;

/// Geometry-match tolerance for resume, in mm (the stored values survive a
/// save/load round trip at this precision).
#define HEIGHTMAP_RESUME_TOL_MM 1e-3f

/// True when the requested probe geometry matches the stored map's within
/// HEIGHTMAP_RESUME_TOL_MM (all four values). NULL map, or n < 2: false.
bool heightmap_geometry_matches (const heightmap_t *hm, float x0, float y0, float dx, float dy);

/// Re-open the stored grid for a resumed run, but only when the geometry the run will
/// traverse (x0/y0 + dx/dy steps) is the stored map's. Returns:
///   Heightmap_Resume_Ok        - resumed: state -> Probing, every point kept, the
///                                stored geometry untouched (a resumed run probes the
///                                ORIGINAL area, never the caller's new one).
///   Heightmap_Resume_NoMap     - nothing stored: state Empty, n < 2, or count == 0.
///   Heightmap_Resume_Geometry  - the requested geometry differs: refused; the state
///                                and every stored point are untouched. Traversing the
///                                stored points at different coordinates would mix two
///                                geometries in one map, so it never happens silently.
heightmap_resume_result_t heightmap_resume_begin_ex (float x0, float y0, float dx, float dy);

/// Store one probed point. ix/iy are grid indices, machine_z is the machine
/// Z coordinate of the surface at that point (mm). Rejects duplicates/out of
/// range values.
bool heightmap_add_point (uint8_t ix, uint8_t iy, float machine_z);

/// Finish probing. Returns true only if all N*N points are present and finite.
bool heightmap_complete (void);

/// Make `machine_z` (the Z0 the run was probed under) the map's zero instead of the centre cell.
/// Ready maps only; false (and nothing changed) for a non-finite value or no ready map.
bool heightmap_set_reference (float machine_z);

/// Invalidate/clear the map.
void heightmap_reset (void);

/// Close a run that stopped before the grid was complete: state -> Invalid, every point
/// already measured is KEPT. This is the failure path's exit, and it is not optional -
/// without it the module stays in Heightmap_Probing for ever, which refuses every later
/// M102 ("probing already running") including the resume the failure message advertises,
/// and leaves the web UI waiting for a state that never arrives.
void heightmap_fail (void);

/// Bilinear interpolation of the probed surface (machine Z) at work XY.
/// Returns false unless the map is complete and the value is finite. XY
/// outside the grid is EXTRAPOLATED with the outermost cell's slope (capped at one
/// cell past the last probed point), not held at the edge value: a board keeps
/// tilting past the probed square, and holding the edge left the unprobed margin
/// uncorrected.
bool heightmap_surface_z (float x, float y, float *machine_z);

/// Compensation offset at work XY: surface height relative to the current
/// work Z=0 plane (pass wco_z = current Z work coordinate offset).
bool heightmap_offset (float x, float y, float wco_z, float *offset_mm);

/// The complete map, or NULL. This is the accessor every consumer of the grid
/// must use: it is fail-closed, i.e. it refuses partial/invalid maps.
const heightmap_t *heightmap_get (void);

/// The stored grid even while it is being probed, so the UI can paint the points
/// as they land. Points that have not been measured yet are still zero: `count`
/// says how many leading points (in ix-major order, the order the probe walks the
/// grid) are valid. Never used for compensation - heightmap_offset() and
/// heightmap_get() stay fail-closed. NULL when no map exists at all.
const heightmap_t *heightmap_get_live (void);

/// Checksum over the stored grid (for persistence/validity checks later).
uint32_t heightmap_checksum (void);

/// Serialize the grid as the JSON object the web UI reads, with Z relative to
/// wco_z. Points that have not been probed yet are written as null, never as a
/// value: the UI paints what has been measured and leaves the rest pending.
/// `state` is the name to report (it need not match the grid, e.g. "probing").
/// Returns the number of bytes written, or 0 if the buffer is too small (nothing
/// useful is written in that case).
size_t heightmap_json (const heightmap_t *hm, const char *state, float wco_z, char *buf, size_t len);

#endif // __HEIGHTMAP_H__
