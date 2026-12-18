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
#include <stdarg.h>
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
#include "lg.h"
#include "motion_defaults.h"

#include "esp_timer.h"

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
#define HEIGHTMAP_PROBE_TRAVEL_MM 3.0f     // a REACH: how far below the START a search may run
#endif
#ifndef HEIGHTMAP_PROBE_DEPTH_MM
// The OTHER number, with the other job: how far below the run's MEASURED reference (hm_ref_mz)
// a target may ever be - a FLOOR, not a second travel. A miss has to be harmless: 0.1 mm into
// the board scratches, 1 mm buries the bit, so a no-contact probe stops this far below a real
// touch. Its own #ifndef on purpose: building with -DHEIGHTMAP_PROBE_TRAVEL_MM=... must not take
// the safety number with it.
#define HEIGHTMAP_PROBE_DEPTH_MM  0.2f     // a FLOOR: never more than this below the reference
#endif
// The clearance above the surface while processing used to be defined here as well, with a
// comment telling the next reader to keep it equal to the page's copy. It lives in
// main/motion_defaults.h now (PCB_CLEARANCE_MM) and the page reads it from the status poll.

static user_mcode_ptrs_t hm_user_mcode;

// Optional probe area supplied by the UI: the centre of the design and the WIDTH and
// HEIGHT that cover it. A rectangle, not a square: the design is wider than it is tall,
// and a square sized by the short side leaves a band on each side of the board that was
// never measured - the compensation there holds the last probed column while the board
// keeps tilting, so those traces cut too deep on one side and float on the other.
static struct { bool valid; float x, y, sx, sy; } hm_area;

void heightmap_plugin_set_area (float x, float y, float sx, float sy)
{
    hm_area.x = x;
    hm_area.y = y;
    hm_area.sx = sx;
    hm_area.sy = sy;
    hm_area.valid = sx > 1.0f && sy > 1.0f;
}
static char hm_msg_buf[160];

// A run log that survives: the decisions and numbers behind a probe run, fetchable from
// /api/hmlog after the fact. The store is the ONE logger ring (main/lg_ring.c, folded in
// from the old main/hm_ring.c per docs/DESIGN_LOGGER.md §11 step 1); the plugin writes
// through the LG_* macros, so a disabled line evaluates nothing, and /api/hmlog stays the
// PROBE+HMRUN filter over it (the route table in main/ui.c owns the endpoint).
//
// Returns the number of matching lines the LG_HMLOG_MAX cap left out - the /api/hmlog
// handler answers with it in X-LG-Omitted, because a bare array has nowhere else (v4).
unsigned heightmap_plugin_log_json (char *buf, size_t len)
{
    size_t omitted = 0;

    lg_hmlog_json(buf, len, &omitted);

    return (unsigned)omitted;
}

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

// ---- the run's reference and floor (docs/DESIGN_PROBE_SAFETY.md D1, D2) ------------------
//
// hm_ref_mz is the machine Z of the ONE touch a run starts with: a measurement, not a work
// offset, so a stale G10 cannot move it. It is re-measured on every run, including a resume
// (the surface may have been re-zeroed between attempts). It is NOT heightmap.ref_z: that is
// the map's zero (the centre grid point, set only when the map completes) and the code must
// not wait for it - a safety limit that does not exist while the run is dangerous is none.
static float hm_ref_mz;

// The floor a descent may never go below: hm_probe_floor(hm_ref_mz, HEIGHTMAP_PROBE_DEPTH_MM).
// Until the first touch it holds the BOOTSTRAP floor (the operator's Z0, see hm_start_probe),
// so it is never a stale number from a previous run. The initialiser is far below anything the
// machine can reach on purpose: outside a run nothing has been measured, and a clamp to a
// number nobody measured would be a move nobody asked for. hm_start_probe() sets it before the
// first move it makes.
static float hm_floor_mz = -1.0e6f;

// The operator's Z0 in machine coordinates (gc_get_offset(Z)). Used for the bootstrap floor
// and the log ONLY - never as a probe target and never as a surface measurement.
static float hm_zero_mz;

// Absolute move to (x, y[, z]) in WORK coordinates; z == NAN keeps Z.
// mc_line() takes MACHINE coordinates (gc_execute_line() normally adds the
// offsets, this bypasses the parser), so the offsets are added here. Without
// this the grid's first move went to work (x,y) as if it were machine (x,y) -
// hundreds of mm away, straight into a limit switch.
static bool hm_move_to (float x, float y, float z, bool rapid, float feed)
{
    float target[N_AXIS];
    float spm[N_AXIS];
    plan_line_data_t plan;
    status_code_t status;
    uint_fast8_t idx;

    /* FRAMES: the arguments are WORK coordinates, mc_line() wants MACHINE. The current
       position comes from sys.position (machine, always current) and is NOT offset again -
       gc_state.position is already machine, so adding the offset to it put the kept axes one
       whole work-offset away. That is what a "keep Z" move turned into: Z = mz + offset,
       i.e. ~96 mm below the board.

       Both conversions live in heightmap_probe.h so the host test can prove them
       (tests/test_heightmap_frames.c); the expressions are the ones that were here before. */
    for(idx = 0; idx < N_AXIS; idx++)
        spm[idx] = settings.axis[idx].steps_per_mm;

    hm_machine_now(target, sys.position, spm, N_AXIS);
    if(!isnan(x))
        target[X_AXIS] = hm_work_to_machine(x, gc_get_offset(X_AXIS, false));
    if(!isnan(y))
        target[Y_AXIS] = hm_work_to_machine(y, gc_get_offset(Y_AXIS, false));
    if(!isnan(z))
        target[Z_AXIS] = hm_work_to_machine(z, gc_get_offset(Z_AXIS, false));

    /* The guard for a Z-carrying move: the machine Z it asks for may not go below the run's
       floor (hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM). Both callers pass NAN today, so this is a
       rule for the next one rather than a branch on a path that cannot happen - which is what
       the `rapid && !isnan(z)` block it replaces had become: it compared a WORK argument with a
       MACHINE floor through a third gc_get_offset(), and both traverse calls defeat it with NAN.
       The clamp is the guard now, and it is reachable by any caller that supplies a Z. */
    if(!isnan(z) && target[Z_AXIS] < hm_floor_mz) {
        LG_W(LG_MOD_MOTION, "move z=%.3f clamped to floor mz=%.3f", (double)target[Z_AXIS], (double)hm_floor_mz);
        target[Z_AXIS] = hm_floor_mz;
    }

    LG_D(LG_MOD_MOTION, "move %s x=%.3f y=%.3f z=%s mz=%.3f", rapid ? "rapid" : "feed", (double)x, (double)y,
         isnan(z) ? "keep" : "set", (double)target[Z_AXIS]);

    /* Row 14's capture: the machine target about to be asked for. If it ends in
       Alarm_SoftLimit, lg.c's on_state_change handler reports exactly this number -
       limits_soft_check() runs per planned move and logs nothing itself (design §6). */
    lg_motion_target(target[X_AXIS], target[Y_AXIS], target[Z_AXIS]);

    hm_plan_data(&plan, feed, rapid);

    hm_move_sync_failed = false;

    // mc_line() returns Status_Handled (254) on success, Status_Aborted (0) on
    // abort - NOT Status_OK. Comparing against Status_OK made every successful
    // move look like a failure.
    if((status = mc_line(target, &plan)) != Status_Handled && status != Status_OK) {
        hm_move_status = status;
        return false;
    }

    if(!protocol_buffer_synchronize()) {
        hm_move_status = Status_OK;
        hm_move_sync_failed = true;
        return false;
    }

    /* gc_state.position is the PARSER'S MACHINE position and nothing else keeps it fresh: after
       the move has run, take it from sys.position instead of copying what was commanded. Left
       stale it carried the previous numbers into the next Z-only move (the job's G00 Z0.8 ran
       +X/+Y to the home corner). */
    gc_sync_position();

    hm_move_status = Status_OK;

    return true;
}

/* Move Z up by mm, RELATIVE to the machine position. No work offset is read, so a stale
   offset cannot turn "2 mm up" into a descent.

   R3: the KEPT axes come from sys.position (the machine position, always current), not from
   gc_state.position - the parser cache is machine too but only fresh once something synced it,
   and a retract could therefore carry a stale X/Y. mm is a LIFT: the invariant is mm >= 0, and a
   caller that passes a descent gets it clamped to the run's floor instead of trusted. */
static bool hm_move_up (float mm, float feed)
{
    float target[N_AXIS];
    float spm[N_AXIS];
    plan_line_data_t plan;
    status_code_t status;
    uint_fast8_t idx;

    for(idx = 0; idx < N_AXIS; idx++)
        spm[idx] = settings.axis[idx].steps_per_mm;

    hm_machine_now(target, sys.position, spm, N_AXIS);

    if(mm < 0.0f) {
        /* A negative argument is a DESCENT: run it through the same clamp the probe targets
           use (hm_probe_target_clamped(target, -mm, floor) == max(target + mm, floor)). */
        float mz_clamped = hm_probe_target_clamped(target[Z_AXIS], -mm, hm_floor_mz);

        if(mz_clamped != target[Z_AXIS] + mm)
            LG_W(LG_MOD_MOTION, "lift %.3f clamped to the floor mz=%.3f", (double)mm, (double)mz_clamped);
        target[Z_AXIS] = mz_clamped;
    } else
        target[Z_AXIS] += mm;

    hm_plan_data(&plan, feed, true);

    if((status = mc_line(target, &plan)) != Status_Handled && status != Status_OK) {
        hm_move_status = status;
        return false;
    }

    if(!protocol_buffer_synchronize()) {
        hm_move_status = Status_OK;
        hm_move_sync_failed = true;
        return false;
    }

    // The parser cache is a MACHINE position and the machine has moved: take it from sys.position.
    gc_sync_position();

    hm_move_status = Status_OK;

    return true;
}

/* Probe toward -Z from where the head is. The target is built by hm_probe_target() from the
   CURRENT MACHINE position: X/Y come out equal to the machine X/Y (so the core's axis mask
   carries the Z bit alone - row 9), Z is the start-relative reach clamped to the run's floor
   (D2 - row 10). No work offset is read anywhere in this function.

   EVERY plugin probe is a G38.3 probe, never a G38.2 one: a no-contact result here is a
   MEASUREMENT ("there is no copper within the travel"), not a fault. With `probe_is_no_error`
   clear, mc_probe_cycle() raises Alarm_ProbeFailContact on no contact (motion_control.c) and the
   machine is locked mid-run - row 3's bug on the path row 3 never covered, and it made row 11's
   "keep the points and resume" unreachable, because nobody can resume from an Alarm. That holds
   for the run's reference probe (a gap between traces under the head is normal) and for every
   grid point (a low point or a gap) alike, so there is no call site here that wants G38.2
   semantics.
   The run reports and aborts from the plugin's own failure path instead.

   On success stores the machine Z of the touch in *machine_z. */
static gc_probe_t hm_last_probe = GCProbe_Found;

static bool hm_probe_z (float floor_mz, float *machine_z)
{
    float target[N_AXIS];
    float spm[N_AXIS];
    plan_line_data_t plan;
    gc_parser_flags_t flags = {0};
    gc_probe_t result;
    float before;
    int64_t t0;

    for(uint_fast8_t i = 0; i < N_AXIS; i++)
        spm[i] = settings.axis[i].steps_per_mm;

    hm_probe_target(target, sys.position, spm, N_AXIS, HEIGHTMAP_PROBE_TRAVEL_MM, floor_mz);
    before = (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;

    flags.probe_is_no_error = On;      // G38.3 semantics: a miss is information, not ALARM:5

    hm_plan_data(&plan, HEIGHTMAP_PROBE_FEED_MMPM, false);

    t0 = esp_timer_get_time();
    result = mc_probe_cycle(target, &plan, flags);
    hm_last_probe = result;

    /* Row 4: one line per attempt, debug only - the info-level view of the same point is
       the per-point line in hm_start_probe (row 5). The duration is the measured dwell. */
    LG_D(LG_MOD_PROBE, "attempt target_mz=%.3f start_mz=%.3f floor=%.3f result=%d us=%u",
         (double)target[Z_AXIS], (double)before, (double)floor_mz, (int)result,
         (unsigned)(esp_timer_get_time() - t0));

    if(result != GCProbe_Found)
        return false;

    // The machine moved and gc_state.position is a MACHINE position: take it from sys.position
    // instead of handing it back the value it had before the probe.
    gc_sync_position();
    *machine_z = (float)sys.probe_position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;

    return true;
}

/* Set the run's reference from a MEASURED machine Z and derive the floor from it. This is the
   only assignment to hm_ref_mz in the file, and the floor expression names hm_ref_mz, never a
   work offset (D1: a stale G10 cannot move the floor).

   Two measurements feed it, and only two: this run's reference touch (hm_latch_reference), and -
   on a resume - the first point an earlier attempt already measured (the map is discarded when
   the work zero changes, so that number describes this same surface). */
static void hm_set_reference (float mz)
{
    lg_record_t *r = lg_record_run();

    hm_ref_mz = mz;
    hm_floor_mz = hm_probe_floor(hm_ref_mz, HEIGHTMAP_PROBE_DEPTH_MM);   // hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM

    LG_I(LG_MOD_PROBE, "ref mz=%.3f travel=%.2f floor=%.3f depth=%.2f",
         (double)hm_ref_mz, (double)HEIGHTMAP_PROBE_TRAVEL_MM, (double)hm_floor_mz,
         (double)HEIGHTMAP_PROBE_DEPTH_MM);

    r->ref_mz = hm_ref_mz;
    r->floor_mz = hm_floor_mz;
}

/* The reference probe's own touch - the same quantity every grid point returns. */
static void hm_latch_reference (void)
{
    hm_set_reference((float)sys.probe_position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm);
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

// Row 8's once-per-job bookkeeping (see hm_mc_line and heightmap_comp_reset): the totals of
// the job whose counters are about to be zeroed, parked until the next move through the hook.
static uint32_t hm_comp_prev;
static float hm_comp_prev_lo, hm_comp_prev_hi, hm_comp_prev_last;
static bool hm_comp_pending;
static bool hm_comp_said;

float heightmap_comp_last (void) { return hm_last_offset; }
uint32_t heightmap_comp_count (void) { return hm_applied; }
void heightmap_comp_range (float *lo, float *hi) { *lo = hm_min_offset; *hi = hm_max_offset; }
void heightmap_comp_reset (void)
{
    /* Row 8's other half: the job ends with its counters zeroed. Park the totals as
       pending; the next move through hm_mc_line (or the job-end report below) prints
       them - exactly once per job, never per move (§10). */
    if(hm_applied && !hm_comp_said) {
        hm_comp_prev = hm_applied;
        hm_comp_prev_lo = hm_min_offset;
        hm_comp_prev_hi = hm_max_offset;
        hm_comp_prev_last = hm_last_offset;
        hm_comp_pending = true;
    }
    hm_comp_said = false;
    hm_min_offset = 1e9f; hm_max_offset = -1e9f; hm_applied = 0; hm_last_offset = 0;
}

/* Called from the UI's job-finished path: reports the just-ended job if nothing else has. */
void heightmap_comp_summary (void)
{
    if(hm_applied && !hm_comp_said) {
        hm_comp_said = true;
        hm_comp_pending = false;
        LG_I(LG_MOD_COMP, "comp job: moves=%lu min=%.3f max=%.3f last=%.3f",
             (unsigned long)hm_applied, (double)hm_min_offset, (double)hm_max_offset, (double)hm_last_offset);
    }
}

static status_code_t hm_mc_line (float *target, plan_line_data_t *pl_data)
{
    float offset;

    /* Row 8: the per-job summary of the PREVIOUS job, printed on this job's first move
       through here (its counters were parked by heightmap_comp_reset at job end). One
       line per job - this function runs per G1 and must not log per move (§10). */
    if(hm_comp_pending) {
        hm_comp_pending = false;                    /* `said` stays about THIS job, not the snapshot */
        LG_I(LG_MOD_COMP, "comp job: moves=%lu min=%.3f max=%.3f last=%.3f",
             (unsigned long)hm_comp_prev, (double)hm_comp_prev_lo, (double)hm_comp_prev_hi,
             (double)hm_comp_prev_last);
    }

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

/* A work-zero change normally invalidates the map: probe Z0 on a DIFFERENT board and the
   stored surface heights describe the old one, so keeping them would cut at the wrong depth.

   The one exception is the probe that follows a TOOL CHANGE: same board, same surface, only
   the tool length changed - and the map is stored in machine Z with a measured reference, so
   it is still correct. That is a known event, not a guess about which axes moved: the flag is
   set when a tool change completes and consumed by the next work-zero change. Every other
   zeroing keeps the old, safe behaviour. */
static volatile bool hm_map_keep_next;

static on_tool_changed_ptr hm_tool_changed;

static void hm_on_tool_changed (tool_data_t *tool)
{
    hm_map_keep_next = true;                // the next Z zero is this tool's, on the same board
    if(hm_tool_changed)
        hm_tool_changed(tool);
}

static void hm_on_wco_changed (void)
{
    if(heightmap_get_state() == Heightmap_Ready) {
        if(hm_map_keep_next) {
            hm_map_keep_next = false;
            LG_I(LG_MOD_HMRUN, "map kept: Z zero re-probed after a tool change (same board)");
            hm_report_msg("HM: map kept (new tool, same board)", Message_Info);
        } else {
            heightmap_reset();
            hm_report_msg("HM: map invalidated (work zero changed)", Message_Warning);
        }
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

static bool hm_resume;             // continue at the stored count instead of point 0

void heightmap_plugin_set_resume (bool resume)
{
    hm_resume = resume;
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
    float sizex = HEIGHTMAP_PROBE_SIZE_MM;
    float sizey = HEIGHTMAP_PROBE_SIZE_MM;
    if(hm_area.valid) {
        sizex = hm_area.sx;
        sizey = hm_area.sy;
        x0 = hm_area.x - sizex / 2.0f;
        y0 = hm_area.y - sizey / 2.0f;
    }
    float stepx = sizex / (float)(n - 1);
    float stepy = sizey / (float)(n - 1);
    float machine_z;
    const heightmap_t *hm;
    bool ref_ok = false;               // is the run's reference measured yet?
    unsigned misses = 0;                // grid points that found no contact (gap holds)
    float last_z = NAN;                 // last measured surface, held over gaps
    lg_record_t *rec;                  // this run's flight record (design §4)
    int64_t t_run;                     // run clock for the totals
    uint8_t fail = LG_FAIL_NONE;       // the record's reason code, set wherever `why` is
    unsigned pi = 0;                   // points stored in the record so far

    if(!hm_preconditions_ok())
        return;

    // Z must be close to the surface (Z0): probing starts a couple of mm above it, and the
    // search is bounded (HEIGHTMAP_PROBE_TRAVEL_MM), so a start the probe cannot reach from
    // would make every point miss and look like a crash.
    {
        float dz = 0.0f;
        if(!hm_z_window_ok(hm_work_z(), &dz)) {
            /* The bounds hm_z_window_ok() implements, in the operator's words: 0 .. +6 mm above
               Z0, and never below it (a run that starts under the surface probes from inside the
               material). tests/test_source_invariants.sh reads the numbers out of the header and
               fails if this sentence and the code drift apart. */
            hm_report_msg("HM: bring Z to 0..6 mm above the surface (Z0) before probing - not below it",
                          Message_Error);
            return;
        }
    }

    // The grid must lie inside the homed work envelope (machine coordinates).
    {
        float ox = gc_get_offset(X_AXIS, false), oy = gc_get_offset(Y_AXIS, false);
        float xs[2] = { x0 + ox, x0 + ox + stepx * (float)(n - 1) };
        float ys[2] = { y0 + oy, y0 + oy + stepy * (float)(n - 1) };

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

    unsigned start = 0;

    if(hm_resume) {
        // continue where the last attempt stopped; the stored points are measurements
        const heightmap_t *live = heightmap_get_live();
        if(live && live->n == n && live->count > 0 && live->count < n * n) {
            start = live->count;
            if(!heightmap_resume_begin()) {
                hm_report_msg("HM: cannot resume this map", Message_Error);
                return;
            }
        } else {
            hm_report_msg("HM: nothing to resume - starting a new map", Message_Info);
            start = 0;
        }
    }
    hm_resume = false;

    hm_map_keep_next = false;                // a new map is this setup's, not the last tool's

    if(start == 0 && !heightmap_begin(n, x0, y0, stepx, stepy)) {
        hm_report_msg("HM: cannot start probing", Message_Error);
        return;
    }

    /* The operator's Z0 in machine coordinates. Its ONLY job is the bootstrap floor below: a
       floor has to exist before the first touch, and Z0 is where the operator probed. It is
       never a probe target and never a surface measurement any more (D1, D4). */
    hm_zero_mz = gc_get_offset(Z_AXIS, false);
    hm_floor_mz = hm_probe_floor(hm_zero_mz, HEIGHTMAP_PROBE_DEPTH_MM);   // bootstrap, until a touch

    /* Row 1 + the flight record's entry (design §5/§4, guard L9): a new logging run begins
       exactly here - after the preconditions, so the lines before it belong to the attempt
       that checked them - and the record starts on this run's own numbers. */
    lg_run_begin();
    rec = lg_record_run();
    lg_record_reset(rec);
    t_run = esp_timer_get_time();
    rec->n = n;
    rec->x0 = x0;
    rec->y0 = y0;
    rec->step = stepx;                      // the record carries one step; x is the reference
    rec->z0_mz = hm_zero_mz;
    rec->travel = HEIGHTMAP_PROBE_TRAVEL_MM;
    rec->depth = HEIGHTMAP_PROBE_DEPTH_MM;
    rec->ref_mz = hm_ref_mz;                // until a touch: whatever an earlier point left
    rec->floor_mz = hm_floor_mz;

    LG_I(LG_MOD_HMRUN, "start n=%u area x0=%.3f y0=%.3f step=%.3fx%.3f size=%.2fx%.2f z0=%.3f travel=%.2f depth=%.2f %s",
         (unsigned)n, (double)x0, (double)y0, (double)stepx, (double)stepy,
         (double)sizex, (double)sizey, (double)hm_zero_mz,
         (double)HEIGHTMAP_PROBE_TRAVEL_MM, (double)HEIGHTMAP_PROBE_DEPTH_MM,
         start > 0 ? "resume" : "start");
    LG_I(LG_MOD_HMRUN, "parse: mz=%.3f offset=%.3f (=Z0) start=%u",
         (double)((float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm),
         (double)hm_zero_mz, (unsigned)start);

    hm_report_msg("HM: probing started", Message_Info);

    /* D1: EVERY run starts with one probe at the head's current X/Y, before any traverse, and
       that touch is the run's reference. It is re-taken on every run, a resume included - the
       surface may have been re-zeroed between attempts, and a stored reference would then
       describe another setup. The bootstrap floor above is the only thing it can descend to.

       No contact here is NOT fatal: the head may simply be over a gap between traces, which is
       normal on a real PCB. The reference then comes from the first grid point (below), and the
       run only fails if that misses too - with nothing measured and the run not started. */
    /* A resumed run already holds a MEASURED touch of this surface - point 0 of the live map,
       from the attempt that failed. A work-zero change invalidates the map (hm_on_wco_changed),
       so that number still describes this surface and a probe here would measure the same thing.
       Reusing it costs no motion at all, and saves the probe + retract on every resume. */
    if(start > 0) {
        const heightmap_t *live = heightmap_get_live();
        if(live && live->count > 0) {
            hm_set_reference(live->machine_z[0][0]);
            ref_ok = true;
            LG_I(LG_MOD_PROBE, "ref: reused the stored first point (resume, no probe)");
        }
    }

    if(!ref_ok) {
        int64_t t_ref = esp_timer_get_time();
        bool touched = hm_probe_z(hm_floor_mz, &machine_z);

        /* Row 2: the reference attempt itself, where it ran and how long it took. */
        LG_I(LG_MOD_PROBE, "ref probe at head x=%.3f y=%.3f: %s in %u ms",
             (double)((float)sys.position[X_AXIS] / settings.axis[X_AXIS].steps_per_mm),
             (double)((float)sys.position[Y_AXIS] / settings.axis[Y_AXIS].steps_per_mm),
             touched ? "touch" : "no contact",
             (unsigned)((esp_timer_get_time() - t_ref) / 1000));

        if(touched) {
            hm_latch_reference();
            ref_ok = true;
            last_z = machine_z;
        } else
            LG_I(LG_MOD_PROBE, "ref: no contact at mz=%.3f - the first grid point becomes the reference",
                 (double)((float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm));

        /* Retract the clearance after EVERY reference attempt - touch or miss. This is the same
           retract every grid point gets after its own, and it is required twice over:

             touch: the probe input is still triggered, and mc_probe_cycle() refuses to start a
                    cycle in that state (Alarm_ProbeFailInitial, motion_control.c); a traverse at
                    contact height would also drag the tip across the copper.
             miss : the head stopped at the run's floor - HEIGHTMAP_PROBE_DEPTH_MM below the
                    reference, i.e. below the surface - so without this the traverse runs at that
                    depth and the first grid point has nowhere left to descend to (its target
                    would equal its own start), which would fail the run over exactly the bare
                    patch D1 says must never fail one.

           Moving UP here is not the "pre-lift" row 2 removed: that lifted BEFORE a search. The
           probe has already run, so this is a retract, and it leaves the first grid point
           PCB_CLEARANCE_MM of clearance to search through. */
        if(!hm_move_up(PCB_CLEARANCE_MM, 300.0f)) {
            why = touched ? "retract after the reference probe rejected"
                          : "retract after the missed reference probe rejected";
            fail = touched ? LG_FAIL_REF_RETRACT : LG_FAIL_REF_RETRACT_MISS;
            goto failed;
        }
        if(!touched)
            LG_I(LG_MOD_PROBE, "ref: retracted %.2f mm after the miss - the first point starts clear",
                 (double)PCB_CLEARANCE_MM);
    }

    // Traverse to the first point at the height the head ALREADY has: the probe step left it
    // a couple of millimetres above the copper. This used to command "work 0 + 2 mm", i.e. a
    // machine height derived from gc_get_offset() - and one G10 behind, that is a descent
    // into the board.
    if(!hm_move_to(x0, y0, NAN, true, 0.0f)) {
        why = "traverse to the first point rejected";
        fail = LG_FAIL_FIRST_TRAVERSE;
        goto failed;
    }

    for(ix = 0; ix < n; ix++) {

        for(iy = 0; iy < n; iy++) {

            if((unsigned)(ix * n + iy) < start)
                continue;                              // already measured

            if(!hm_move_to(x0 + stepx * (float)ix, y0 + stepy * (float)iy, NAN, true, 0.0f)) {
                why = "traverse move rejected";
                fail = LG_FAIL_TRAVERSE;
                goto failed;
            }

            {
                float before = (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;
                int64_t t_pt = esp_timer_get_time();

                /* The first point of a run whose reference probe met a gap still descends to the
                   BOOTSTRAP floor (hm_floor_mz is still the Z0-derived one), so its miss is
                   bounded by the same rule as every other. */
                if(!hm_probe_z(hm_floor_mz, &machine_z)) {
                    misses++;
                    if(!ref_ok) {
                        /* The head sat over a gap for the reference AND the first point. The
                           operator's Z0 - measured at the board centre moments ago - is the
                           only measured reference left: latch it and hold over gaps. A
                           disconnected clip still fails closed through the miss count. */
                        hm_set_reference(hm_zero_mz);
                        ref_ok = true;
                        last_z = hm_zero_mz;
                        machine_z = hm_zero_mz;
                        LG_W(LG_MOD_PROBE, "ref: no contact at ref or first point (%.3f, %.3f) - latching operator Z0 %.3f as reference",
                             (double)(x0 + stepx * (float)ix), (double)(y0 + stepy * (float)iy), (double)hm_zero_mz);
                    } else if(misses * 2 >= (unsigned)(n * n)) {
                        /* Most of the grid missed: a disconnected clip or a board that is not
                           where it should be. Fail closed, as always. */
                        LG_W(LG_MOD_HMRUN, "pt %u/%u ABORT start_mz=%.3f touched=%.3f probe=%d in %u ms",
                              (unsigned)(ix * n + iy + 1), (unsigned)(n * n), (double)before,
                              (double)((float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm), (int)hm_last_probe,
                              (unsigned)((esp_timer_get_time() - t_pt) / 1000));
                        why = hm_last_probe == GCProbe_FailEnd ? "no contact within probe travel"
                                                                : "probe cycle aborted";
                        fail = hm_last_probe == GCProbe_FailEnd ? LG_FAIL_NO_CONTACT_TRAVEL
                                                                : LG_FAIL_PROBE_ABORT;
                        goto failed;
                    } else {
                        /* A gap is information, not a fault: on a flat board the substrate top
                           is coplanar with the copper top (35 um of copper), so hold the last
                           measured surface over a gap. */
                        LG_W(LG_MOD_HMRUN, "pt %u/%u no contact - holding %.3f (gap)",
                             (unsigned)(ix * n + iy + 1), (unsigned)(n * n), (double)last_z);
                        machine_z = last_z;
                    }
                } else {
                    last_z = machine_z;
                    misses = 0;
                }
            if(!ref_ok) {
                /* The head was over a gap at the reference point, so THIS touch is the run's
                   reference - measured, before any other point is taken (D1). */
                hm_latch_reference();
                ref_ok = true;
                last_z = machine_z;
            }
                {
                    uint32_t pt_ms = (uint32_t)((esp_timer_get_time() - t_pt) / 1000);

                    LG_I(LG_MOD_HMRUN, "pt %u/%u start_mz=%.3f touch_mz=%.3f dev=%.3f ms=%u",
                         (unsigned)(ix * n + iy + 1), (unsigned)(n * n), (double)before, (double)machine_z,
                         (double)(machine_z - hm_ref_mz), (unsigned)pt_ms);

                    if(pi < LG_REC_POINTS) {              /* the record stores this attempt's points */
                        rec->pt[pi].touch_mz = machine_z;
                        rec->pt[pi].dev = machine_z - hm_ref_mz;
                        rec->pt[pi].ms = pt_ms;
                        rec->pt[pi].result = (uint8_t)hm_last_probe;
                        pi++;
                    }
                    rec->count = (uint16_t)(ix * n + iy + 1);   /* map total, resume included */
                }
            }

            if(!heightmap_add_point(ix, iy, machine_z)) {
                why = "invalid probe value";
                fail = LG_FAIL_BAD_VALUE;
                goto failed;
            }

            snprintf(hm_msg_buf, sizeof(hm_msg_buf), "HM: point %u/%u (%.2f,%.2f) z=%.3f",
                      (unsigned)(ix * n + iy + 1), (unsigned)(n * n),
                      (double)(x0 + stepx * (float)ix), (double)(y0 + stepy * (float)iy),
                      (double)machine_z);
            report_message(hm_msg_buf, Message_Info);

            // Retract after each point so the next traverse is above the surface. Relative:
            // 2 mm up from where the probe stopped, no offset in the arithmetic.
            if(!hm_move_up(PCB_CLEARANCE_MM, 300.0f)) {
                why = "retract after point rejected";
                fail = LG_FAIL_POINT_RETRACT;
                goto failed;
            }
        }
    }

    if(!heightmap_complete()) {
        why = "incomplete map";
        fail = LG_FAIL_INCOMPLETE;
        goto failed;
    }

    hm = heightmap_get();

    LG_I(LG_MOD_HMRUN, "ready n=%u cks=0x%08x in %u ms after %u points",
         (unsigned)hm->n, (unsigned)heightmap_checksum(),
         (unsigned)((esp_timer_get_time() - t_run) / 1000), (unsigned)hm->count);
    snprintf(hm_msg_buf, sizeof(hm_msg_buf), "HM: ready n=%u size=%.1fmm cks=0x%08x",
              (unsigned)hm->n, (double)(hm->dx * (float)(hm->n - 1)), (unsigned)heightmap_checksum());
    report_message(hm_msg_buf, Message_Info);

    /* Row 9, success half: the flight record closes with this run's numbers and goes to
       the file - from a shipped image, with no debug level on (§4). */
    rec->failed = LG_FAIL_NONE;
    rec->alarm = (uint8_t)((state_get() & STATE_ALARM) ? (uint8_t)sys.alarm : 0);
    rec->probe_result = (uint8_t)hm_last_probe;
    rec->ms_total = (uint32_t)((esp_timer_get_time() - t_run) / 1000);
    lg_record_write(rec);

    return;

failed:
    /* KEEP what was measured. The points are still valid - they are measurements, not a
       guess - and throwing them away forced the operator to re-probe from the first point
       after any hiccup. The map stays Invalid (heightmap_complete() never ran), so nothing
       applies compensation from it; a resume continues at `count`. It is cleared where a
       clear is meaningful: a new run (heightmap_begin), load, M104, or a WCO change. */
    /* heightmap_fail() is what actually puts it in Invalid. The comment above described
       that state and nothing set it: heightmap_begin() leaves the module Probing and only
       heightmap_complete() sets Invalid, which a run that aborts never calls. So the map
       stayed Probing, the "probing already running" precondition refused every later M102 -
       including the resume this message advertises - and the page's own resume dialog
       (which waits for invalid/empty) never appeared. */
    heightmap_fail();
    {
        const heightmap_t *live = heightmap_get_live();
        unsigned got = live ? live->count : 0;

        LG_I(LG_MOD_HMRUN, "failed: %s after %u/%u in %u ms", why, got, (unsigned)(n * n),
             (unsigned)((esp_timer_get_time() - t_run) / 1000));
        snprintf(hm_msg_buf, sizeof(hm_msg_buf),
                 "HM: probing failed at %s (mc_line %d, sync %s, probe %d) after %u/%u points - resume available",
                 why, (int)hm_move_status, hm_move_sync_failed ? "failed" : "ok", (int)hm_last_probe,
                 got, (unsigned)(n * n));
        hm_report_msg(hm_msg_buf, Message_Error);

        /* Row 9, failure half (guard LG5's second call): the same close-out as the ready
           path, with the reason CODE in `failed` so the record alone explains the run. */
        rec->count = (uint16_t)got;                // the map's total, resume included
        rec->failed = fail;
        rec->alarm = (uint8_t)((state_get() & STATE_ALARM) ? (uint8_t)sys.alarm : 0);
        rec->probe_result = (uint8_t)hm_last_probe;
        rec->ms_total = (uint32_t)((esp_timer_get_time() - t_run) / 1000);
        lg_record_write(rec);
    }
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

    lg_init();                 // the logger boots with the plugin that uses it most (design §11)

    memcpy(&hm_user_mcode, &grbl.user_mcode, sizeof(user_mcode_ptrs_t));

#if CUTTER_COMP_ENABLE
    task_run_on_startup(hm_install_hook, NULL);
#endif
    hm_wco_changed = grbl.on_wco_changed;
    grbl.on_wco_changed = hm_on_wco_changed;

    hm_tool_changed = grbl.on_tool_changed;
    grbl.on_tool_changed = hm_on_tool_changed;

    grbl.user_mcode.check = hm_mcode_check;
    grbl.user_mcode.validate = hm_mcode_validate;
    grbl.user_mcode.execute = hm_mcode_execute;

    report_plugin("Heightmap", "0.1");
}

#endif // HEIGHTMAP_ENABLE
