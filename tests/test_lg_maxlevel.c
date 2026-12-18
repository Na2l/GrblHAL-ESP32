/*
  LOG_MAX_LEVEL evidence (design §7, plan L14) without a board: this TU is compiled
  three times (-DLOG_MAX_LEVEL=4, =2, =0) by tests/run_host_tests.sh, and the number
  of marker strings that survive in the OBJECT FILE is the measurement. At 0 and at 2
  the info/debug macros compile to nothing (design §7: "with 0 ... only err/warn
  strings remain in the image"); at 4 all four exist.

  It is compiled with -c only: no main, no link, no lg_enabled needed.
*/
#include "lg.h"

void test_lg_maxlevel (void)
{
    LG_E(LG_MOD_UI, "LGMARKERR %d", 1);
    LG_W(LG_MOD_UI, "LGMARKWARN %d", 2);
    LG_I(LG_MOD_UI, "LGMARKINFO %d", 3);
    LG_D(LG_MOD_UI, "LGMARKDEBUG %d", 4);
}
