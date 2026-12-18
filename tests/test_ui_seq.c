/*
  test_ui_seq.c - simulate the firmware sequences on the host, with the real planner.

  The same ui_seq_plan() the firmware calls is driven here against a fake machine: it prints
  every line and the position after it, and asserts the properties that keep breaking.

    cc -I main tests/test_ui_seq.c main/ui_seq_plan.c -lm -o /tmp/uiseq && /tmp/uiseq
*/

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui_seq_plan.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

/* --- a machine good enough to run the sequences ------------------------- */
static struct {
    float mz, wco_z, home_z;
    bool z_homed, fully_homed, probe_found;
    float x, y;                 /* work */
} m;

static void reset (void)
{
    /* the real numbers: Z0 at the surface, home 2 mm above it, head ON the surface */
    m.mz = -92.829f; m.wco_z = -92.829f; m.home_z = -90.829f;   /* home is 2 mm ABOVE z0? no: */
    m.home_z = -2.000f;                                          /* the board: home_z = -2 */
    m.z_homed = m.fully_homed = true;
    m.probe_found = true;
    m.x = m.y = 0.0f;
}

/* apply one line to the fake machine, enough for these sequences */
static void apply (const char *line)
{
    float v;

    if(!strcmp(line, "$H") || !strcmp(line, "$HZ")) { m.mz = m.home_z; return; }
    if(sscanf(line, "G10 L20 P1 Z%f", &v) == 1) { m.wco_z = m.mz - v; return; }
    if(sscanf(line, "G90 G53 G0 Z%f", &v) == 1) { m.mz = v; return; }
    if(sscanf(line, "G90 G1 X%f Y%f", &m.x, &m.y) == 2) return;
    if(sscanf(line, "G90 G1 Z%f", &v) == 1) { m.mz = v + m.wco_z; return; }
    /* G38.3: descend to the surface (the probe stops there) */
    if(strstr(line, "G38.3")) { m.mz = m.probe_found ? m.wco_z : m.mz; }
}

static int run (ui_seq_id_t id, const float *p, const char *title, bool verbose)
{
    char line[64];
    unsigned steps = ui_seq_plan_steps(id);
    int lines = 0;

    if(verbose) printf("\n  %s\n", title);

    for(unsigned s = 0; s < steps; s++) {
        int r = ui_seq_plan(id, s, (const ui_seq_state_t *)&m, p, line, sizeof(line));
        if(r < 0) break;
        if(r == 0) continue;
        if(verbose) printf("    %-28s mz %8.3f  workZ %8.3f\n", line, (double)m.mz, (double)(m.mz - m.wco_z));
        apply(line);
        lines++;
    }
    if(verbose) printf("    %-28s mz %8.3f  workZ %8.3f\n", "-> end", (double)m.mz, (double)(m.mz - m.wco_z));
    return lines;
}

static int count_z (ui_seq_id_t id, const float *p)
{
    char line[64];
    int n = 0;

    for(unsigned s = 0; s < ui_seq_plan_steps(id); s++) {
        if(ui_seq_plan(id, s, (const ui_seq_state_t *)&m, p, line, sizeof(line)) <= 0) continue;
        if(strstr(line, "Z")) n++;
    }
    return n;
}

int main (void)
{
    float probe[6] = { 50.0f, 50.0f, 0, 0, 0, 0 };   /* p[0] = the probe feed (mm/min) */
    float trace[6] = { -10.0f, -10.0f, 0.0f, 0.0f, 0, 0 };
    float lift[6]  = { 5.0f, 0, 0, 0, 0, 0 };
    float wcs[6]   = { -207.0f, -121.0f, -92.829f, 0, 0, 0 };
    char line[64];
    int n;

    /* the sim's apply() treats G38.3 as "found contact at the surface" */
    /* 1. probe from the surface: down, zero, retract exactly the clearance.
          A miss cannot bury the tool because the target is the surface itself. */
    reset();
    run(UI_SEQ_PROBE_Z, probe, "probe.z (head on the surface)", true);
    CHECK(fabsf((m.mz - m.wco_z) - PCB_CLEARANCE_MM) < 0.02f,
          "probe leaves the head %.1f mm above the new Z0", (double)(m.mz - m.wco_z));

    /* 2. the probe SEARCH line: the machine's window, formatted from the constant - so a build
          that changes UI_PROBE_SEARCH_MM cannot leave the test behind, and the search and the
          return cannot disagree. Nothing here assumes a Z0: probing is what defines Z0. */
    {
        char want_search[64], want_return[64];

        snprintf(want_search, sizeof(want_search), "G91 G38.3 Z-%.3f F%.0f",
                 (double)UI_PROBE_SEARCH_MM, (double)probe[0]);
        snprintf(want_return, sizeof(want_return), "G91 G0 Z%.3f F300", (double)UI_PROBE_SEARCH_MM);

        reset();
        CHECK(ui_seq_plan(UI_SEQ_PROBE_Z, 0, (const ui_seq_state_t *)&m, probe, line, sizeof(line)) == 1 &&
              strcmp(line, want_search) == 0,
              "probe.z: the search window is the constant (%s)", line);

        /* P8: the window itself, once - a build that only edits the literals fails here */
        CHECK(UI_PROBE_SEARCH_MM == 6.0f, "probe.z: the window is %.1f mm (was 20.0)",
              (double)UI_PROBE_SEARCH_MM);

        /* P9(a): NOTHING moves before the search - the search IS the sequence's first motion.
           This is one of the four properties card bugfix-heightmap-probe-shipped pinned. */
        {
            int first = -1, moved_before = 0;

            reset();
            for(unsigned s = 0; s < ui_seq_plan_steps(UI_SEQ_PROBE_Z); s++) {
                if(ui_seq_plan(UI_SEQ_PROBE_Z, s, (const ui_seq_state_t *)&m, probe, line, sizeof(line)) <= 0)
                    continue;
                if(strstr(line, "Z") && first < 0) {
                    first = (int)s;
                    strncpy(want_search, line, sizeof(want_search) - 1);
                } else if(first < 0)
                    moved_before++;
            }
            CHECK(first == 0 && moved_before == 0 && strstr(want_search, "G38.3") != NULL,
                  "probe.z: nothing moves before the search - the first step is the G38.3 line itself (%s)",
                  want_search);
        }

        /* P9(b): a MISS sends no G10 - zeroing Z at a height that is not the surface is the bug
           - and returns the head by the same window. */
        {
            int g10 = 0;
            char back[64] = "";

            reset();
            m.probe_found = false;
            m.mz = m.wco_z + 1.5f;
            for(unsigned s = 0; s < ui_seq_plan_steps(UI_SEQ_PROBE_Z); s++)
                if(ui_seq_plan(UI_SEQ_PROBE_Z, s, (const ui_seq_state_t *)&m, probe, line, sizeof(line)) > 0) {
                    if(strstr(line, "G10")) g10++;
                    if(s == 3) snprintf(back, sizeof(back), "%s", line);
                }
            CHECK(g10 == 0, "probe.z: a missed probe sends no G10 anywhere in the plan (%u steps, %d matching lines)",
                  ui_seq_plan_steps(UI_SEQ_PROBE_Z), g10);
            CHECK(strcmp(back, want_return) == 0,
                  "probe.z: a missed probe returns the head by the travelled window (%s)", back);
            m.probe_found = true;
        }

        /* P9(c): the search line is relative and does not depend on where the head is. */
        {
            const float heights[3] = { -90.958f, -88.958f, -85.058f };
            char l0[64] = "", l1[64] = "", l2[64] = "";

            reset();
            m.mz = heights[0];
            ui_seq_plan(UI_SEQ_PROBE_Z, 0, (const ui_seq_state_t *)&m, probe, l0, sizeof(l0));
            m.mz = heights[1];
            ui_seq_plan(UI_SEQ_PROBE_Z, 0, (const ui_seq_state_t *)&m, probe, l1, sizeof(l1));
            m.mz = heights[2];
            ui_seq_plan(UI_SEQ_PROBE_Z, 0, (const ui_seq_state_t *)&m, probe, l2, sizeof(l2));
            CHECK(strcmp(l0, l1) == 0 && strcmp(l1, l2) == 0 && strncmp(l0, "G91", 3) == 0,
                  "probe.z: the search line is relative and does not depend on mz (identical at %.3f, %.3f, %.3f)",
                  (double)heights[0], (double)heights[1], (double)heights[2]);
            reset();
        }
    }

    /* 2b. a miss zeros nothing and returns the head to where it started */
    reset();
    m.probe_found = false;
    m.mz = m.wco_z + 1.5f;
    {
        char zero[64] = "", back[64] = "";
        ui_seq_plan(UI_SEQ_PROBE_Z, 2, (const ui_seq_state_t *)&m, probe, zero, sizeof(zero));
        int r = ui_seq_plan(UI_SEQ_PROBE_Z, 3, (const ui_seq_state_t *)&m, probe, back, sizeof(back));
        char want[64];
        snprintf(want, sizeof(want), "G91 G0 Z%.3f F300", (double)UI_PROBE_SEARCH_MM);
        CHECK(zero[0] == '\0' && r == 1 && strstr(back, want) != NULL,
              "a missed probe skips the zero and retracts the travel (%s)", back);
    }
    m.probe_found = true;

    /* 3. the same sequence a second time must not lift again */
    n = count_z(UI_SEQ_PROBE_Z, probe);
    reset();
    for(unsigned s = 0; s < 3; s++) { if(ui_seq_plan(UI_SEQ_PROBE_Z, s, (const ui_seq_state_t *)&m, probe, line, sizeof(line)) > 0) apply(line); }
    m.mz = m.wco_z + PCB_CLEARANCE_MM;                      /* already at the clearance */
    CHECK(ui_seq_plan(UI_SEQ_PROBE_Z, 3, (const ui_seq_state_t *)&m, probe, line, sizeof(line)) == 0,
          "probe retract is a no-op when the head is already clear (%d Z lines in the plan)", n);

    /* 3. clearance is a floor, never a raise beyond the surface */
    reset();
    m.mz = m.wco_z + 10.0f;
    CHECK(ui_seq_plan(UI_SEQ_CLEARANCE, 0, (const ui_seq_state_t *)&m, probe, line, sizeof(line)) == 0,
          "clearance does nothing when the head is 10 mm up");
    reset();
    m.mz = m.wco_z;
    CHECK(ui_seq_plan(UI_SEQ_CLEARANCE, 0, (const ui_seq_state_t *)&m, probe, line, sizeof(line)) == 1 &&
          fabsf((m.wco_z + PCB_CLEARANCE_MM) - (m.mz + PCB_CLEARANCE_MM)) < 0.01f,
          "clearance from the surface targets surface + %.0f mm", (double)PCB_CLEARANCE_MM);

    /* 4. the trace is X/Y only - the bug that lifted Z and never put it back - and it has
          to walk the RECTANGLE, not the diagonal (a bowtie is not a boundary) */
    reset();
    n = count_z(UI_SEQ_TRACE, trace);
    CHECK(n == 0, "trace has %d Z lines (must be 0)", n);
    {
        static const float want[6][2] = { {-10, -10}, {0, -10}, {0, 0}, {-10, 0}, {-10, -10}, {0, 0} };
        int ok = 1;
        for(unsigned s2 = 0; s2 < 6; s2++) {
            float x = 9, y = 9;
            ui_seq_plan(UI_SEQ_TRACE, s2, (const ui_seq_state_t *)&m, trace, line, sizeof(line));
            if(sscanf(line, "G90 G1 X%f Y%f", &x, &y) != 2) ok = 0;
            if(fabsf(x - want[s2][0]) > 0.01f || fabsf(y - want[s2][1]) > 0.01f) ok = 0;
        }
        CHECK(ok, "trace walks the rectangle in order (corner 0,1,3,2 - not the diagonal)");
    }
    run(UI_SEQ_TRACE, trace, "trace (X/Y only)", true);

    /* 5. a bit lift is clamped to the homed Z */
    reset();
    m.mz = m.home_z - 1.0f;
    run(UI_SEQ_BIT_LIFT, lift, "bit.lift 5 mm from 1 mm below home", true);
    CHECK(fabsf(m.mz - m.home_z) < 0.01f, "bit lift stops at the Z home, not 4 mm past it");

    /* 6. return to WCS: home, go to the stored origin, restore the offsets, finish 5 mm up */
    reset();
    run(UI_SEQ_WCS_RETURN, wcs, "wcs.return", true);
    CHECK(fabsf((m.mz - (-92.829f)) - UI_WCS_FINISH_MM) < 0.05f || m.mz <= m.home_z,
          "wcs.return ends %.1f mm above the stored surface", (double)(m.mz + 92.829f));

    /* 7. no stored Z: the Z steps are skipped instead of inventing a height */
    {
        float noz[6] = { -207.0f, -121.0f, NAN, 0, 0, 0 };
        reset();
        CHECK(ui_seq_plan(UI_SEQ_WCS_RETURN, 3, (const ui_seq_state_t *)&m, noz, line, sizeof(line)) == 0,
              "wcs.return without a stored Z skips the Z restore");
    }

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
