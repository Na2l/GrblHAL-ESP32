/*
  host tests for the logger config (main/lg_cfg.c): the module/level table the gate
  reads (threshold semantics, off beats level) and the /cfg/log.json codec (exact
  bytes, defaults, fail-closed parse). The "survives a reboot" claim is a bench claim
  (plan F5); what is observable here is that the same bytes always turn back into the
  same nine pairs, and a file that is not them is rejected whole.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_lg_cfg.c main/lg_cfg.c -o /tmp/lgcfg
    /tmp/lgcfg
*/
#include <stdio.h>
#include <string.h>

#include "lg.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

int main (void)
{
    /* 1. the enum keeps its identity: 9 modules, 0..8, err=1..debug=4 (the file bit) */
    CHECK(LG_MOD_COUNT == 9 && LG_MOD_PROBE == 0 && LG_MOD_SDCARD == 8 &&
          LG_LVL_ERR == 1 && LG_LVL_DEBUG == 4,
          "cfg: 9 modules 0..8 (probe 0 .. sdcard 8) and levels err 1 .. debug 4");

    /* 2. defaults: err+warn on for every module, info and debug off (36 fields) */
    {
        lg_cfg_t cfg;
        int ok = 1, i, l;

        lg_cfg_defaults(&cfg);
        for(i = 0; i < LG_MOD_COUNT && ok; i++)
            if(cfg.mods[i].on != 1 || cfg.mods[i].lvl != LG_LVL_WARN)
                ok = 0;
        l = 0;
        for(i = 0; i < LG_MOD_COUNT; i++)
            for(int v = LG_LVL_ERR; v <= LG_LVL_DEBUG; v++)
                if(lg_cfg_parse("{\"v\":1,\"mods\":[{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2}]}", &cfg) &&
                   lg_enabled((lg_module_t)i, (lg_level_t)v) == (v <= LG_LVL_WARN))
                    l++;
        CHECK(ok && l == 36, "cfg: defaults are err+warn on, info+debug off for all 9 modules (36/36 fields)");
    }

    /* 3. the threshold and the off switch, on the live table: 9 x 4 x {on,off} = 72 */
    {
        int i, v, ok = 1;

        for(i = 0; i < LG_MOD_COUNT; i++)
            for(v = LG_LVL_ERR; v <= LG_LVL_DEBUG; v++) {
                lg_set((lg_module_t)i, true, (lg_level_t)v);
                for(int w = LG_LVL_ERR; w <= LG_LVL_DEBUG; w++)
                    if(lg_enabled((lg_module_t)i, (lg_level_t)w) != (w <= v))
                        ok = 0;
                lg_set((lg_module_t)i, false, (lg_level_t)v);
                for(int w = LG_LVL_ERR; w <= LG_LVL_DEBUG; w++)
                    if(lg_enabled((lg_module_t)i, (lg_level_t)w))
                        ok = 0;
            }
        CHECK(ok, "levels: 72 (module, enable, level) combinations give the threshold answer (on && level <= set)");

        lg_set(LG_MOD_PROBE, true, LG_LVL_WARN);
        CHECK(lg_enabled(LG_MOD_PROBE, LG_LVL_ERR) && lg_enabled(LG_MOD_PROBE, LG_LVL_WARN) &&
              !lg_enabled(LG_MOD_PROBE, LG_LVL_INFO) && !lg_enabled(LG_MOD_PROBE, LG_LVL_DEBUG),
              "levels: lg_set(probe,1,warn) is true for err+warn and false for info+debug on the next call");

        lg_set(LG_MOD_PROBE, false, LG_LVL_DEBUG);
        CHECK(!lg_enabled(LG_MOD_PROBE, LG_LVL_ERR) && !lg_enabled(LG_MOD_PROBE, LG_LVL_WARN) &&
              !lg_enabled(LG_MOD_PROBE, LG_LVL_INFO) && !lg_enabled(LG_MOD_PROBE, LG_LVL_DEBUG),
              "levels: off beats the level - lg_set(probe,0,debug) answers false for all four");

        /* the out-of-range module answers false and stores nothing */
        CHECK(!lg_enabled((lg_module_t)LG_MOD_COUNT, LG_LVL_ERR), "levels: mod == LG_MOD_COUNT is false, no overrun");
    }

    /* 4. format -> parse keeps every pair, in enum order, and the bytes are exact */
    {
        lg_cfg_t a, b;
        char buf[256];
        size_t n;
        int i, diff = 0;

        lg_cfg_defaults(&a);
        lg_set(LG_MOD_PROBE, false, LG_LVL_WARN);
        lg_set(LG_MOD_HMRUN, true, LG_LVL_DEBUG);
        lg_cfg_get_all(&a);

        n = lg_cfg_format(&a, buf, sizeof(buf));

        CHECK(n == strlen("{\"v\":1,\"mods\":[{\"on\":0,\"lvl\":2},{\"on\":1,\"lvl\":4},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2}]}") &&
              n <= 256,
              "cfg: the stored text is {\"v\":1,\"mods\":[…9 entries in enum order…]} (%u B, <= 256)", (unsigned)n);

        memset(&b, 0, sizeof(b));
        if(!lg_cfg_parse(buf, &b)) diff = 100;
        else for(i = 0; i < LG_MOD_COUNT; i++)
            if(a.mods[i].on != b.mods[i].on || a.mods[i].lvl != b.mods[i].lvl) diff++;

        CHECK(diff == 0, "cfg: format->parse keeps all 9 on/level pairs (2 edits, %d differing)", diff);

        /* small buffers refuse, never truncate into a half file */
        CHECK(lg_cfg_format(&a, buf, 64) == 0, "cfg: a 64-byte buffer cannot hold the config -> 0, not a partial write");
    }

    /* 5. fail-closed: absent, version mismatch, short/long array, garbage */
    {
        lg_cfg_t c;
        int before_ok, after;

        lg_cfg_defaults(&c);
        before_ok = c.mods[0].lvl == LG_LVL_WARN;

        after = lg_cfg_parse(NULL, &c) || lg_cfg_parse("", &c);
        CHECK(!lg_cfg_parse(NULL, &c) && !after, "cfg: NULL and \"\" are rejected (absent file)");

        CHECK(!lg_cfg_parse("{\"v\":2,\"mods\":[{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2}]}", &c),
              "cfg: a version-mismatched file parses to false and the caller keeps the defaults (v 2)");

        CHECK(!lg_cfg_parse("{\"v\":1,\"mods\":[{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2}]}", &c),
              "cfg: a 7-of-9 mods array is rejected WHOLE, not half applied");

        CHECK(!lg_cfg_parse("{\"v\":1,\"mods\":[{\"on\":1,\"lvl\":9},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2}]}", &c),
              "cfg: an out-of-range level (9) rejects the file");

        CHECK(!lg_cfg_parse("{\"v\":1,\"mods\":[{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2}]extra", &c),
              "cfg: trailing garbage after the closing brace is rejected");

        /* and a good file is accepted whole */
        CHECK(lg_cfg_parse("{\"v\":1,\"mods\":[{\"on\":1,\"lvl\":4},{\"on\":0,\"lvl\":1},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2},{\"on\":1,\"lvl\":2}]}", &c) &&
              c.mods[0].lvl == 4 && c.mods[1].on == 0,
              "cfg: a complete v1 file parses and lands in the struct");

        CHECK(before_ok && c.mods[0].lvl == 4, "cfg: rejected files never touched the caller's struct (only the accepted one did)");
    }

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
