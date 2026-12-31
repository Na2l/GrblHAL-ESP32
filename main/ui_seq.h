/*
  ui_seq.h - the G-code sequences the web UI asks for, owned by the firmware.

  The page used to build G-code strings itself ("G90 G53 G0 Z…", "G91 G38.2 …",
  "G10 L20 P1 Z0"). That put machine motion, work offsets and clearance arithmetic in a
  browser tab: two movers for one action, no single place to test, and every mistake was a
  crash. The page now sends the INTENT (and only the data it owns, e.g. the stored origin or
  a rectangle), and this module turns it into G-code, one line per tick, in the grbl task.
*/
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "ui_seq_plan.h"

/* params, by sequence:
     CLEARANCE   none
     PROBE_Z     dist_mm, feed_mm_min
     TRACE       x0, y0, x1, y1            (work coordinates)
     BIT_LIFT    mm
     WCS_RETURN  x, y, z                   (MACHINE coordinates of the stored origin) */
void ui_seq_start (ui_seq_id_t id, const float *params, unsigned n);
void ui_seq_cancel (void);
typedef enum { UI_SEQ_RUNNING = 0, UI_SEQ_DONE, UI_SEQ_FAILED } ui_seq_run_t;

bool ui_seq_active (void);
ui_seq_run_t ui_seq_run_state (void);   // RUNNING while it runs, DONE/FAILED after
bool ui_seq_result_ok (void);           // for probe.z: did it touch?
void ui_seq_cancel (void);
ui_seq_id_t ui_seq_current (void);
const char *ui_seq_name (ui_seq_id_t id);
unsigned ui_seq_step (void);
unsigned ui_seq_steps (void);

/* Next line for the runner. 1 = line ready, 0 = nothing to do in this step (skip it),
   -1 = the sequence is finished. Read-only: call ui_seq_commit() after the line was
   accepted by grbl.enqueue_gcode(). */
int ui_seq_peek (char *line, size_t len);
/* machine Z of the last successful probe contact (the surface as the machine saw it) */
float ui_seq_probe_contact_mz (void);
bool  ui_seq_probe_contact_ok (void);

void ui_seq_commit (void);
