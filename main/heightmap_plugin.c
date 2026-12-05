/*
  heightmap_plugin.c - heightmap probing plugin (grblHAL ESP32 driver)

  M-codes (private/user range, see gcode.h):
     M102            probe the surface grid (blocking, like a canned cycle)
     M103            report heightmap state / probed values
     M104            clear (invalidate) the heightmap

  Probing runs in the same context as a G38.2 cycle (parser/protocol), using
  the core motion + probe code.  The map stores machine Z per grid point, so
  the compensation offset is derived at run time as surface_machine_z - wco_z.
  Fail-closed: if any probe fails the whole map is invalidated and the core
  leaves the machine in ALARM (as with a normal failed G38.2).

  Compensation while streaming G-code is the next increment and is NOT part
  of this file yet (heightmap_offset() is the entry point for it).
*/

#include "driver.h"

#if HEIGHTMAP_ENABLE

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "grbl/gcode.h"
#include "grbl/hal.h"
#include "grbl/messages.h"
#include "grbl/motion_control.h"
#include "grbl/planner.h"
#include "grbl/protocol.h"
#include "grbl/report.h"
#include "grbl/settings.h"
#include "grbl/state_machine.h"
#include "grbl/system.h"

#include "heightmap.h"
#include "heightmap_probe.h"

#ifndef HEIGHTMAP_GRID_N
#define HEIGHTMAP_GRID_N 5                 // points per axis
#endif
#ifndef HEIGHTMAP_PROBE_SIZE_MM
#define HEIGHTMAP_PROBE_SIZE_MM 60.0f      // probed square size (mm)
#endif
#ifndef HEIGHTMAP_PROBE_FEED_MMPM
#define HEIGHTMAP_PROBE_FEED_MMPM 50.0f    // probe feed (mm/min)
#endif
#ifndef HEIGHTMAP_PROBE_TRAVEL_MM
// The grid is probed with Z0 already at the surface, so a couple of mm is all it
// needs. It used to be 25 mm: any grid point that lands in a gap between traces
// (most of them, on a real PCB) found no contact and drove the tool 25 mm into
// the board.
#define HEIGHTMAP_PROBE_TRAVEL_MM 2.0f     // max probe travel below start Z (mm)
#define HEIGHTMAP_PROBE_DEPTH_MM  1.0f     // how far below the surface (Z0) to probe
#endif
#ifndef HEIGHTMAP_RETRACT_MM
// Retract/clearance above the surface while processing. A PCB deviates by ~0.1 mm across
// the board, so 1 mm clears it with room to spare - and it is half the Z travel of 2 mm on
// every probe point and every traverse.
#ifndef PCB_RETRACT_MM
#define PCB_RETRACT_MM        1.0f
#endif
#define HEIGHTMAP_RETRACT_MM  PCB_RETRACT_MM
#endif

static user_mcode_ptrs_t hm_user_mcode;

// Optional probe area supplied by the UI: the centre of the design and the
// square that covers it. Three floats, nothing per-point.
static struct { bool valid; float x, y, size; } hm_area;

void heightmap_plugin_set_area (float x, float y, float size)
{
    hm_area.x = x;
    hm_area.y = y;
    hm_area.size = size;
    hm_area.valid = size > 1.0f;
}
static char hm_msg_buf[160];

static void hm_report_msg (const char *text, message_type_t type)
{
    strncpy(hm_msg_buf, text, sizeof(hm_msg_buf) - 1);
    hm_msg_buf[sizeof(hm_msg_buf) - 1] = '\0';
    report_message(hm_msg_buf, type);
}

// Initializes planner data for plugin moves: spindle/coolant off, feed as given.
static void hm_plan_data (plan_line_data_t *plan, float feed, bool rapid)
{
    spindle_t *spindle;

    memset(plan, 0, sizeof(*plan));

    plan->feed_rate = feed;
    plan->offset_id = gc_state.offset_id;
    plan->overrides = gc_state.modal.override_ctrl;
    plan->condition.rapid_motion = rapid;
    plan->condition.target_valid = plan->condition.target_validated = sys.soft_limits.mask == 0;

    if((spindle = gc_spindle_get(-1)) != NULL) {
        memcpy(&plan->spindle, spindle, sizeof(spindle_t));
        plan->spindle.state.on = Off;               // never cut while probing
    }
}

static status_code_t hm_move_status = Status_OK;

// Work Z taken from the machine position, not from gc_state.position: the parser
// cache is not re-synced when an offset changes (right after "G10 L20 P1 Z0" it
// still held the pre-zero value, which made the guard think the head was 99 mm
// below the surface and refuse to start).
static float hm_work_z (void)
{
    return (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm
           - gc_get_offset(Z_AXIS, false);
}
static bool hm_move_sync_failed = false;

// Machine Z of the surface the current run started from: the floor a rapid move may not
// go below. Set when a run begins, so the clearance moves know where "safe" is.
static float hm_surface_machine;

// Absolute move to (x, y[, z]) in WORK coordinates; z == NAN keeps Z.
// mc_line() takes MACHINE coordinates (gc_execute_line() normally adds the
// offsets, this bypasses the parser), so the offsets are added here. Without
// this the grid's first move went to work (x,y) as if it were machine (x,y) -
// hundreds of mm away, straight into a limit switch.
static bool hm_move_to (float x, float y, float z, bool rapid, float feed)
{
    float target[N_AXIS];
    plan_line_data_t plan;
    status_code_t status;
    uint_fast8_t idx;

    memcpy(target, gc_state.position, sizeof(target));
    for(idx = 0; idx < N_AXIS; idx++)
        target[idx] += gc_get_offset(idx, false);
    target[X_AXIS] = x + gc_get_offset(X_AXIS, false);
    target[Y_AXIS] = y + gc_get_offset(Y_AXIS, false);
    if(!isnan(z))
        target[Z_AXIS] = z + gc_get_offset(Z_AXIS, false);

    // Refuse a rapid descent INTO the work. The clearance moves legitimately descend a few
    // mm (the head waits 5 mm above the surface, the clearance line is 2 mm above it), so
    // the line that matters is the surface itself, not the current position: only a target
    // below surface + half the retract margin is a plunge.
    if(rapid && !isnan(z)) {
        float mz_now = (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;
        float mz_target = z + gc_get_offset(Z_AXIS, false);
        float floor_mz = hm_surface_machine + HEIGHTMAP_RETRACT_MM * 0.5f;

        if(mz_target < floor_mz && mz_target < mz_now - 0.01f) {
            snprintf(hm_msg_buf, sizeof(hm_msg_buf),
                     "HM: refusing a rapid Z descent (to %.3f, now %.3f, work %.3f)",
                     (double)mz_target, (double)mz_now, (double)z);
            hm_report_msg(hm_msg_buf, Message_Error);
            return false;
        }
    }

    hm_plan_data(&plan, feed, rapid);

    hm_move_sync_failed = false;

    // mc_line() returns Status_Handled (254) on success, Status_Aborted (0) on
    // abort - NOT Status_OK. Comparing against Status_OK made every successful
    // move look like a failure.
    if((status = mc_line(target, &plan)) != Status_Handled && status != Status_OK) {
        hm_move_status = status;
        return false;
    }

    // gc_state.position is the PARSER'S MACHINE position. Writing the work values here left
    // it holding (67, 58) after a heightmap, and the next Z-only move - the job's G00 Z0.8 -
    // carried those numbers into mc_line as machine coordinates: the head ran +X/+Y to the
    // home corner. Store what was actually commanded.
    memcpy(gc_state.position, target, sizeof(target));

    if(!protocol_buffer_synchronize()) {
        hm_move_status = Status_OK;
        hm_move_sync_failed = true;
        return false;
    }

    hm_move_status = Status_OK;

    return true;
}

// Probe toward -Z from the clearance height down to just below the surface (Z0).
// The target is derived from Z0, not from the current Z: after the Probe Z step the
// head sits 5 mm up, and a fixed travel from there either misses the board or, with
// a long travel, drives into it.
// On success stores the machine Z of the touched surface in *machine_z.
static gc_probe_t hm_last_probe = GCProbe_Found;

static bool hm_probe_z (float *machine_z)
{
    float target[N_AXIS];
    plan_line_data_t plan;
    gc_parser_flags_t flags = {0};
    gc_probe_t result;

    float work[N_AXIS];                            // keep the parser in work coords
    memcpy(work, gc_state.position, sizeof(work));
    memcpy(target, work, sizeof(target));
    for(uint_fast8_t i = 0; i < N_AXIS; i++)
        target[i] += gc_get_offset(i, false);      // work -> machine for mc_probe_cycle()
    // Descend to 1 mm below the nominal surface (work Z0); the probe stops at
    // contact before that. From the 2 mm clearance this is a 3 mm move - bounded,
    // and independent of where Z happens to be when the run starts.
    target[Z_AXIS] = hm_probe_target_machine(gc_get_offset(Z_AXIS, false), HEIGHTMAP_PROBE_DEPTH_MM);

    hm_plan_data(&plan, HEIGHTMAP_PROBE_FEED_MMPM, false);

    result = mc_probe_cycle(target, &plan, flags);
    hm_last_probe = result;

    if(result != GCProbe_Found)
        return false;

    memcpy(gc_state.position, work, sizeof(work));
    *machine_z = (float)sys.probe_position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;

    return true;
}

static bool hm_preconditions_ok (void)
{
    probe_state_t probe = {0};

    if(state_get() != STATE_IDLE) {
        hm_report_msg("HM: machine not idle", Message_Warning);
        return false;
    }

    if(hal.stream.file != NULL) {
        hm_report_msg("HM: job is streaming", Message_Warning);
        return false;
    }

    if(heightmap_get_state() == Heightmap_Probing) {
        hm_report_msg("HM: probing already running", Message_Warning);
        return false;
    }

    // Position must be known: without homing the plugin would probe from a bogus
    // origin and drive the machine into its limits (which is exactly what
    // happened on 2026-11-25: unhomed, grid taken as (0,0), traverses ran into
    // the switches and Z probed into the stock).
    if(settings.homing.flags.enabled && (sys.homed.mask & sys.homing.mask) != sys.homing.mask) {
        hm_report_msg("HM: position unknown - home the machine first", Message_Error);
        return false;
    }

    if(hal.probe.get_state == NULL) {
        hm_report_msg("HM: no probe input", Message_Error);
        return false;
    }

    probe = hal.probe.get_state();

    if(!probe.connected) {
        hm_report_msg("HM: probe not connected", Message_Error);
        return false;
    }

    if(probe.triggered) {
        hm_report_msg("HM: probe already triggered (check wiring/$6)", Message_Error);
        return false;
    }

    return true;
}


// ---- Z compensation -------------------------------------------------------
// With CUTTER_COMP_ENABLE the core routes every G0/G1 through grbl.mc_line, so
// chaining it here adds the probed surface offset to the Z of every move. The
// hook is installed from a startup task: gc_init() (which assigns the default)
// runs after driver init.
#if CUTTER_COMP_ENABLE
static mc_line_ptr hm_core_mc_line;

// Static on purpose: the plan buffer can outlive this call, so handing the core a pointer to
// a stack array means it later reads whatever the stack has become - which is how a map made
// the machine march off in X/Y instead of following the file.
static float hm_adjusted[N_AXIS];

// What the compensation actually did, so a run can be checked from the outside instead of
// trusted: the last offset applied, and the range seen since the job/map started.
static float hm_last_offset;
static float hm_min_offset = 1e9f, hm_max_offset = -1e9f;
static uint32_t hm_applied;

float heightmap_comp_last (void) { return hm_last_offset; }
uint32_t heightmap_comp_count (void) { return hm_applied; }
void heightmap_comp_range (float *lo, float *hi) { *lo = hm_min_offset; *hi = hm_max_offset; }
void heightmap_comp_reset (void) { hm_min_offset = 1e9f; hm_max_offset = -1e9f; hm_applied = 0; hm_last_offset = 0; }

static status_code_t hm_mc_line (float *target, plan_line_data_t *pl_data)
{
    float offset;

    // mc_line() hands us MACHINE coordinates; the map is stored in WORK x/y. Look the point up
    // in the map's own frame (subtract the offsets) or every lookup clamps to the map edge.
    float wx = target[X_AXIS] - gc_get_offset(X_AXIS, false);
    float wy = target[Y_AXIS] - gc_get_offset(Y_AXIS, false);

    if(heightmap_get_state() == Heightmap_Ready && hm_core_mc_line &&
       heightmap_offset(wx, wy, gc_get_offset(Z_AXIS, false), &offset) &&
       fabsf(offset) < 5.0f) {                 // never apply an implausible correction
        memcpy(hm_adjusted, target, sizeof(hm_adjusted));
        hm_adjusted[Z_AXIS] += offset;
        hm_last_offset = offset;
        hm_applied++;
        if(offset < hm_min_offset) hm_min_offset = offset;
        if(offset > hm_max_offset) hm_max_offset = offset;
        return hm_core_mc_line(hm_adjusted, pl_data);
    }

    return hm_core_mc_line ? hm_core_mc_line(target, pl_data) : Status_Unhandled;
}

static void hm_install_hook (void *arg)
{
    if(grbl.mc_line != hm_mc_line) {
        hm_core_mc_line = grbl.mc_line;
        grbl.mc_line = hm_mc_line;
        hm_report_msg("HM: Z compensation active (hook installed)", Message_Info);
    }
}
#endif

// Zeroing changes the Z reference, so the stored surface heights no longer
// describe the current setup: drop the map rather than silently mis-correct.
static on_wco_changed_ptr hm_wco_changed;

static void hm_on_wco_changed (void)
{
    if(heightmap_get_state() == Heightmap_Ready) {
        heightmap_reset();
        hm_report_msg("HM: map invalidated (work zero changed)", Message_Warning);
    }
    if(hm_wco_changed)
        hm_wco_changed();
}

// Load a map saved by the UI: "HM1 n=5 x0=12.80 y0=4.18 dx=13.55 dy=13.55 wco_z=-92.8",
// then n*n machine Z values in row order. Probing takes minutes and can go wrong; a map that
// was measured once for this board should not have to be measured again.
bool heightmap_plugin_load_text (const char *txt, char *err, size_t errlen)
{
    uint8_t n = 0;
    float x0 = 0.0f, y0 = 0.0f, dx = 0.0f, dy = 0.0f;
    const char *p = txt;

    if(strncmp(p, "HM1", 3) != 0) {
        snprintf(err, errlen, "not a heightmap file (needs HM1)");
        return false;
    }
    p += 3;

    while(*p && *p != '\n') {
        while(*p == ' ') p++;
        if(!strncmp(p, "n=", 2))        n  = (uint8_t)atoi(p + 2);
        else if(!strncmp(p, "x0=", 3))  x0 = strtof(p + 3, NULL);
        else if(!strncmp(p, "y0=", 3))  y0 = strtof(p + 3, NULL);
        else if(!strncmp(p, "dx=", 3))  dx = strtof(p + 3, NULL);
        else if(!strncmp(p, "dy=", 3))  dy = strtof(p + 3, NULL);
        while(*p && *p != ' ' && *p != '\n') p++;
    }
    if(*p == '\n') p++;

    if(n < 2 || n > HEIGHTMAP_MAX_GRID || dx <= 0.0f || dy <= 0.0f) {
        snprintf(err, errlen, "bad header (n=%u dx=%.2f dy=%.2f)", (unsigned)n, (double)dx, (double)dy);
        return false;
    }

    if(!heightmap_begin(n, x0, y0, dx, dy)) {
        snprintf(err, errlen, "could not start the map");
        return false;
    }

    // Same order the UI wrote and the JSON reports: ix slowest, iy fastest. Reading it the
    // other way transposes the grid, which looks like a map that is subtly wrong everywhere.
    for(uint8_t ix = 0; ix < n; ix++)
        for(uint8_t iy = 0; iy < n; iy++) {
            while(*p == ' ' || *p == '\n') p++;
            if(!*p) {
                snprintf(err, errlen, "map truncated at %u of %u points", (unsigned)(ix * n + iy), (unsigned)(n * n));
                heightmap_reset();
                return false;
            }
            // The file holds deviations from the centre probe; the module wants machine Z, and
            // the current work plane is what that deviation is measured against.
            float v = strtof(p, (char **)&p) + gc_get_offset(Z_AXIS, false);
            if(!heightmap_add_point(ix, iy, v)) {
                snprintf(err, errlen, "point rejected");
                heightmap_reset();
                return false;
            }
        }

    if(!heightmap_complete()) {
        snprintf(err, errlen, "map incomplete");
        return false;
    }

    return true;
}

static void hm_start_probe (void)
{
    const char *why = "unknown";
    uint8_t ix, iy;
    uint8_t n = HEIGHTMAP_GRID_N;
    float x0 = gc_state.position[X_AXIS] - gc_get_offset(X_AXIS, false);   // parser holds machine
    float y0 = gc_state.position[Y_AXIS] - gc_get_offset(Y_AXIS, false);
    // Probe the design, not the tool position: when the UI supplies an area the
    // grid is centred on its centre and sized to cover it.
    float size = HEIGHTMAP_PROBE_SIZE_MM;
    if(hm_area.valid) {
        size = hm_area.size;
        x0 = hm_area.x - size / 2.0f;
        y0 = hm_area.y - size / 2.0f;
    }
    float step = size / (float)(n - 1);
    float machine_z;
    const heightmap_t *hm;

    if(!hm_preconditions_ok())
        return;

    // Z must be close to the surface (Z0): probing starts a couple of mm above it,
    // so starting 20 mm up would make every point fail and look like a crash.
    {
        float dz = 0.0f;
        if(!hm_z_window_ok(hm_work_z(), &dz)) {
            hm_report_msg("HM: bring Z within 6 mm above the surface (Z0) before probing", Message_Error);
            return;
        }
    }

    // The grid must lie inside the homed work envelope (machine coordinates).
    {
        float ox = gc_get_offset(X_AXIS, false), oy = gc_get_offset(Y_AXIS, false);
        float xs[2] = { x0 + ox, x0 + ox + step * (float)(n - 1) };
        float ys[2] = { y0 + oy, y0 + oy + step * (float)(n - 1) };

        for(uint_fast8_t i = 0; i < 2; i++) {
            if((sys.homed.mask & bit(X_AXIS)) &&
               (xs[i] < sys.work_envelope.min.values[X_AXIS] || xs[i] > sys.work_envelope.max.values[X_AXIS])) {
                hm_report_msg("HM: probe area outside the travel envelope (X)", Message_Error);
                return;
            }
            if((sys.homed.mask & bit(Y_AXIS)) &&
               (ys[i] < sys.work_envelope.min.values[Y_AXIS] || ys[i] > sys.work_envelope.max.values[Y_AXIS])) {
                hm_report_msg("HM: probe area outside the travel envelope (Y)", Message_Error);
                return;
            }
        }
    }

    if(!heightmap_begin(n, x0, y0, step, step)) {
        hm_report_msg("HM: cannot start probing", Message_Error);
        return;
    }

    hm_surface_machine = gc_get_offset(Z_AXIS, false);   // work Z0 in machine coordinates

    hm_report_msg("HM: probing started", Message_Info);

    // Lift to a safe height before traversing to the first point.
    const float surface_z = 0.0f;                            // work Z of the surface
    if(!hm_move_to(x0, y0, surface_z + HEIGHTMAP_RETRACT_MM, true, 0.0f)) {
        why = "retract move rejected";
        goto failed;
    }

    for(ix = 0; ix < n; ix++) {

        for(iy = 0; iy < n; iy++) {

            if(!hm_move_to(x0 + step * (float)ix, y0 + step * (float)iy, NAN, true, 0.0f)) {
                why = "traverse move rejected";
                goto failed;
            }

            if(!hm_probe_z(&machine_z)) {
                why = hm_last_probe == GCProbe_FailEnd ? "no contact within probe travel"
                                                     : "probe cycle aborted";
                goto failed;
            }

            if(!heightmap_add_point(ix, iy, machine_z)) {
                why = "invalid probe value";
                goto failed;
            }

            snprintf(hm_msg_buf, sizeof(hm_msg_buf), "HM: point %u/%u (%.2f,%.2f) z=%.3f",
                      (unsigned)(ix * n + iy + 1), (unsigned)(n * n),
                      (double)(x0 + step * (float)ix), (double)(y0 + step * (float)iy),
                      (double)machine_z);
            report_message(hm_msg_buf, Message_Info);

            // Retract after each point so the next traverse is above the surface.
            {
                float retract_z = surface_z + HEIGHTMAP_RETRACT_MM;
                float measured_z = (float)sys.probe_position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm
                                  - gc_get_offset(Z_AXIS, false);
                if(retract_z < measured_z + HEIGHTMAP_RETRACT_MM)
                    retract_z = measured_z + HEIGHTMAP_RETRACT_MM;
                if(!hm_move_to(gc_state.position[X_AXIS] - gc_get_offset(X_AXIS, false),
                               gc_state.position[Y_AXIS] - gc_get_offset(Y_AXIS, false),
                               retract_z, true, 0.0f)) {
                    why = "retract after point rejected";
                    goto failed;
                }
            }
        }
    }

    if(!heightmap_complete()) {
        why = "incomplete map";
        goto failed;
    }

    hm = heightmap_get();

    snprintf(hm_msg_buf, sizeof(hm_msg_buf), "HM: ready n=%u size=%.1fmm cks=0x%08x",
              (unsigned)hm->n, (double)(hm->dx * (float)(hm->n - 1)), (unsigned)heightmap_checksum());
    report_message(hm_msg_buf, Message_Info);

    return;

failed:
    heightmap_reset();
    snprintf(hm_msg_buf, sizeof(hm_msg_buf),
             "HM: probing failed at %s (mc_line %d, sync %s, probe %d), map cleared",
             why, (int)hm_move_status, hm_move_sync_failed ? "failed" : "ok", (int)hm_last_probe);
    hm_report_msg(hm_msg_buf, Message_Error);
}

static void hm_report_status (void)
{
    const heightmap_t *hm = heightmap_get();
    float wco_z = gc_get_offset(Z_AXIS, false);
    char row[80];
    uint8_t ix, iy;
    size_t pos;

    if(hm == NULL) {
        snprintf(hm_msg_buf, sizeof(hm_msg_buf), "HM: state=%s", heightmap_state_name(heightmap_get_state()));
        report_message(hm_msg_buf, Message_Info);
        return;
    }

    snprintf(hm_msg_buf, sizeof(hm_msg_buf), "HM: state=ready n=%u size=%.1fx%.1fmm cks=0x%08x points=%u",
              (unsigned)hm->n,
              (double)(hm->dx * (float)(hm->n - 1)),
              (double)(hm->dy * (float)(hm->n - 1)),
              (unsigned)heightmap_checksum(),
              (unsigned)hm->count);
    report_message(hm_msg_buf, Message_Info);

    for(ix = 0; ix < hm->n; ix++) {

        pos = (size_t)snprintf(row, sizeof(row), "HM:%u", (unsigned)ix);

        for(iy = 0; iy < hm->n && pos < sizeof(row) - 12; iy++)
            pos += (size_t)snprintf(row + pos, sizeof(row) - pos, " %.3f",
                                     (double)(hm->machine_z[ix][iy] - wco_z));

        report_message(row, Message_Info);
    }
}

static user_mcode_type_t hm_mcode_check (user_mcode_t mcode)
{
    return mcode == UserMCode_Generic2 || mcode == UserMCode_Generic3 || mcode == UserMCode_Generic4
             ? UserMCode_NoValueWords
             : (hm_user_mcode.check ? hm_user_mcode.check(mcode) : UserMCode_Unsupported);
}

static status_code_t hm_mcode_validate (parser_block_t *gc_block)
{
    switch(gc_block->user_mcode) {

        case UserMCode_Generic2:
        case UserMCode_Generic3:
        case UserMCode_Generic4:
            return Status_OK;

        default:
            return hm_user_mcode.validate ? hm_user_mcode.validate(gc_block) : Status_Unhandled;
    }
}

static void hm_mcode_execute (sys_state_t state, parser_block_t *gc_block)
{
    switch(gc_block->user_mcode) {

        case UserMCode_Generic2:
            hm_start_probe();
            break;

        case UserMCode_Generic3:
            hm_report_status();
            break;

        case UserMCode_Generic4:
            heightmap_reset();
            hm_report_msg("HM: map cleared", Message_Info);
            break;

        default:
            if(hm_user_mcode.execute)
                hm_user_mcode.execute(state, gc_block);
            break;
    }
}

void heightmap_plugin_init (void)
{
    heightmap_init();

    memcpy(&hm_user_mcode, &grbl.user_mcode, sizeof(user_mcode_ptrs_t));

#if CUTTER_COMP_ENABLE
    task_run_on_startup(hm_install_hook, NULL);
#endif
    hm_wco_changed = grbl.on_wco_changed;
    grbl.on_wco_changed = hm_on_wco_changed;

    grbl.user_mcode.check = hm_mcode_check;
    grbl.user_mcode.validate = hm_mcode_validate;
    grbl.user_mcode.execute = hm_mcode_execute;

    report_plugin("Heightmap", "0.1");
}

#endif // HEIGHTMAP_ENABLE
