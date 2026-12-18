/*
  host test for the GATE (main/lg.h's expansion, design §1) - the one claim a green
  build can otherwise lie about (plan F8): with a plain wrapper macro every argument of
  every disabled line is still evaluated (%f on a machine position, a float subtract,
  a vsnprintf). So this file does not look at output alone: it passes arguments that
  LEAVE A MARK, and counts.

  It supplies its own lg_emit (the firmware's lives in main/lg.c, with the mutex and
  esp_timer, and is not host-compilable) and links only the pure table module, so what
  it measures is exactly the macro - which is what the contract says it is.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_lg_gate.c main/lg_cfg.c main/lg_ring.c -o /tmp/lggate
    /tmp/lggate
*/
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "lg.h"

static int evals, emits;
static char buf[32] = "UNTOUCHED";
static lg_module_t last_mod;
static lg_level_t last_lvl;
static char last_text[128];

static int arg_int (void) { evals++; return 42; }
static const char *arg_str (void) { evals++; strcpy(buf, "TOUCHED"); return buf; }

/* the stub stand-in for main/lg.c's emit: counts, remembers, and feeds the real ring
   so "the ring stays empty" is observable too */
void lg_emit (lg_module_t mod, lg_level_t lvl, const char *fmt, ...)
{
    va_list ap;
    lg_line_t line;

    emits++;
    last_mod = mod;
    last_lvl = lvl;

    memset(&line, 0, sizeof(line));
    line.ts_ms = (uint32_t)emits;
    line.run = lg_run_id();
    line.mod = (uint8_t)mod;
    line.lvl = (uint8_t)lvl;
    va_start(ap, fmt);
    vsnprintf(line.text, sizeof(line.text), fmt, ap);
    va_end(ap);
    snprintf(last_text, sizeof(last_text), "%s", line.text);

    lg_ring_add(&line);
}

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

static size_t ring_lines_with (const char *needle)
{
    lg_line_t l;
    size_t i, n = 0;

    for(i = 0; i < lg_ring_count(); i++)
        if(lg_ring_get(i, &l) && strstr(l.text, needle))
            n++;

    return n;
}

int main (void)
{
    char jbuf[4096];

    lg_ring_clear();

    /* a module at warn: info and debug lines must evaluate NOTHING - not the int
       producer, not the string producer that would write the controlled buffer */
    lg_set(LG_MOD_PROBE, true, LG_LVL_WARN);

    evals = emits = 0;
    strcpy(buf, "UNTOUCHED");

    LG_I(LG_MOD_PROBE, "i %d %s", arg_int(), arg_str());
    LG_D(LG_MOD_PROBE, "d %d %s", arg_int(), arg_str());

    CHECK(evals == 0 && !strcmp(buf, "UNTOUCHED") && emits == 0 &&
          lg_ring_count() == 0 && lg_drops() == 0,
          "gate: a disabled module evaluated %d of 4 arguments (buffer %s, %d lg_emit calls, ring \"%s\", drops %u)",
          evals, buf, emits, lg_ring_count() ? "…" : "[]", (unsigned)lg_drops());

    /* err and warn DO fire - two calls, exactly two lines, in order */
    LG_E(LG_MOD_PROBE, "e %d %s", arg_int(), arg_str());
    LG_W(LG_MOD_PROBE, "w %d %s", arg_int(), arg_str());

    CHECK(evals == 4 && emits == 2 && lg_ring_count() == 2,
          "gate: err and warn still fire on a warn module (%d lg_emit calls, %u lines)",
          emits, (unsigned)lg_ring_count());

    /* raising the level adds EXACTLY one line, with the right mod/lvl/text */
    {
        size_t before = lg_ring_count();

        lg_set(LG_MOD_PROBE, true, LG_LVL_DEBUG);
        LG_D(LG_MOD_PROBE, "d %d %s", arg_int(), arg_str());

        CHECK(lg_ring_count() - before == 1 && emits == 3 &&
              last_mod == LG_MOD_PROBE && last_lvl == LG_LVL_DEBUG &&
              !strcmp(last_text, "d 42 TOUCHED"),
              "gate: one enabled debug line emits exactly one line (%u call, +%u lines, lvl %u, text \"%s\")",
              emits, (unsigned)(lg_ring_count() - before), (unsigned)last_lvl, last_text);
    }

    /* off beats the level: on=0 silences all four macros, arguments unevaluated */
    {
        size_t before = lg_ring_count();

        evals = 0;
        lg_set(LG_MOD_PROBE, false, LG_LVL_DEBUG);
        LG_E(LG_MOD_PROBE, "x %d", arg_int());
        LG_W(LG_MOD_PROBE, "x %d", arg_int());
        LG_I(LG_MOD_PROBE, "x %d", arg_int());
        LG_D(LG_MOD_PROBE, "x %d", arg_int());

        CHECK(evals == 0 && lg_ring_count() == before,
              "gate: off beats the level - lg_set(probe,0,debug) silences all four (%d args evaluated, +%u lines)",
              evals, (unsigned)(lg_ring_count() - before));
    }

    /* a disabled module never touches the ring nor moves drops, even for 1000 calls */
    {
        size_t d0 = lg_drops();
        int i;

        lg_set(LG_MOD_UI, true, LG_LVL_ERR);
        for(i = 0; i < 1000; i++)
            LG_D(LG_MOD_UI, "never %d %s", arg_int(), arg_str());

        CHECK(ring_lines_with("never") == 0 && lg_drops() == d0 && evals == 0,
              "gate: 1000 disabled debug calls leave the ring, the drop count and 0 argument marks (evals %d)",
              evals);
    }

    lg_hmlog_json(jbuf, sizeof(jbuf), NULL);
    CHECK(!strcmp(jbuf, "[\"e 42 TOUCHED\",\"w 42 TOUCHED\",\"d 42 TOUCHED\"]"),
          "gate: the ring holds exactly the three enabled lines, in order: %s", jbuf);

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
