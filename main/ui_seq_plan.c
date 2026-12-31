/*
  ui_seq_plan.c - the decision half of the sequences. Pure: no grbl, no globals, so the
  host test (tests/test_ui_seq.c) runs the same code the firmware runs.
*/

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui_seq_plan.h"

const char *ui_seq_plan_name (ui_seq_id_t id)
{
    switch(id) {
        case UI_SEQ_CLEARANCE:  return "clearance";
        case UI_SEQ_PROBE_Z:    return "probe.z";
        case UI_SEQ_TRACE:      return "trace";
        case UI_SEQ_BIT_LIFT:   return "bit.lift";
        case UI_SEQ_WCS_RETURN: return "wcs.return";
        case UI_SEQ_MOVE_CENTER: return "move.center";
        case UI_SEQ_TUNE:       return "tune";
        default:                return "idle";
    }
}

unsigned ui_seq_plan_steps (ui_seq_id_t id)
{
    switch(id) {
        case UI_SEQ_CLEARANCE:  return 1;
        case UI_SEQ_PROBE_Z:    return 9;
        case UI_SEQ_TRACE:      return 6;
        case UI_SEQ_BIT_LIFT:   return 1;
        case UI_SEQ_WCS_RETURN: return 5;
        case UI_SEQ_MOVE_CENTER: return 1;
        case UI_SEQ_TUNE:       return 2;
        default:                return 0;
    }
}

int ui_seq_plan_latch (ui_seq_id_t id, unsigned step)
{
    if(id != UI_SEQ_PROBE_Z)
        return 0;
    return step == 3 ? 1 : (step == 5 ? 2 : 0);    // after slow touch 1 (step 2) / 2 (step 4)
}

bool ui_seq_plan_zero_ok (const ui_seq_state_t *s)
{
    return !isnan(s->touch_a) && !isnan(s->touch_b) && fabsf(s->touch_a - s->touch_b) <= PROBE_TOL_MM;
}

/* Machine Z of the clearance: work 0 is the surface, so the offset + the clearance. */
static float clearance_machine (const ui_seq_state_t *s)
{
    float target = s->wco_z + PCB_CLEARANCE_MM;

    if(s->z_homed && target > s->home_z)
        target = s->home_z;

    return target;
}

int ui_seq_plan (ui_seq_id_t id, unsigned step, const ui_seq_state_t *s,
                 const float *p, char *line, size_t len)
{
    if(s == NULL || p == NULL || line == NULL || len == 0)
        return -1;
    if(step >= ui_seq_plan_steps(id))
        return -1;

    line[0] = '\0';

    switch(id) {

        case UI_SEQ_CLEARANCE: {
            float target = clearance_machine(s);
            if(s->mz >= target - 0.02f)
                return 0;                                  // already clear: no move
            snprintf(line, len, "G90 G53 G0 Z%.3f F300", (double)target);
            return 1;
        }

        case UI_SEQ_PROBE_Z:
            /* The SAME touch recipe as every heightmap grid point (motion_defaults.h): a fast find,
               then two slow touches from PROBE_BACKOFF_MM above it, and Z0 = their AVERAGE, only
               when they agree within PROBE_TOL_MM. Z0 and the map are measured the same way.
               Every move is relative (G91) and follows a touch, so nothing depends on a guessed
               height; any miss skips the rest and nothing is zeroed. */
            switch(step) {
                case 0:
                    /* Fast find: relative from here, G38.3 so a miss is information instead of
                       ALARM:5. The depth is the machine's search window (UI_PROBE_SEARCH_MM). */
                    snprintf(line, len, "G91 G38.3 Z-%.3f F%.0f", (double)UI_PROBE_SEARCH_MM,
                             (double)(p[0] > 0.0f ? p[0] : 50.0f));
                    return 1;
                case 1:
                case 3:
                    if(!s->probe_found)
                        return 0;                          // the touch before missed: stop touching
                    snprintf(line, len, "G91 G0 Z%.3f F300", (double)PROBE_BACKOFF_MM);
                    return 1;
                case 2:
                case 4:
                    if(!s->probe_found)
                        return 0;
                    snprintf(line, len, "G91 G38.3 Z-%.3f F%.0f", (double)PROBE_SLOW_REACH, (double)PROBE_SLOW_MMPM);
                    return 1;
                case 5:
                    snprintf(line, len, "G90");
                    return 1;
                case 6:
                    /* Zero on the AVERAGE of the two slow touches, written relative to where the
                       head is now - never on a miss, never on touches that disagree. */
                    if(!ui_seq_plan_zero_ok(s))
                        return 0;
                    snprintf(line, len, "G10 L20 P1 Z%.4f", (double)(s->mz - 0.5f * (s->touch_a + s->touch_b)));
                    return 1;
                case 7:
                    if(!ui_seq_plan_zero_ok(s)) {
                        /* nothing zeroed. A slow touch made contact -> the head is AT the surface:
                           up by the clearance. Otherwise (a miss) up by the search window. */
                        snprintf(line, len, "G91 G0 Z%.3f F300",
                                 (double)(isnan(s->touch_a) ? UI_PROBE_SEARCH_MM : PCB_CLEARANCE_MM));
                        return 1;
                    }
                    {
                        float target = clearance_machine(s);
                        if(s->mz >= target - 0.02f)
                            return 0;
                        snprintf(line, len, "G90 G53 G0 Z%.3f F300", (double)target);
                        return 1;
                    }
                default:
                    snprintf(line, len, "G90");
                    return 1;
            }

        case UI_SEQ_TRACE: {
            /* X/Y only: the box from the corner nearest the origin, ROUND it (0,1,3,2 - not
               0,1,2,3, which walks the diagonal and draws a bowtie), back to that corner,
               then to the origin the operator zeroed at. -1 = the origin.
               Corner bits: 1 = x1, 2 = y1, so 0=(x0,y0) 1=(x1,y0) 2=(x0,y1) 3=(x1,y1). */
            static const int path[6] = { 0, 1, 3, 2, 0, -1 };
            int corner = path[step];
            float x = corner < 0 ? 0.0f : ((corner & 1) ? p[2] : p[0]);
            float y = corner < 0 ? 0.0f : ((corner & 2) ? p[3] : p[1]);
            snprintf(line, len, "G90 G1 X%.3f Y%.3f F1500", (double)x, (double)y);
            return 1;
        }

        case UI_SEQ_BIT_LIFT: {
            float target = s->mz + fabsf(p[0] > 0.0f ? p[0] : PCB_CLEARANCE_MM);
            if(s->z_homed && target > s->home_z)
                target = s->home_z;
            if(target - s->mz < 0.05f)
                return 0;                                  // already at the top
            snprintf(line, len, "G90 G53 G0 Z%.3f F300", (double)target);
            return 1;
        }

        case UI_SEQ_WCS_RETURN:
            switch(step) {
                case 0:
                    snprintf(line, len, "%s", s->fully_homed ? "$HZ" : "$H");
                    return 1;
                case 1:
                    snprintf(line, len, "G90 G53 G0 X%.3f Y%.3f", (double)p[0], (double)p[1]);
                    return 1;
                case 2:
                    snprintf(line, len, "G90 G10 L20 P1 X0 Y0");
                    return 1;
                case 3:
                    if(isnan(p[2]))
                        return 0;                          // origin saved without a Z
                    snprintf(line, len, "G90 G10 L20 P1 Z%.3f", (double)(s->mz - p[2]));
                    return 1;
                default:
                    if(isnan(p[2]))
                        return 0;
                    /* G1, not G0: grbl ignores F on a G0 and this is the only descent.
                       The target is a WORK coordinate, so a wrong Z offset entering the
                       return would turn it into an upward move into the Z top limit (that
                       is the hard-limit alarm). Cap the work target so the machine end
                       can never land above 0.5 mm under the Z home. */
                    float tgt = (float)UI_WCS_FINISH_MM;
                    float cap = s->home_z - 0.5f - s->wco_z;
                    if(tgt > cap)
                        tgt = cap;
                    snprintf(line, len, "G90 G1 Z%.3f F200", (double)tgt);
                    return 1;
            }

        case UI_SEQ_MOVE_CENTER:
            /* X/Y only: to the middle of the probe area at the height the head is already at.
               The operator then jogs down and probes; nothing here guesses a Z. */
            snprintf(line, len, "G90 G0 X%.3f Y%.3f F800", (double)p[0], (double)p[1]);
            return 1;

        case UI_SEQ_TUNE:
            snprintf(line, len, "%s", step == 0 ? "M300 S1046 P200" : "M300 S1568 P260");
            return 1;

        default:
            return -1;
    }
}
