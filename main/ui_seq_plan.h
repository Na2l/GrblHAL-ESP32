/*
  ui_seq_plan.h - the pure half of the sequence engine (host-testable).

  ui_seq.c reads the machine and runs the lines; everything that *decides* a line lives
  here, so the same code can be simulated on a PC without a controller:

      cc -I main tests/test_ui_seq.c -lm -o /tmp/uiseq && /tmp/uiseq
*/
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* One clearance for the whole firmware (main/motion_defaults.h). The page reads it from the
   controller's poll, so there is no second copy to keep in sync. */
#include "motion_defaults.h"

/* How far a probe SEARCHES for the surface. It is a machine limit: the probe descends this far
   and stops at the first contact, so it must be bigger than the worst gap the operator can leave
   between the tip and the copper - the page tells them to jog to <= 5 mm above the surface, and
   Z0 can be ~0.2 mm off on a warped board, so 5.2 mm is the requirement and 6 leaves 0.8 mm of
   margin. It used to be 20 mm: with the clip off, a probe that found nothing cut the full 20 mm
   at 50 mm/min (24 s) into the work - the same defect as a heightmap miss, one shot instead of
   25. A miss is not an alarm (G38.3) and the head is returned by the same window, so the bound
   costs one attempt, not a broken bit.

   The guidance and the window are a PAIR: if the page's "jog to <=" number moves, this must move
   with it, and tests/test_source_invariants.sh pins the two together. */
#define UI_PROBE_SEARCH_MM  6.0f

/* Where Return-to-WCS finishes, above the stored surface. */
#define UI_WCS_FINISH_MM    5.0f

typedef enum {
    UI_SEQ_NONE = 0,
    UI_SEQ_CLEARANCE,      // Z at the clearance above work Z0 (no-op when already there)
    UI_SEQ_PROBE_Z,        // fast find + 2 slow touches, zero Z on their average, retract
    UI_SEQ_TRACE,          // rectangle in X/Y ONLY
    UI_SEQ_BIT_LIFT,       // raise Z by mm, clamped to home
    UI_SEQ_WCS_RETURN,     // home if needed, go to the stored origin, restore the offsets
    UI_SEQ_MOVE_CENTER,    // X/Y to the probe area centre at the current Z (never moves Z)
    UI_SEQ_TUNE,           // end-of-job notes
    UI_SEQ_COUNT
} ui_seq_id_t;

typedef struct {
    float mz;              // machine Z now
    float wco_z;           // work offset: work 0 IS the probed surface
    float home_z;          // machine Z of home
    bool  z_homed;
    bool  fully_homed;     // X, Y and Z
    bool  probe_found;     // sys.probe_succeeded: did the last probe make contact?
    float touch_a, touch_b; // probe.z: the two slow touches (machine Z), NAN until latched
} ui_seq_state_t;

/* Which slow touch the executor must latch (sys.probe_position Z, or NAN on a miss) BEFORE it
   plans `step`: 1 = touch_a, 2 = touch_b, 0 = none. One rule for the firmware and the host test. */
int ui_seq_plan_latch (ui_seq_id_t id, unsigned step);

/* probe.z zeroes Z only when both slow touches exist and agree within PROBE_TOL_MM. */
bool ui_seq_plan_zero_ok (const ui_seq_state_t *s);

unsigned ui_seq_plan_steps (ui_seq_id_t id);
const char *ui_seq_plan_name (ui_seq_id_t id);

/* 1 = a line, 0 = this step does nothing (skip it), -1 = no such step. */
int ui_seq_plan (ui_seq_id_t id, unsigned step, const ui_seq_state_t *s,
                 const float *p, char *line, size_t len);
