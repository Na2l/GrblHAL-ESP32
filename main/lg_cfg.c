/*
  lg_cfg.c - the module/level table the gate reads, and the /cfg/log.json codec.
  Pure (stdlib/stdio only): tests/test_lg_cfg.c and tests/test_lg_gate.c compile it
  on the host. See lg_cfg.h for what this owns and D3 for why it is not in NVS.

  lg_enabled() is "one array load + one compare" (design §1) - the cost of every
  disabled line, paid once per operation, with the line's arguments unevaluated.
*/

#include "lg_cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the live table; defaults until lg_init() says otherwise (boot load, POST /api/log) */
static lg_cfg_t lg_tab = {
    .mods = {
        {1, LG_LVL_WARN}, {1, LG_LVL_WARN}, {1, LG_LVL_WARN},
        {1, LG_LVL_WARN}, {1, LG_LVL_WARN}, {1, LG_LVL_WARN},
        {1, LG_LVL_WARN}, {1, LG_LVL_WARN}, {1, LG_LVL_WARN}
    }
};

bool lg_enabled (lg_module_t mod, lg_level_t lvl)
{
    if((unsigned)mod >= LG_MOD_COUNT)
        return false;

    return lg_tab.mods[mod].on != 0 && (unsigned)lvl <= lg_tab.mods[mod].lvl;
}

void lg_set (lg_module_t mod, bool on, lg_level_t lvl)
{
    if((unsigned)mod >= LG_MOD_COUNT || (unsigned)lvl < LG_LVL_ERR || (unsigned)lvl > LG_LVL_DEBUG)
        return;

    lg_tab.mods[mod].on = on ? 1 : 0;
    lg_tab.mods[mod].lvl = (uint8_t)lvl;
}

void lg_cfg_defaults (lg_cfg_t *cfg)
{
    unsigned i;

    if(cfg == NULL)
        return;

    for(i = 0; i < LG_MOD_COUNT; i++) {
        cfg->mods[i].on = 1;
        cfg->mods[i].lvl = LG_LVL_WARN;     /* err+warn on, info and debug off (design §3) */
    }
}

void lg_cfg_get_all (lg_cfg_t *out)
{
    if(out)
        *out = lg_tab;
}

bool lg_cfg_get (lg_module_t mod, lg_mod_cfg_t *out)
{
    if((unsigned)mod >= LG_MOD_COUNT || out == NULL)
        return false;

    *out = lg_tab.mods[mod];

    return true;
}

/* ---- format ---------------------------------------------------------------- */

size_t lg_cfg_format (const lg_cfg_t *cfg, char *buf, size_t cap)
{
    char tmp[256];
    size_t pos;
    unsigned i;

    if(cfg == NULL || buf == NULL || cap < sizeof(tmp))
        return 0;

    pos = (size_t)snprintf(tmp, sizeof(tmp), "{\"v\":1,\"mods\":[");

    for(i = 0; i < LG_MOD_COUNT; i++)
        pos += (size_t)snprintf(tmp + pos, sizeof(tmp) - pos, "%s{\"on\":%u,\"lvl\":%u}",
                                i ? "," : "", (unsigned)cfg->mods[i].on, (unsigned)cfg->mods[i].lvl);

    pos += (size_t)snprintf(tmp + pos, sizeof(tmp) - pos, "]}");

    if(pos >= cap)
        return 0;

    memcpy(buf, tmp, pos + 1);

    return pos;
}

/* ---- parse (strict, fail-closed) -------------------------------------------- */

static const char *skip_ws (const char *p)
{
    while(*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;

    return p;
}

/* "key":<int>  - accepts the key, then a non-negative integer */
static const char *parse_uint (const char *p, const char *key, unsigned *val)
{
    char pat[16];
    char *end;
    unsigned long v;

    if(snprintf(pat, sizeof(pat), "\"%s\":", key) >= (int)sizeof(pat))
        return NULL;

    if(strncmp(p, pat, strlen(pat)) != 0)
        return NULL;
    p += strlen(pat);

    v = strtoul(p, &end, 10);
    if(end == p || v > 255)
        return NULL;

    *val = (unsigned)v;

    return end;
}

bool lg_cfg_parse (const char *text, lg_cfg_t *cfg)
{
    lg_cfg_t next;
    const char *p;
    unsigned i;

    if(text == NULL || cfg == NULL)
        return false;

    p = skip_ws(text);

    if(strncmp(p, "{\"v\":1,\"mods\":[", 15) != 0)   /* version 1 exactly; anything else is "no config" */
        return false;
    p += 15;

    for(i = 0; i < LG_MOD_COUNT; i++) {
        unsigned on, lvl;

        p = skip_ws(p);
        if(*p != '{')
            return false;                        /* fewer than 9 entries: rejected WHOLE, not half */
        p++;

        p = parse_uint(p, "on", &on);
        if(p == NULL || on > 1)
            return false;
        p = skip_ws(p);
        if(*p != ',')
            return false;
        p++;

        p = parse_uint(p, "lvl", &lvl);
        if(p == NULL || lvl < LG_LVL_ERR || lvl > LG_LVL_DEBUG)
            return false;
        p = skip_ws(p);
        if(*p != '}')
            return false;
        p++;

        next.mods[i].on = (uint8_t)on;
        next.mods[i].lvl = (uint8_t)lvl;

        p = skip_ws(p);
        if(*p == ',')
            p++;
        else if(i != LG_MOD_COUNT - 1)
            return false;                        /* more or fewer than 9 entries */
    }

    p = skip_ws(p);
    if(*p++ != ']' || *p++ != '}' || *skip_ws(p) != '\0')
        return false;

    *cfg = next;                                 /* all or nothing */

    return true;
}
