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
#define HEIGHTMAP_GRID_N 9                 // points per axis: the operator allocates the
                                            // full 9x9 (HEIGHTMAP_MAX_GRID) for every
                                            // probe, 2026-12-29. 81 points, ~3.5 min.
#endif
#ifndef HEIGHTMAP_PROBE_SIZE_MM
#define HEIGHTMAP_PROBE_SIZE_MM 60.0f      // probed square size (mm)
#endif
#ifndef HEIGHTMAP_PROBE_FEED_MMPM
#define HEIGHTMAP_PROBE_FEED_MMPM 100.0f   // fast find (mm/min): 100 for a 10-15 deg 0.1 mm V-bit (stop ~7 um at 200 mm/s^2)
#endif
#ifndef HEIGHTMAP_PROBE_SLOW_MMPM
#define HEIGHTMAP_PROBE_SLOW_MMPM PROBE_SLOW_MMPM   // motion_defaults.h: the same recipe as the Z0 probe
#endif
#ifndef HEIGHTMAP_PROBE_BACKOFF_MM
#define HEIGHTMAP_PROBE_BACKOFF_MM PROBE_BACKOFF_MM
#endif
#ifndef HEIGHTMAP_PROBE_SAMPLES
#define HEIGHTMAP_PROBE_SAMPLES 2          // slow touches per point, averaged
#endif
#ifndef HEIGHTMAP_PROBE_TOL_MM
#define HEIGHTMAP_PROBE_TOL_MM PROBE_TOL_MM
#endif
#ifndef HEIGHTMAP_PROBE_RETRIES
#define HEIGHTMAP_PROBE_RETRIES 2          // re-measure a point whose touches disagree
#endif
#ifndef HEIGHTMAP_PROBE_FAST_SLOW_MM
#define HEIGHTMAP_PROBE_FAST_SLOW_MM 0.05f // fast vs slow further apart than this: warn (swarf, tape, flex)
#endif
#ifndef HEIGHTMAP_GRID_CLEARANCE_MM
// Safe Z between grid points, above the touch just made. The board spans ~0.2 mm, so 1 mm clears
// it; the page/sequence clearance (PCB_CLEARANCE_MM, 2 mm) is NOT changed by this.
#define HEIGHTMAP_GRID_CLEARANCE_MM 1.0f
#endif
#ifndef HEIGHTMAP_GRID_TRAVEL_MM
// Reach of a grid point's search below its start: the clearance + 1 mm past the surface (the
// operator's cap: a miss never digs more than ~1 mm in).
#define HEIGHTMAP_GRID_TRAVEL_MM (HEIGHTMAP_GRID_CLEARANCE_MM + 1.0f)
#endif
#ifndef HEIGHTMAP_PROBE_CUT_RETRIES
#define HEIGHTMAP_PROBE_CUT_RETRIES 2      // re-run a touch whose motion was cut short (no contact, target not reached)
#endif
#ifndef HEIGHTMAP_MOVE_TOL_MM
#define HEIGHTMAP_MOVE_TOL_MM 0.005f       // a plugin move must end this close to its target
#endif
#ifndef HEIGHTMAP_PROBE_XY_TOL_MM
#define HEIGHTMAP_PROBE_XY_TOL_MM 0.5f     // a touch further than this from the planned X/Y is a fault
#endif
#ifndef HEIGHTMAP_PROBE_TRAVEL_MM
// The REFERENCE probe (and a first point after a missed reference) starts where the page left
// the head: PCB_CLEARANCE_MM (2.0 mm, motion_defaults.h) above the
// surface, so a travel of 1.0 mm stops a full millimetre SHORT of the board: every
// probe misses, and the fail-closed sweep aborts at point 1 (seen on the machine
// 2026-12-21: "pt 1/25 NO CONTACT", ref_mz never latched, failed=6). The travel must
// exceed the clearance: clearance + 1.0 mm of reach PAST the surface (operator cap:
// never dig more than ~1 mm into the board on a miss).
#define HEIGHTMAP_PROBE_TRAVEL_MM (PCB_CLEARANCE_MM + 1.0f)
#endif
/* HEIGHTMAP_PROBE_DEPTH_MM (the old probe FLOOR) is removed on the operator's order: a floor
   made deep copper unreachable, so the probe registered no contact on copper that was physically
   there. The descent is bounded by HEIGHTMAP_PROBE_TRAVEL_MM only, and a no-contact point now
   ABORTS the sweep instead of being papered over. */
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

/* Settle after a probe touch or a plugin move (2026-12-29, sweep stopped at point 34 with the slow
   touch ending 0.58 mm short of its target and no contact, and earlier hung Idle at point 15).
   A probe touch stops its motion through EXEC_MOTION_CANCEL; queuing the next move before the core
   has fully consumed that and returned to Idle lets the leftover cancel cut the next move short, or
   leave it queued and never started. Wait until no cancel/hold is pending and the state is Idle.
   Bounded: false after ~2 s, and the caller fails the point with that reason. */
static uint32_t hm_cut_events;          // cut-short touches/moves seen in this run (logged, reported at the end)

static bool hm_settle (void)
{
    int64_t t0 = esp_timer_get_time();

    while((sys.rt_exec_state & (EXEC_MOTION_CANCEL | EXEC_MOTION_CANCEL_FAST | EXEC_FEED_HOLD | EXEC_CYCLE_COMPLETE)) ||
          plan_get_current_block() != NULL || state_get() != STATE_IDLE) {
        if(!protocol_execute_realtime())
            return false;
        if(esp_timer_get_time() - t0 > 2000000) {
            LG_W(LG_MOD_MOTION, "settle timeout: state=%u rt_exec=0x%x block=%u",
                 (unsigned)state_get(), (unsigned)sys.rt_exec_state, (unsigned)(plan_get_current_block() != NULL));
            return false;
        }
    }
    return true;
}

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

    if(!hm_settle()) {
        hm_move_status = Status_OK;
        hm_move_sync_failed = true;
        return false;
    }

    hm_machine_now(target, sys.position, spm, N_AXIS);
    if(!isnan(x))
        target[X_AXIS] = hm_work_to_machine(x, gc_get_offset(X_AXIS, false));
    if(!isnan(y))
        target[Y_AXIS] = hm_work_to_machine(y, gc_get_offset(Y_AXIS, false));
    if(!isnan(z))
        target[Z_AXIS] = hm_work_to_machine(z, gc_get_offset(Z_AXIS, false));

    /* No floor guard: the operator's rule is that a no-contact probe is a FAULT (the sweep
       aborts), so a descent is bounded only by HEIGHTMAP_PROBE_TRAVEL_MM, not by a
       reference-derived floor. */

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

    if(!hm_settle()) {
        hm_move_status = Status_OK;
        hm_move_sync_failed = true;
        return false;
    }

    hm_machine_now(target, sys.position, spm, N_AXIS);

    if(mm < 0.0f) {
        /* A negative argument is a DESCENT: run it through the same clamp the probe targets
           use (hm_probe_target_clamped(target, -mm, floor) == max(target + mm, floor)). */
        target[Z_AXIS] += mm;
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

    /* The lift must have ARRIVED: a move cut short by a leftover cancel leaves the head lower than
       planned, and every later search then starts from the wrong height. Logged, not hidden. */
    {
        float mz = (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;
        if(fabsf(mz - target[Z_AXIS]) > HEIGHTMAP_MOVE_TOL_MM) {
            hm_cut_events++;
            LG_W(LG_MOD_MOTION, "lift CUT SHORT: z=%.4f target=%.4f (%.3f mm short)",
                 (double)mz, (double)target[Z_AXIS], (double)(target[Z_AXIS] - mz));
            snprintf(hm_msg_buf, sizeof(hm_msg_buf), "HM: lift cut short at Z%.3f (target Z%.3f)",
                     (double)mz, (double)target[Z_AXIS]);
            report_message(hm_msg_buf, Message_Warning);
            hm_move_status = Status_OK;
            return false;
        }
    }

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

static bool hm_probe_cut;               // the last hm_probe_once() miss was a CUT-SHORT motion, not a real miss

static bool hm_probe_once_raw (float floor_mz, float travel, float feed, float *machine_z, float *target_z)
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

    hm_probe_target(target, sys.position, spm, N_AXIS, travel, floor_mz);
    before = (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;
    *target_z = target[Z_AXIS];

    flags.probe_is_no_error = On;      // G38.3 semantics: a miss is information, not ALARM:5

    hm_plan_data(&plan, feed, false);

    t0 = esp_timer_get_time();
    result = mc_probe_cycle(target, &plan, flags);
    hm_last_probe = result;

    /* Row 4: one line per attempt, debug only - the info-level view of the same point is
       the per-point line in hm_start_probe (row 5). The duration is the measured dwell. */
    LG_D(LG_MOD_PROBE, "attempt target_mz=%.3f start_mz=%.3f floor=%.3f result=%d us=%u",
         (double)target[Z_AXIS], (double)before, (double)floor_mz, (int)result,
         (unsigned)(esp_timer_get_time() - t0));

    // The machine moved and gc_state.position is a MACHINE position: take it from sys.position
    // instead of handing it back the value it had before the probe.
    gc_sync_position();
    *machine_z = (float)sys.probe_position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;

    return result == GCProbe_Found;
}

/* One touch, with the cut-short case told apart from a real miss and retried:
     contact                      -> true
     no contact, target reached   -> false, a REAL miss (hm_probe_cut = false)
     no contact, target NOT reached (the search stopped part-way) -> the motion was cut short.
       Logged as a warning (log + console) EVERY time, counted per run, and re-run up to
       HEIGHTMAP_PROBE_CUT_RETRIES times from where the head is. Still cut short after that ->
       false with hm_probe_cut = true, and the point fails with that reason. */
static bool hm_probe_once (float floor_mz, float travel, float feed, float *machine_z)
{
    float goal_z = NAN;                         // the depth the FIRST attempt aimed at

    hm_probe_cut = false;

    for(unsigned attempt = 0; ; attempt++) {
        float end_z = NAN, target_z = NAN, start_z, reach = travel;

        if(!hm_settle()) {
            hm_probe_cut = true;
            LG_W(LG_MOD_PROBE, "probe not started: the machine did not settle (state %u)", (unsigned)state_get());
            return false;
        }

        start_z = (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;
        if(!isnan(goal_z))
            reach = start_z - goal_z;               // a retry aims at the SAME depth, never deeper

        if(hm_probe_once_raw(floor_mz, reach, feed, machine_z, &target_z))
            return true;
        if(isnan(goal_z))
            goal_z = target_z;

        if(hm_last_probe != GCProbe_FailEnd)
            return false;                       // aborted / init failure: not ours to retry

        end_z = (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;
        if(fabsf(end_z - target_z) <= HEIGHTMAP_MOVE_TOL_MM)
            return false;                       // the whole travel ran and touched nothing: a real miss

        hm_cut_events++;
        LG_W(LG_MOD_PROBE, "probe CUT SHORT: no contact, stopped at z=%.4f, target z=%.4f, started z=%.4f, feed %.0f (try %u of %u)",
             (double)end_z, (double)target_z, (double)start_z, (double)feed,
             attempt + 1u, HEIGHTMAP_PROBE_CUT_RETRIES + 1u);
        snprintf(hm_msg_buf, sizeof(hm_msg_buf),
                 "HM: probe cut short at Z%.3f (target Z%.3f, from Z%.3f) - %s",
                 (double)end_z, (double)target_z, (double)start_z,
                 attempt < HEIGHTMAP_PROBE_CUT_RETRIES ? "retrying" : "giving up");
        report_message(hm_msg_buf, Message_Warning);

        if(attempt >= HEIGHTMAP_PROBE_CUT_RETRIES) {
            hm_probe_cut = true;
            return false;
        }
        /* Retry from where the head stopped (still above the surface: no contact), aiming at the
           first attempt's depth - the remaining part of the search, nothing deeper. */
    }
}

static const char *hm_probe_why;        // why the last hm_probe_z() failed (NULL = no contact)

/* One MEASURED point (Klipper samples/samples_tolerance/retries, 2026-12-29): a fast touch finds
   the surface, then HEIGHTMAP_PROBE_SAMPLES slow touches from HEIGHTMAP_PROBE_BACKOFF_MM above it
   are averaged. Touches that disagree by more than HEIGHTMAP_PROBE_TOL_MM are re-measured up to
   HEIGHTMAP_PROBE_RETRIES times, then the point fails. The touch X/Y must sit on the planned
   machine X/Y (HEIGHTMAP_PROBE_XY_TOL_MM): a probe that lands elsewhere is a frame fault. */
static bool hm_probe_z (float floor_mz, float travel, float *machine_z)
{
    const float px = (float)sys.position[X_AXIS] / settings.axis[X_AXIS].steps_per_mm;
    const float py = (float)sys.position[Y_AXIS] / settings.axis[Y_AXIS].steps_per_mm;
    float first, z[HEIGHTMAP_PROBE_SAMPLES];

    hm_probe_why = NULL;

    if(!hm_probe_once(floor_mz, travel, HEIGHTMAP_PROBE_FEED_MMPM, &first)) {
        if(hm_probe_cut)
            hm_probe_why = "fast touch cut short (motion stopped early, retries used up)";
        return false;
    }

    for(unsigned attempt = 0; attempt <= HEIGHTMAP_PROBE_RETRIES; attempt++) {
        float lo = 1e9f, hi = -1e9f, sum = 0.0f;
        unsigned i;

        for(i = 0; i < HEIGHTMAP_PROBE_SAMPLES; i++) {
            if(!hm_move_up(HEIGHTMAP_PROBE_BACKOFF_MM, 300.0f)) {
                hm_probe_why = "back-off lift rejected or cut short";
                return false;
            }
            if(!hm_probe_once(floor_mz, PROBE_SLOW_REACH, HEIGHTMAP_PROBE_SLOW_MMPM, &z[i])) {
                hm_probe_why = hm_probe_cut ? "slow touch cut short (motion stopped early, retries used up)"
                                            : "slow touch found no contact";
                return false;
            }
            sum += z[i];
            if(z[i] < lo) lo = z[i];
            if(z[i] > hi) hi = z[i];
        }

        {
            float tx = (float)sys.probe_position[X_AXIS] / settings.axis[X_AXIS].steps_per_mm;
            float ty = (float)sys.probe_position[Y_AXIS] / settings.axis[Y_AXIS].steps_per_mm;
            if(fabsf(tx - px) > HEIGHTMAP_PROBE_XY_TOL_MM || fabsf(ty - py) > HEIGHTMAP_PROBE_XY_TOL_MM) {
                LG_W(LG_MOD_PROBE, "touch at mx=%.3f my=%.3f, planned mx=%.3f my=%.3f - off by more than %.2f mm",
                     (double)tx, (double)ty, (double)px, (double)py, (double)HEIGHTMAP_PROBE_XY_TOL_MM);
                hm_probe_why = "touch landed away from the planned X/Y";
                return false;
            }
        }

        if(hi - lo <= HEIGHTMAP_PROBE_TOL_MM) {
            *machine_z = sum / (float)HEIGHTMAP_PROBE_SAMPLES;
            if(fabsf(first - *machine_z) > HEIGHTMAP_PROBE_FAST_SLOW_MM)
                LG_W(LG_MOD_PROBE, "fast touch %.4f vs slow %.4f: %.3f mm apart (swarf, tape or flex under the tip?)",
                     (double)first, (double)*machine_z, (double)fabsf(first - *machine_z));
            LG_D(LG_MOD_PROBE, "point fast=%.4f slow=%.4f spread=%.4f tries=%u",
                 (double)first, (double)*machine_z, (double)(hi - lo), attempt + 1u);
            return true;
        }

        LG_W(LG_MOD_PROBE, "touches disagree: spread %.4f mm > %.3f (try %u of %u)",
             (double)(hi - lo), (double)HEIGHTMAP_PROBE_TOL_MM, attempt + 1u, HEIGHTMAP_PROBE_RETRIES + 1u);
    }

    hm_probe_why = "touches disagree (spread above tolerance after retries)";
    return false;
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

    LG_I(LG_MOD_PROBE, "ref mz=%.3f travel=%.2f",
         (double)hm_ref_mz, (double)HEIGHTMAP_PROBE_TRAVEL_MM);

    r->ref_mz = hm_ref_mz;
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
/* ---- which file is streaming ------------------------------------------------------------
   A compensated copy (hm_gcode.c) starts with HMG_HEADER_TAG. When the SD stream opens a file,
   its first line is read here (then the position is put back) and the HANDLE is remembered.
   The mark is valid only while that same handle is the stream's file - a job that ends, stops,
   resets or opens another file can never leave it set. */
#include "grbl/stream.h"
#include "grbl/vfs.h"
#include "hm_gcode.h"

static on_file_open_ptr hm_on_file_open_prev;
static vfs_file_t *hm_precomp_handle;

static status_code_t hm_file_open (const char *fname, vfs_file_t *handle, bool stream)
{
    char head[sizeof(HMG_HEADER_TAG)];
    size_t n = 0, pos;

    if(stream && handle) {
        pos = vfs_tell(handle);
        while(n < sizeof(head) - 1 && vfs_read(&head[n], 1, 1, handle) == 1)
            n++;
        head[n] = '\0';
        vfs_seek(handle, pos);
        hm_precomp_handle = strcmp(head, HMG_HEADER_TAG) == 0 ? handle : NULL;
        LG_W(LG_MOD_COMP, "stream %s: %s", fname,
             hm_precomp_handle ? "compensated copy - live compensation OFF" : "live compensation ON if a map is ready");
    }

    return hm_on_file_open_prev ? hm_on_file_open_prev(fname, handle, stream) : Status_Unhandled;
}

bool hm_precomp_stream (void)
{
    return hm_precomp_handle != NULL && hal.stream.file == hm_precomp_handle;
}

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
    heightmap_skip_reset();                     // skips are counted per job (R7)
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

    /* Machine-level mirror (OFF at every boot, a test switch set via /api/hmflip): when on, the map is read mirrored
       about the grid centre, so a move's correction is the surface at the mirrored position.
       Not confirmed - one good cut (relay4, flipx=1); kept as an operator switch for tests. */
    if(heightmap_get_mirror_x()) {
        const heightmap_t *hml = heightmap_get_live();
        if(hml && hml->n > 1 && hml->dx > 0.0f)
            wx = hm_mirror_x(wx, hml->x0, hml->dx, hml->n);
    }

    /* Per-Z-move audit (2026-12-21): the engraving came out zone-wise too deep / too shallow
       with the job verdict claiming compensation applied over the full map range, and no
       existing log ties an offset to the place it was applied. One line per Z-carrying move
       (a plunge or a retract - ~2 per trace, a few hundred per job) records WHERE each
       correction went, so the next cut is self-explaining: wrong offset at the right place =
       hook bug; right offset at the wrong place = frame bug; right offset, right place, still
       wrong depth = the surface the map measured is not the surface being cut. */
    float audit_off = 0.0f;
    const bool audit_z = fabsf(target[Z_AXIS] -
                               (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm) > 0.005f;

    /* Compensation applies only with a Ready map: with no map in effect the move is
       neither compensated nor a counted "skip" - the verdict's no-compensation line
       covers it. With a map, the pure decision seam decides apply vs fail-open skip,
       and every skip is counted for this job (R7, tests/plan/RB_plan.md section 5). */
    /* A compensated copy is streaming: its Z values already carry the map (hm_gcode.c).
       Adding it here as well cuts every offset TWICE - that destroyed garage-door3 on
       2026-12-30, when a flag meant to switch this off was cleared mid-job. No flag now: the
       FILE decides. hm_file_open() marks a stream whose first line is the HMCOMP header, and
       that mark lives exactly as long as that file handle streams. */
    if(hm_precomp_stream())
        return hm_core_mc_line ? hm_core_mc_line(target, pl_data) : Status_Unhandled;

    if(heightmap_get_state() == Heightmap_Ready && hm_core_mc_line) {
        float offset = 0.0f;
        bool offset_ok = heightmap_offset(wx, wy, gc_get_offset(Z_AXIS, false), &offset);
        hm_comp_decision_t decision = hm_comp_decide(offset_ok, offset);

        if(decision == Hm_Comp_Apply) {         // never apply an implausible correction
            memcpy(hm_adjusted, target, sizeof(hm_adjusted));
            hm_adjusted[Z_AXIS] += offset;
            hm_last_offset = offset;
            hm_applied++;
            if(offset < hm_min_offset) hm_min_offset = offset;
            if(offset > hm_max_offset) hm_max_offset = offset;
            if(audit_z)
                // adjz= not mz=: this is the ADJUSTED COMMANDED Z, not a machine
                // position - labelling it mz= made the invariant guard read it as a
                // fabricated machine field (it was right to object).
                LG_I(LG_MOD_COMP, "comp z: wx=%.2f wy=%.2f off=%.4f adjz=%.3f",
                     (double)wx, (double)wy, (double)offset, (double)hm_adjusted[Z_AXIS]);
            return hm_core_mc_line(hm_adjusted, pl_data);
        }

        heightmap_skip_note(decision);          // fail-open, but VISIBLE: counted per job
    }

    if(audit_z)
        LG_I(LG_MOD_COMP, "comp z: wx=%.2f wy=%.2f off=%.4f adjz=%.3f",
             (double)wx, (double)wy, (double)audit_off, (double)target[Z_AXIS]);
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
    (void)hm_map_keep_next;                 // no exception any more: every WCS change invalidates
    if(hm_tool_changed)
        hm_tool_changed(tool);
}

static void hm_on_wco_changed (void)
{
    /* EVERY work-zero change invalidates the map (operator, 2026-12-30): setting the WCS -
       XY or Z, probe or G10/G92/G54.. - means the map no longer describes the setup. There is
       no tool-change exception any more: a new Z0 needs a new map. */
    hm_map_keep_next = false;
    if(heightmap_get_state() != Heightmap_Empty) {
        heightmap_reset();
        hm_report_msg("HM: map invalidated (work zero changed) - probe the heightmap again", Message_Warning);
        LG_W(LG_MOD_HMRUN, "map invalidated: work zero changed");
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
    int flipx = 0, flipy = 0;
    const char *p = txt;

    if(strncmp(p, "HM1", 3) != 0) {
        snprintf(err, errlen, "not a heightmap file (needs HM1)");
        return false;
    }
    p += 3;

    // flipx=/flipy= (2026-12-21): axis-reversal correction for a map whose grid was read in a
    // mirrored frame. The values stay where they were written; only the (ix,iy) they are stored
    // under is reversed, so the surface follows the board instead of its mirror. Operator's
    // call per map; the per-Z-move comp audit (hm_mc_line) shows the effect on the next cut.
    while(*p && *p != '\n') {
        while(*p == ' ') p++;
        if(!strncmp(p, "n=", 2))        n  = (uint8_t)atoi(p + 2);
        else if(!strncmp(p, "x0=", 3))  x0 = strtof(p + 3, NULL);
        else if(!strncmp(p, "y0=", 3))  y0 = strtof(p + 3, NULL);
        else if(!strncmp(p, "dx=", 3))  dx = strtof(p + 3, NULL);
        else if(!strncmp(p, "dy=", 3))  dy = strtof(p + 3, NULL);
        else if(!strncmp(p, "flipx=", 6)) flipx = atoi(p + 6);
        else if(!strncmp(p, "flipy=", 6)) flipy = atoi(p + 6);
    }
    // The global mirror wins when it is on: a per-file flip on top of it would mirror
    // twice. The header flags only apply while the machine-level flag is off.
    if(heightmap_get_mirror_x()) { flipx = 0; flipy = 0; }
    {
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
            uint8_t sx = flipx ? (uint8_t)(n - 1 - ix) : ix;
            uint8_t sy = flipy ? (uint8_t)(n - 1 - iy) : iy;
            if(!heightmap_add_point(sx, sy, v)) {
                snprintf(err, errlen, "point rejected");
                heightmap_reset();
                return false;
            }
        }

    if(!heightmap_complete()) {
        snprintf(err, errlen, "map incomplete");
        return false;
    }

    /* The file holds deviations from the Z0 the map was probed under (older files: from the
       centre cell, whose value is then 0 - the same thing). The current Z0 is that zero now. */
    heightmap_set_reference(gc_get_offset(Z_AXIS, false));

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
        /* The grid is the operator's 9x9 everywhere: HEIGHTMAP_GRID_N, not a size-
           derived count. An earlier adaptive rule aimed at ~15 mm steps and landed
           on 5x5/6x6 for these boards; the operator allocates the full grid and
           wants it probed as such (2026-12-29). */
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
        // continue where the last attempt stopped; the stored points are measurements.
        // The resume is geometry-checked (R6): the stored map describes ITS area, so a
        // run that traverses a DIFFERENT area would mix two geometries in one map -
        // refuse instead of mixing (tests/plan/RB_plan.md section 4).
        hm_resume = false;
        const heightmap_t *live = heightmap_get_live();
        if(live && live->n == n && live->count > 0 && live->count < n * n) {
            switch(heightmap_resume_begin_ex(x0, y0, stepx, stepy)) {
                case Heightmap_Resume_Ok:
                    start = live->count;
                    break;
                case Heightmap_Resume_Geometry:
                    hm_report_msg("HM: resume refused - the probe area changed since the stopped run; the stored map describes the old area, re-probe from scratch", Message_Error);
                    return;
                default:
                    hm_report_msg("HM: nothing to resume - starting a new map", Message_Info);
                    start = 0;
                    break;
            }
        } else {
            hm_report_msg("HM: nothing to resume - starting a new map", Message_Info);
            start = 0;
        }
    }

    hm_map_keep_next = false;                // a new map is this setup's, not the last tool's

    if(start == 0 && !heightmap_begin(n, x0, y0, stepx, stepy)) {
        hm_report_msg("HM: cannot start probing", Message_Error);
        return;
    }

    /* The operator's Z0 in machine coordinates. With the floor gone it feeds only the log and
       the resume path - never a probe target and never a surface measurement (D1, D4). */
    hm_zero_mz = gc_get_offset(Z_AXIS, false);

    /* Row 1 + the flight record's entry (design §5/§4, guard L9): a new logging run begins
       exactly here - after the preconditions, so the lines before it belong to the attempt
       that checked them - and the record starts on this run's own numbers. */
    lg_run_begin();
    hm_cut_events = 0;
    rec = lg_record_run();
    lg_record_reset(rec);
    t_run = esp_timer_get_time();
    rec->n = n;
    rec->x0 = x0;
    rec->y0 = y0;
    rec->step = stepx;                      // the record carries one step; x is the reference
    rec->z0_mz = hm_zero_mz;
    rec->travel = HEIGHTMAP_PROBE_TRAVEL_MM;
    rec->ref_mz = hm_ref_mz;                // until a touch: whatever an earlier point left
    rec->floor_mz = hm_floor_mz;

    LG_I(LG_MOD_HMRUN, "start n=%u area x0=%.3f y0=%.3f step=%.3fx%.3f size=%.2fx%.2f z0=%.3f travel=%.2f grid clr=%.2f reach=%.2f fast=%.0f slow=%.0f %s",
         (unsigned)n, (double)x0, (double)y0, (double)stepx, (double)stepy,
         (double)sizex, (double)sizey, (double)hm_zero_mz,
         (double)HEIGHTMAP_PROBE_TRAVEL_MM, (double)HEIGHTMAP_GRID_CLEARANCE_MM, (double)HEIGHTMAP_GRID_TRAVEL_MM,
         (double)HEIGHTMAP_PROBE_FEED_MMPM, (double)HEIGHTMAP_PROBE_SLOW_MMPM,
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
        bool touched = hm_probe_z(hm_floor_mz, HEIGHTMAP_PROBE_TRAVEL_MM, &machine_z);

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
           probe has already run, so this is a retract. A touch leaves the first grid point
           HEIGHTMAP_GRID_CLEARANCE_MM above the surface (its search reaches 1 mm past it); a miss
           goes back up the whole reference travel, i.e. to where the run started (0..6 mm above
           Z0), and the first point then searches with the reference travel. */
        if(!hm_move_up(touched ? HEIGHTMAP_GRID_CLEARANCE_MM : HEIGHTMAP_PROBE_TRAVEL_MM, 300.0f)) {
            why = touched ? "retract after the reference probe rejected"
                          : "retract after the missed reference probe rejected";
            fail = touched ? LG_FAIL_REF_RETRACT : LG_FAIL_REF_RETRACT_MISS;
            goto failed;
        }
        if(!touched)
            LG_I(LG_MOD_PROBE, "ref: retracted %.2f mm after the miss - the first point starts clear",
                 (double)HEIGHTMAP_PROBE_TRAVEL_MM);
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

    /* Serpentine walk (hm_step_cell): k is the PROBE step, (ix, iy) the grid cell it lands on.
       Resume, the logs and the record count in k; only the map is addressed by (ix, iy). */
    for(unsigned k = start; k < (unsigned)n * n; k++) {

        hm_step_cell(k, n, &ix, &iy);

        {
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
                /* The first point of a run starts from wherever the run began (a resume reuses its
                   reference without probing, so the head may be up to 6 mm above Z0): it gets the
                   reference reach. Every later point starts HEIGHTMAP_GRID_CLEARANCE_MM above the
                   touch before it and gets the short grid reach. */
                const float reach = (k == start || !ref_ok) ? HEIGHTMAP_PROBE_TRAVEL_MM : HEIGHTMAP_GRID_TRAVEL_MM;
                if(!hm_probe_z(hm_floor_mz, reach, &machine_z)) {
                    /* No contact (or touches that disagree) is a FAULT: the sweep ABORTS. */
                    why = hm_probe_why ? hm_probe_why : "no contact at a grid point";
                    LG_W(LG_MOD_HMRUN, "pt %u/%u NO CONTACT - sweep aborted: %s", k + 1u, (unsigned)(n * n), why);
                    fail = LG_FAIL_NO_CONTACT_TRAVEL;
                    goto failed;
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
                         k + 1u, (unsigned)(n * n), (double)before, (double)machine_z,
                         (double)(machine_z - hm_ref_mz), (unsigned)pt_ms);

                    if(pi < LG_REC_POINTS) {              /* the record stores this attempt's points */
                        rec->pt[pi].touch_mz = machine_z;
                        rec->pt[pi].dev = machine_z - hm_ref_mz;
                        rec->pt[pi].ms = pt_ms;
                        rec->pt[pi].result = (uint8_t)hm_last_probe;
                        pi++;
                    }
                    rec->count = (uint16_t)(k + 1u);   /* map total, resume included */
                }
            }

            if(!heightmap_add_point(ix, iy, machine_z)) {
                why = "invalid probe value";
                fail = LG_FAIL_BAD_VALUE;
                goto failed;
            }

            snprintf(hm_msg_buf, sizeof(hm_msg_buf), "HM: point %u/%u (%.2f,%.2f) z=%.3f",
                      k + 1u, (unsigned)(n * n),
                      (double)(x0 + stepx * (float)ix), (double)(y0 + stepy * (float)iy),
                      (double)machine_z);
            report_message(hm_msg_buf, Message_Info);

            // Retract after each point so the next traverse is above the surface. Relative:
            // HEIGHTMAP_GRID_CLEARANCE_MM up from where the probe stopped, no offset in the arithmetic.
            if(!hm_move_up(HEIGHTMAP_GRID_CLEARANCE_MM, 300.0f)) {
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

    /* The map's zero is the Z0 this run was probed under (the wizard's centre probe, same spot
       as the centre cell), not the centre cell's own later touch: the cut's depth is then
       "Z0 + offset" with both from ONE measurement, and the scatter between two touches of the
       same spot (0.01..0.03 mm seen) no longer shifts every cut. The centre cell now shows its
       real difference from Z0 instead of 0.000. */
    {
        float centre = heightmap_get()->ref_z;
        if(heightmap_set_reference(hm_zero_mz))
            LG_I(LG_MOD_HMRUN, "map zero = run Z0 %.4f (centre cell %.4f, %+.4f)",
                 (double)hm_zero_mz, (double)centre, (double)(centre - hm_zero_mz));
    }

    hm = heightmap_get();

    if(hm_cut_events)
        LG_W(LG_MOD_HMRUN, "run had %lu cut-short moves (each logged above, each retried)", (unsigned long)hm_cut_events);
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

        if(hm_cut_events)
            LG_W(LG_MOD_HMRUN, "run had %lu cut-short moves before it failed", (unsigned long)hm_cut_events);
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
    heightmap_init();          // mirror X starts OFF on every boot: a per-boot test switch, not stored

    lg_init();                 // the logger boots with the plugin that uses it most (design §11)

    memcpy(&hm_user_mcode, &grbl.user_mcode, sizeof(user_mcode_ptrs_t));

#if CUTTER_COMP_ENABLE
    task_run_on_startup(hm_install_hook, NULL);
#endif
    hm_wco_changed = grbl.on_wco_changed;
    grbl.on_wco_changed = hm_on_wco_changed;

    hm_tool_changed = grbl.on_tool_changed;
    grbl.on_tool_changed = hm_on_tool_changed;

    hm_on_file_open_prev = grbl.on_file_open;
    grbl.on_file_open = hm_file_open;

    grbl.user_mcode.check = hm_mcode_check;
    grbl.user_mcode.validate = hm_mcode_validate;
    grbl.user_mcode.execute = hm_mcode_execute;

    report_plugin("Heightmap", "0.1");
}

#endif // HEIGHTMAP_ENABLE
