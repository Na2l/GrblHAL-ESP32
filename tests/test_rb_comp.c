/*
  Host test for the Phase B compensation-decision seam (card pb, requirement R7):
  compensation failures must be visible, never silent.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_rb_comp.c main/heightmap.c main/heightmap_math.c -lm -o /tmp/rbcomp
    /tmp/rbcomp

  The seam under test (tests/plan/RB_plan.md, section R7 - the developer, card tb,
  implements exactly these):

    main/heightmap_math.h / .c:
      #define HM_COMP_LIMIT_MM 5.0f
      typedef enum { Hm_Comp_Apply = 0, Hm_Comp_Skip_NaN, Hm_Comp_Skip_Large }
          hm_comp_decision_t;
      hm_comp_decision_t hm_comp_decide (bool offset_ok, float offset_mm);

    main/heightmap.h / .c:
      void heightmap_skip_note (hm_comp_decision_t decision);  // counts Skip decisions only
      uint32_t heightmap_skip_count (void);
      void heightmap_skip_reset (void);

  PINNED semantics (RB_plan.md R7): a move's offset is applied only when the surface
  lookup succeeded (offset_ok) AND the offset is finite AND |offset| < HM_COMP_LIMIT_MM
  (5 mm, the limit hm_mc_line already used). Every other case is a fail-open SKIP the
  per-job counter records; an applied move is never counted as a skip. Moves with no
  map in effect are not the decision's business - the plugin only consults the seam
  when compensation applies.

  Like test_rb_resume.c this file references the seam WITHOUT declaring it: on the
  current tree it must fail to COMPILE with missing-symbol errors naming the seam -
  the expected pre-fix failure, a missing-symbol failure of the E0432/E0433 class,
  never a type error or a crash.
*/
#include <math.h>
#include <stdio.h>

#include "heightmap.h"
#include "heightmap_math.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

int main (void)
{
    /* ---- the decision table: apply vs fail-open skip ------------------------- */

    /* the surface lookup failed (no map value, extrapolation refused, ...) */
    CHECK(hm_comp_decide(false, 0.0f) == Hm_Comp_Skip_NaN,
          "decision: a failed surface lookup skips (counted)");

    /* the lookup succeeded but produced no usable number */
    CHECK(hm_comp_decide(true, NAN) == Hm_Comp_Skip_NaN,
          "decision: a NaN offset skips (counted)");
    CHECK(hm_comp_decide(true, INFINITY) == Hm_Comp_Skip_NaN,
          "decision: a +inf offset skips (counted)");
    CHECK(hm_comp_decide(true, -INFINITY) == Hm_Comp_Skip_NaN,
          "decision: a -inf offset skips (counted)");

    /* plausible-looking but implausible magnitude: the limit is >=, matching the
       fabsf(offset) < 5.0f condition the hook has always used */
    CHECK(HM_COMP_LIMIT_MM == 5.0f, "decision: the implausibility limit is 5.0 mm");
    CHECK(hm_comp_decide(true, HM_COMP_LIMIT_MM) == Hm_Comp_Skip_Large,
          "decision: |offset| == the limit skips (counted)");
    CHECK(hm_comp_decide(true, -HM_COMP_LIMIT_MM) == Hm_Comp_Skip_Large,
          "decision: -|offset| == the limit skips (counted)");
    CHECK(hm_comp_decide(true, HM_COMP_LIMIT_MM + 1.0f) == Hm_Comp_Skip_Large,
          "decision: |offset| beyond the limit skips (counted)");

    /* plausible: applied */
    CHECK(hm_comp_decide(true, 4.99f) == Hm_Comp_Apply,
          "decision: a plausible offset just under the limit applies");
    CHECK(hm_comp_decide(true, -4.99f) == Hm_Comp_Apply,
          "decision: a negative plausible offset applies");
    CHECK(hm_comp_decide(true, 0.0f) == Hm_Comp_Apply,
          "decision: a zero offset applies");
    CHECK(hm_comp_decide(true, 0.123f) == Hm_Comp_Apply,
          "decision: the typical probed deviation applies");

    /* ---- the per-job fail-open counter --------------------------------------- */
    heightmap_skip_reset();
    CHECK(heightmap_skip_count() == 0u, "counter: starts at zero");

    heightmap_skip_note(Hm_Comp_Skip_NaN);
    heightmap_skip_note(Hm_Comp_Skip_Large);
    heightmap_skip_note(Hm_Comp_Apply);              // an applied move is never a skip
    CHECK(heightmap_skip_count() == 2u,
          "counter: only the two skip decisions count (got %u)", (unsigned)heightmap_skip_count());

    heightmap_skip_note(Hm_Comp_Skip_NaN);
    heightmap_skip_note(Hm_Comp_Skip_NaN);
    CHECK(heightmap_skip_count() == 4u,
          "counter: repeated skips accumulate (got %u)", (unsigned)heightmap_skip_count());

    heightmap_skip_reset();
    CHECK(heightmap_skip_count() == 0u,
          "counter: the reset zeroes it - skips are counted per job (got %u)",
          (unsigned)heightmap_skip_count());

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}