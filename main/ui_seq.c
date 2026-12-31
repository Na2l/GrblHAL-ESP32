/*
  ui_seq.c - see ui_seq.h. One line per call, built from the live machine state.

  Every sequence here is bounded: it clamps Z to the homed position, it works from work Z0
  (which IS the probed surface by definition), and it never guesses a height from a file.
*/

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui_seq.h"

#include "grbl/driver_opts.h"

#include "lg.h"
#include "grbl/gcode.h"
#include "grbl/grbl.h"
#include "grbl/settings.h"
#include "grbl/system.h"
#include "grbl/report.h"

static struct {
    ui_seq_id_t id;
    unsigned step, total;
    float p[6];
    ui_seq_run_t run;        // DONE until a sequence runs: "running" must never be the default
    bool ok;                 // probe result, latched when the sequence ends
    char last[48];           // the line the last peek produced, for the §5 row-10 log
    int last_r;              // 1 line, 0 skip ("no line"); read by the commit log only
    float touch_a, touch_b;  // probe.z: the two slow touches (machine Z), NAN until latched
} seq = { .run = UI_SEQ_DONE };

void ui_seq_start (ui_seq_id_t id, const float *params, unsigned n)
{
    memset(&seq, 0, sizeof(seq));
    if(id <= UI_SEQ_NONE || id >= UI_SEQ_COUNT)
        return;
    seq.id = id;
    seq.touch_a = seq.touch_b = NAN;
    seq.run = UI_SEQ_RUNNING;
    seq.ok = false;
    seq.total = ui_seq_plan_steps(id);
    for(unsigned i = 0; i < n && i < sizeof(seq.p) / sizeof(seq.p[0]); i++)
        seq.p[i] = params[i];

    /* Row 11: the start of a sequence, with the parameters it was given. */
    LG_I(LG_MOD_SEQ, "seq start %s p0=%.2f p1=%.2f p2=%.2f", ui_seq_plan_name(id),
         (double)seq.p[0], (double)seq.p[1], (double)seq.p[2]);
}

void ui_seq_cancel (void)
{
    seq.ok = false;
    seq.run = UI_SEQ_DONE;
    seq.id = UI_SEQ_NONE;
    seq.step = 0;
    seq.total = 0;
}
bool ui_seq_active (void) { return seq.id != UI_SEQ_NONE; }
ui_seq_id_t ui_seq_current (void) { return seq.id; }
ui_seq_run_t ui_seq_run_state (void) { return seq.id == UI_SEQ_NONE ? seq.run : UI_SEQ_RUNNING; }
bool ui_seq_result_ok (void) { return seq.ok; }
const char *ui_seq_name (ui_seq_id_t id) { return ui_seq_plan_name(id); }
unsigned ui_seq_step (void) { return seq.step; }
unsigned ui_seq_steps (void) { return seq.total; }

int ui_seq_peek (char *line, size_t len)
{
    ui_seq_state_t s;
    char text[48];
    int r;

    if(seq.id == UI_SEQ_NONE || seq.step >= seq.total)
        return -1;

    s.mz = (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;
    s.wco_z = gc_get_offset(Z_AXIS, false);
    s.home_z = sys.home_position[Z_AXIS];
    s.z_homed = (sys.homed.mask & bit(Z_AXIS)) != 0;
    s.fully_homed = (sys.homed.mask & sys.homing.mask) == sys.homing.mask;
    s.probe_found = sys.flags.probe_succeeded != 0;

    /* probe.z: latch each slow touch (machine Z of the contact) right after it ran - the planner
       says when (ui_seq_plan_latch). Idempotent: the tick only peeks while the machine is Idle,
       and sys.probe_position does not change until the next probe. */
    switch(ui_seq_plan_latch(seq.id, seq.step)) {
        case 1: seq.touch_a = s.probe_found ? (float)sys.probe_position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm : NAN; break;
        case 2: seq.touch_b = s.probe_found ? (float)sys.probe_position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm : NAN; break;
        default: break;
    }
    s.touch_a = seq.touch_a;
    s.touch_b = seq.touch_b;

    r = ui_seq_plan(seq.id, seq.step, &s, seq.p, text, sizeof(text));
    if(r > 0)
        snprintf(line, len, "%s", text);

    seq.last_r = r;                       /* remembered for the commit log (row 10) */
    snprintf(seq.last, sizeof(seq.last), "%s", text);

    return r;
}

/* The machine Z of the last successful probe contact. The page stores THIS as the saved
   origin; doing clearance arithmetic on a post-retract position in JS is how the origin
   ended up 2x clearance above the copper. */
static float seq_probe_mz;
static bool seq_probe_ok;
float ui_seq_probe_contact_mz (void) { return seq_probe_mz; }
bool  ui_seq_probe_contact_ok (void) { return seq_probe_ok; }

void ui_seq_commit (void)
{
    if(seq.id == UI_SEQ_NONE)
        return;

    /* step index 6 is the G10 that makes the AVERAGE of the two slow touches the surface:
       remember that height, in machine Z - it is what Z0 was set to. */
    if(seq.id == UI_SEQ_PROBE_Z && seq.step == 6 && seq.last_r > 0) {
        seq_probe_mz = 0.5f * (seq.touch_a + seq.touch_b);
        seq_probe_ok = true;
        LG_I(LG_MOD_PROBE, "z0 touches %.4f %.4f -> z0 %.4f (spread %.4f)", (double)seq.touch_a,
             (double)seq.touch_b, (double)seq_probe_mz, (double)fabsf(seq.touch_a - seq.touch_b));
    }
    if(seq.id == UI_SEQ_PROBE_Z && seq.step == 6 && seq.last_r == 0 && !isnan(seq.touch_a)) {
        LG_W(LG_MOD_PROBE, "z0 NOT set: slow touches %.4f %.4f %s", (double)seq.touch_a, (double)seq.touch_b,
             isnan(seq.touch_b) ? "(second missed)" : "disagree by more than the tolerance");
        report_message(isnan(seq.touch_b) ? "Z0 not set: the second slow touch found no contact"
                                          : "Z0 not set: the two slow touches disagree - clean the copper/tip and probe again",
                       Message_Warning);
    }

    /* Row 10: this step, by name and number, and the line it produced - or "no line"
       for a step the planner skipped (a conditional retract). */
    LG_I(LG_MOD_SEQ, "%s step %u/%u: %s", ui_seq_plan_name(seq.id), (unsigned)(seq.step + 1),
         (unsigned)seq.total, seq.last_r > 0 ? seq.last : "no line");

    if(++seq.step >= seq.total) {
        {
            ui_seq_state_t z = { .touch_a = seq.touch_a, .touch_b = seq.touch_b };
            seq.ok = seq.id == UI_SEQ_PROBE_Z && ui_seq_plan_zero_ok(&z);   // Z0 was actually set
        }
        seq.run = (seq.id == UI_SEQ_PROBE_Z && !seq.ok) ? UI_SEQ_FAILED : UI_SEQ_DONE;
        seq.id = UI_SEQ_NONE;
        seq.step = 0;
    }
}
