/*
  lg_ring.c - the logger's ring, pure (no ESP-IDF, no FreeRTOS, no filesystem).

  This is main/hm_ring.c grown up (design §11 step 1: hm_ring is folded in and removed):
  the same oldest-first arithmetic it got host-tested for, plus the module/level stamp
  every new line carries, the drop counter, the run id, and the JSON writers the readers
  stream through.

  Locking: none here, on purpose. main/lg.c holds the mutex for the one memcpy of
  lg_ring_add - a lock inside a pure module could not be host tested, and a caller that
  must remember to lock is a caller the guard (LG3) can check.

  `drops` counts what the ring overwrote and is never reset (not by lg_ring_clear, not
  by any reader): a short log must be a visible fact, never a silent gap (design §2).
*/

#include "lg_ring.h"

#include <stdio.h>
#include <string.h>

static lg_line_t lg_ring[LG_RING_LINES];      /* static array, no heap (guard LG3) */
static unsigned lg_head;                      /* next slot to write                */
static size_t lg_count;                       /* slots holding a line              */
static size_t lg_drop_count;                  /* overwritten lines, monotone       */
static uint16_t lg_run;                       /* 0 = "no run"; begin skips it      */

/* ---- the store ------------------------------------------------------------- */

void lg_ring_add (const lg_line_t *line)
{
    lg_line_t *slot;

    if(line == NULL)
        return;

    slot = &lg_ring[lg_head];
    memcpy(slot, line, sizeof(lg_line_t));        /* the single memcpy of the emit path */

    /* A stored line is text[100]: at most 99 characters plus the terminator. Longer is
       kept truncated with a trailing '~' (design §2) - a fact, not an overrun. */
    slot->text[sizeof(slot->text) - 1] = '\0';
    if(strlen(slot->text) > sizeof(slot->text) - 2) {
        slot->text[sizeof(slot->text) - 2] = '~';
        slot->text[sizeof(slot->text) - 1] = '\0';
    }

    lg_head = (lg_head + 1u) % LG_RING_LINES;
    if(lg_count < LG_RING_LINES)
        lg_count++;
    else
        lg_drop_count++;
}

void lg_ring_clear (void)
{
    /* head/count/run, not drops: see the file comment. */
    memset(lg_ring, 0, sizeof(lg_ring));
    lg_head = 0;
    lg_count = 0;
    lg_run = 0;
}

size_t lg_ring_count (void)
{
    return lg_count;
}

bool lg_ring_get (size_t i, lg_line_t *out)
{
    unsigned first;

    if(out == NULL || i >= lg_count)
        return false;

    /* the arithmetic tests/test_lg_ring.c exists for: the oldest line is here */
    first = (unsigned)((lg_head + LG_RING_LINES - lg_count) % LG_RING_LINES);

    *out = lg_ring[(first + (unsigned)i) % LG_RING_LINES];

    return true;
}

/* ---- identity tables (enum order = the file's array order) ------------------ */

static const char *const lg_mod_names[LG_MOD_COUNT] = {
    "probe", "hmrun", "seq", "motion", "comp", "ui", "net", "job", "sdcard"
};
static const char *const lg_mod_titles[LG_MOD_COUNT] = {
    "Probe", "Heightmap", "Sequence", "Motion", "Compensation", "Interface", "Network", "Job", "SD card"
};
static const char *const lg_lvl_names[4] = { "err", "warn", "info", "debug" };   /* index lvl-1 */

const char *lg_mod_name (lg_module_t mod)
{
    return (unsigned)mod < LG_MOD_COUNT ? lg_mod_names[mod] : "?";
}

const char *lg_mod_title (lg_module_t mod)
{
    return (unsigned)mod < LG_MOD_COUNT ? lg_mod_titles[mod] : "?";
}

const char *lg_lvl_name (lg_level_t lvl)
{
    return (unsigned)lvl >= LG_LVL_ERR && (unsigned)lvl <= LG_LVL_DEBUG ? lg_lvl_names[lvl - 1] : "?";
}

bool lg_mod_by_name (const char *id, lg_module_t *mod)
{
    unsigned i;

    if(id == NULL || mod == NULL)
        return false;

    for(i = 0; i < LG_MOD_COUNT; i++)
        if(strcmp(id, lg_mod_names[i]) == 0) {
            *mod = (lg_module_t)i;
            return true;
        }

    return false;
}

bool lg_lvl_by_name (const char *name, lg_level_t *lvl)
{
    unsigned i;

    if(name == NULL || lvl == NULL)
        return false;

    for(i = 0; i < 4; i++)
        if(strcmp(name, lg_lvl_names[i]) == 0) {
            *lvl = (lg_level_t)(i + 1);
            return true;
        }

    return false;
}

/* ---- JSON ------------------------------------------------------------------ */

/* dst may be NULL: then this only measures. Escapes '"', '\\', \n \r \t; any other
   control byte becomes a space (a ring line is our own formatted text - this keeps the
   stream valid whatever a future format string puts in it). */
static size_t lg_text_json (const char *src, char *dst, size_t cap)
{
    size_t n = 0;       /* bytes needed, excluding the terminator */

    while(src && *src) {
        unsigned char c = (unsigned char)*src++;
        size_t w;
        char esc[8];

        switch(c) {

            case '"':
            case '\\':
                w = (size_t)snprintf(esc, sizeof(esc), "\\%c", c);
                break;
            case '\n':
                w = (size_t)snprintf(esc, sizeof(esc), "\\n");
                break;
            case '\r':
                w = (size_t)snprintf(esc, sizeof(esc), "\\r");
                break;
            case '\t':
                w = (size_t)snprintf(esc, sizeof(esc), "\\t");
                break;
            default:
                if(c < 0x20) {
                    esc[0] = ' ';
                    w = 1;
                } else {
                    esc[0] = (char)c;
                    w = 1;
                }
        }

        if(dst && n + w < cap)
            memcpy(dst + n, esc, w);
        n += w;
    }

    if(dst && cap)
        dst[n < cap ? n : cap - 1] = '\0';

    return n;
}

size_t lg_line_json (const lg_line_t *line, char *buf, size_t len)
{
    char esc[2 * sizeof(line->text)];       /* every stored char escapes to at most 2 bytes */
    int n;

    if(line == NULL || buf == NULL || len < 256)    /* the documented minimum (guard LG9) */
        return 0;

    lg_text_json(line->text, esc, sizeof(esc));

    n = snprintf(buf, len, "{\"t\":%u,\"m\":\"%s\",\"l\":\"%s\",\"s\":\"%s\"}",
                 (unsigned)line->ts_ms, lg_mod_name((lg_module_t)line->mod),
                 lg_lvl_name((lg_level_t)line->lvl), esc);

    return n > 0 && (size_t)n < len ? (size_t)n : 0;
}

/* ---- the /api/hmlog alias (design §2, v4) -----------------------------------
   A BARE array of plain strings, PROBE + HMRUN only, at most LG_HMLOG_MAX entries,
   oldest first. The newest lines are what a reader wants when the cap bites, so the
   scan collects from the tail backwards, and the count left out goes to `omitted`
   (the handler answers with it in X-LG-Omitted - a bare array has nowhere else). */

size_t lg_hmlog_json (char *buf, size_t len, size_t *omitted)
{
    unsigned first;
    unsigned keep[LG_HMLOG_MAX];
    unsigned kept = 0;
    size_t matched = 0, bytes = 2, pos;
    int i;

    if(buf == NULL || len == 0) {
        if(omitted)
            *omitted = 0;
        return 0;
    }

    first = (unsigned)((lg_head + LG_RING_LINES - lg_count) % LG_RING_LINES);

    /* collect the newest matches that fit, scanning newest -> oldest; `bytes` tracks
       2 for "["/"]" plus "\"…\"" and a comma per kept entry */
    for(size_t j = lg_count; j > 0; j--) {
        const lg_line_t *l = &lg_ring[(first + (unsigned)(j - 1)) % LG_RING_LINES];
        size_t need;

        if(l->mod != LG_MOD_PROBE && l->mod != LG_MOD_HMRUN)
            continue;

        matched++;

        if(kept >= LG_HMLOG_MAX)
            continue;

        need = lg_text_json(l->text, NULL, 0) + 2 + (kept ? 1 : 0);
        if(bytes + need > len)
            continue;

        bytes += need;
        keep[kept++] = (unsigned)(j - 1);
    }

    pos = (size_t)snprintf(buf, len, "[");

    for(i = (int)kept; i > 0; i--) {        /* kept runs newest->oldest: emit reversed */
        const lg_line_t *l = &lg_ring[(first + keep[i - 1]) % LG_RING_LINES];

        pos += (size_t)snprintf(buf + pos, len - pos, "%s\"", i == (int)kept ? "" : ",");
        lg_text_json(l->text, buf + pos, len - pos);
        pos = strlen(buf);
        pos += (size_t)snprintf(buf + pos, len - pos, "\"");
    }

    pos += (size_t)snprintf(buf + pos, len - pos, "]");

    if(omitted)
        *omitted = matched > kept ? matched - kept : 0;

    return pos;
}

/* ---- drops and run id (design §1/§2) ---------------------------------------
   `lg_drops` is monotone by construction: the only write to lg_drop_count is the ++
   above (guard LG3 asserts that). There is no lg_clear(): a reader must not be able
   to hide the fact that the log was short (F10 of the test plan). */

size_t lg_drops (void)
{
    return lg_drop_count;
}

uint16_t lg_run_id (void)
{
    return lg_run;
}

void lg_run_begin (void)
{
    if(++lg_run == 0)
        lg_run = 1;                       /* 0 means "no run": the wrap skips it (F7) */
}

/* ---- the /api/log stream (design §2 v4, host-assembly per the board finding) -------
   Never send a zero-length chunk: esp_http_server reads that as the terminator of the
   chunked response, and a head-only body is exactly what the board saw on the first
   OTA test. Commas are their own decision here, not an empty separator, and every
   length passed to the sink is positive. */

bool lg_log_stream (const lg_source_t *src, lg_sink_t sink, void *ctx,
                    int mod, int min_lvl, unsigned limit, uint16_t run)
{
    unsigned keep[LG_RING_LINES];
    lg_line_t l;
    char head[128];
    char chunk[272];                 /* one line (lg_line_json needs 256+), its comma, slack */
    size_t total, k = 0, i, skip;

    if(src == NULL || sink == NULL)
        return false;

    total = src->count();
    if(total > LG_RING_LINES)
        total = LG_RING_LINES;

    for(i = 0; i < total; i++) {
        if(!src->get(i, &l))
            continue;
        if(mod >= 0 && l.mod != (uint8_t)mod)
            continue;
        if(min_lvl > 0 && (int)l.lvl > min_lvl)
            continue;
        keep[k++] = (unsigned)i;
    }

    skip = (limit > 0 && k > (size_t)limit) ? k - (size_t)limit : 0;

    snprintf(head, sizeof(head), "{\"drops\":%u,\"lines\":%u,\"omitted\":%u,\"cap\":%u,\"run\":%u,\"log\":[",
             (unsigned)lg_drops(), (unsigned)(k - skip), (unsigned)skip,
             (unsigned)LG_RING_LINES, (unsigned)run);

    if(!sink(ctx, head, strlen(head)))
        return false;

    for(i = skip; i < k; i++) {
        size_t n;

        if(!src->get(keep[i], &l))
            continue;

        /* one chunk per line: the comma, when there is one, travels INSIDE the line's
           chunk - a zero-length send would terminate the response (the board finding) */
        n = lg_line_json(&l, chunk + 1, sizeof(chunk) - 1);
        if(n == 0)
            continue;

        if(i > skip) {
            chunk[0] = ',';
            if(!sink(ctx, chunk, n + 1))
                return false;
        } else if(!sink(ctx, chunk + 1, n))
            return false;
    }

    return sink(ctx, "]}", 2);
}
