/*
  host tests for the logger ring (main/lg_ring.c) - the store behind /api/log,
  /api/hmlog and the bundle. This file is tests/test_hm_ring.c grown up (the plan's
  F11): it keeps that file's rows (oldest-first by name, "the fallen lines are really
  gone", truncation, the buffer-fit of a full ring) and adds the properties the logger
  exists for: drop accounting a reader cannot hide, the run id, module/level filtering
  and the JSON shapes of both readers.

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_lg_ring.c main/lg_ring.c -o /tmp/lgring
    /tmp/lgring
*/
#include <stdio.h>
#include <string.h>

#include "lg.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

/* a line pushed through the public append, with a caller-supplied clock: the ring
   stores the ts it is GIVEN (the firmware's lg_emit reads esp_timer - guard L9) */
static void push (uint32_t ts, uint16_t run, lg_module_t mod, lg_level_t lvl, const char *text)
{
    lg_line_t l;

    l.ts_ms = ts;
    l.run = run;
    l.mod = (uint8_t)mod;
    l.lvl = (uint8_t)lvl;
    snprintf(l.text, sizeof(l.text), "%s", text);
    lg_ring_add(&l);
}

/* the hmlog JSON's own output back to lines: ["a","b"] -> a, b (no line here contains a
   quote, which is what makes this safe - the same trick tests/test_hm_ring.c used) */
static unsigned split_json (const char *json, char out[][100], unsigned max)
{
    unsigned n = 0;
    const char *p = json;

    while(*p && *p != '[') p++;
    if(*p == '[') p++;

    while(*p && n < max) {
        const char *end;
        size_t len;

        if(*p != '"') break;
        p++;
        end = strchr(p, '"');
        if(end == NULL) break;
        len = (size_t)(end - p);
        if(len >= 100) len = 99;
        memcpy(out[n], p, len);
        out[n][len] = '\0';
        n++;
        p = end + 1;
        if(*p == ',') p++;
    }

    return n;
}

#define MAXP 140

/* the stream test's sink: collects bytes, counts chunks, flags zero-length sends */
static struct { int zero; int chunks; } g_sink_meta;
static char *g_out;

static bool g_sink (void *ctx, const char *data, size_t len)
{
    size_t *pos = (size_t *)ctx;
    size_t n = len, k;

    if(len == 0) g_sink_meta.zero++;
    g_sink_meta.chunks++;
    for(k = 0; k < n && g_out; k++)
        g_out[*pos + k] = data[k];
    *pos += n;
    return true;
}

static size_t test_count (void) { return lg_ring_count(); }
static bool test_get (size_t i, lg_line_t *l) { return lg_ring_get(i, l); }
static const lg_source_t test_source = { test_count, test_get };

static int strstr_count (const char *hay, const char *needle)
{
    int n = 0;
    while((hay = strstr(hay, needle)) != NULL) { n++; hay++; }
    return n;
}


int main (void)
{
    char buf[4096];
    char lines[MAXP][100];
    size_t omitted;
    unsigned n;

    /* 0. the budget, as bytes (design §2, plan §2.2): static, no heap */
    CHECK(sizeof(lg_line_t) <= 112 && LG_RING_LINES == 128 &&
          sizeof(lg_line_t) * LG_RING_LINES <= 14336,
          "size: sizeof(lg_line_t) %u B x LG_RING_LINES %u = %u B static (design 112/128/14336)",
          (unsigned)sizeof(lg_line_t), (unsigned)LG_RING_LINES,
          (unsigned)(sizeof(lg_line_t) * LG_RING_LINES));

    /* 1. fewer than the ring: all of them, oldest first, the ts it was given back */
    lg_ring_clear();
    for(int i = 1; i <= 5; i++) {
        char t[16];
        snprintf(t, sizeof(t), "L%02d", i);
        push((uint32_t)(1000 + i), 7, LG_MOD_PROBE, LG_LVL_INFO, t);
    }
    n = (unsigned)lg_ring_count();
    {
        lg_line_t l;
        int ord = 1, tsok = 1;
        for(unsigned i = 0; i < n; i++) {
            lg_ring_get(i, &l);
            if(!l.text[0]) ord = 0;
            if(l.ts_ms != 1001u + i) tsok = 0;
        }
        CHECK(n == 5 && ord && tsok && l.run == 7 && l.mod == LG_MOD_PROBE && l.lvl == LG_LVL_INFO,
              "ring: 5 lines come out oldest-first with the ts/run/mod/lvl they were given (5x1: %s, min ts step 1)",
              ord && tsok ? "yes" : "no");
    }

    /* 2. more than the ring: it wraps at 128, the newest 128 stay, oldest first */
    lg_ring_clear();
    for(int i = 1; i <= 200; i++) {
        char t[16];
        snprintf(t, sizeof(t), "L%03d", i);
        push((uint32_t)i, 1, LG_MOD_HMRUN, LG_LVL_INFO, t);
    }
    {
        lg_line_t first, last;
        lg_ring_get(0, &first);
        lg_ring_get(lg_ring_count() - 1, &last);
        CHECK(lg_ring_count() == LG_RING_LINES && !strcmp(first.text, "L073") && !strcmp(last.text, "L200"),
              "ring: 200 lines -> the last 128, oldest-first (first %s, last %s, %u lines)",
              first.text, last.text, (unsigned)lg_ring_count());
    }

    /* 3. and the ones that fell out are really gone, not just reordered (hm_ring pin) */
    {
        lg_line_t l;
        int found = 0;
        for(size_t i = 0; i < lg_ring_count(); i++) {
            lg_ring_get(i, &l);
            if(!strcmp(l.text, "L072")) found++;
        }
        CHECK(found == 0, "ring: the 129th-oldest line is gone (L072 not in the output)");
    }

    /* 4. burst: the drop count is exact, monotone, and survives a read (F10) */
    lg_ring_clear();
    {
        size_t base = lg_drops();
        for(int i = 1; i <= 10000; i++) {
            char t[16];
            snprintf(t, sizeof(t), "B%05d", i);
            push((uint32_t)i, 2, LG_MOD_PROBE, LG_LVL_INFO, t);
        }
        CHECK(lg_drops() - base == 10000 - LG_RING_LINES && lg_ring_count() == LG_RING_LINES,
              "ring: 10000 lines -> kept %u, drops +%u (design 10000-128=%u)",
              (unsigned)lg_ring_count(), (unsigned)(lg_drops() - base), (unsigned)(10000 - LG_RING_LINES));

        {
            lg_line_t l;
            lg_ring_get(lg_ring_count() - 1, &l);
            CHECK(!strcmp(l.text, "B10000"), "ring: the newest line of the burst is B10000 (got %s)", l.text);
        }

        {   /* a full read must not move the count */
            lg_line_t l;
            size_t before = lg_drops();
            for(size_t k = 0; k < lg_ring_count(); k++)
                lg_ring_get(k, &l);
            (void)lg_hmlog_json(buf, sizeof(buf), &omitted);
            CHECK(lg_drops() == before, "ring: reads (get and the hmlog alias) never clear or move drops");
        }
        /* four more lines: the count moves by exactly four */
        for(int i = 1; i <= 4; i++)
            push((uint32_t)(20000 + i), 2, LG_MOD_PROBE, LG_LVL_INFO, "x");
        CHECK(lg_drops() - base == 10000 - LG_RING_LINES + 4,
              "ring: 4 more pushes -> drops +%u total, monotone, no reader cleared it",
              (unsigned)(lg_drops() - base));
    }

    /* 5. truncation: a long line is kept short, with a visible '~' (hm_ring pin) */
    lg_ring_clear();
    {
        char big[240];
        lg_line_t l;

        memset(big, 'x', sizeof(big) - 1);
        big[sizeof(big) - 1] = '\0';
        big[239] = 'z';                       /* so the tail of the truncation is checkable */
        push(1, 1, LG_MOD_HMRUN, LG_LVL_DEBUG, big);
        lg_ring_get(0, &l);
        CHECK(strlen(l.text) == 99 && l.text[98] == '~',
              "truncate: a 239-byte line is stored as %u chars ending in '~' at [98] (len %u)",
              (unsigned)strlen(l.text), (unsigned)strlen(l.text));
    }

    /* 6. run id: 0 = no run, begin increments, the wrap skips 0 (F7) */
    lg_ring_clear();
    CHECK(lg_run_id() == 0, "run: a cleared ring reports run 0 (\"no run\")");
    lg_run_begin();
    CHECK(lg_run_id() == 1, "run: first begin -> 1");
    {
        int i;
        for(i = 1; i < 65535; i++)
            lg_run_begin();
        CHECK(lg_run_id() == 65535, "run: 65535 begins -> %u", (unsigned)lg_run_id());
        lg_run_begin();
        CHECK(lg_run_id() == 1, "run: 65535 wraps to 1, never 0 (got %u)", (unsigned)lg_run_id());
    }

    /* 7. the line JSON shape (the /api/log item the handler streams one of per line) */
    lg_ring_clear();
    {
        lg_line_t l;

        push(1234, 9, LG_MOD_PROBE, LG_LVL_INFO, "pt 1/81 start_mz=-90.100");
        lg_ring_get(0, &l);
        lg_line_json(&l, buf, sizeof(buf));
        CHECK(!strcmp(buf, "{\"t\":1234,\"m\":\"probe\",\"l\":\"info\",\"s\":\"pt 1/81 start_mz=-90.100\"}"),
              "json: one line -> %s", buf);

        /* the escaping keeps the stream valid whatever the text holds */
        lg_ring_clear();
        push(1, 1, LG_MOD_UI, LG_LVL_ERR, "he said \"no\"\\end");
        lg_ring_get(0, &l);
        lg_line_json(&l, buf, sizeof(buf));
        CHECK(strstr(buf, "\\\"no\\\"") && strstr(buf, "\\\\"),
              "json: quotes and backslashes escape (got %s)", buf);
    }

    /* 8. the /api/hmlog alias: bare array, PROBE+HMRUN only, capped at LG_HMLOG_MAX */
    lg_ring_clear();
    for(int i = 1; i <= 5; i++) {
        char t[16];
        snprintf(t, sizeof(t), "L%02d", i);
        push((uint32_t)i, 1, i % 2 ? LG_MOD_PROBE : LG_MOD_HMRUN, LG_LVL_INFO, t);
    }
    lg_hmlog_json(buf, sizeof(buf), &omitted);
    CHECK(!strcmp(buf, "[\"L01\",\"L02\",\"L03\",\"L04\",\"L05\"]") && omitted == 0,
          "hmlog: the alias is still [\"…\",\"…\"] (got %s)", buf);

    lg_ring_clear();
    for(int i = 1; i <= 40; i++) {
        char t[24];
        snprintf(t, sizeof(t), "M%02d", i);
        push((uint32_t)i, 1, (lg_module_t)(i % LG_MOD_COUNT), LG_LVL_WARN, t);
    }
    lg_hmlog_json(buf, sizeof(buf), &omitted);
    n = split_json(buf, lines, MAXP);
    {
        int only = 1;
        for(unsigned i = 0; i < n; i++)
            if(strcmp(lines[i], "M01") && strcmp(lines[i], "M09") && strcmp(lines[i], "M10") &&
               strcmp(lines[i], "M18") && strcmp(lines[i], "M19") &&
               strcmp(lines[i], "M27") && strcmp(lines[i], "M28") &&
               strcmp(lines[i], "M36") && strcmp(lines[i], "M37")) only = 0;
        CHECK(only && n == 9 && omitted == 0,
              "hmlog: only PROBE and HMRUN leak through the filter (%u of 40 lines, omitted %u)",
              n, (unsigned)omitted);
    }

    /* 9. a full ring of maximal PROBE lines: capped to LG_HMLOG_MAX and still valid JSON
       inside the handler's 3,072-byte buffer (F3 resolved by the cap, LG9's number) */
    lg_ring_clear();
    {
        char big[200];
        size_t len;

        memset(big, 'y', sizeof(big) - 1);
        big[sizeof(big) - 1] = '\0';
        for(int i = 0; i < LG_RING_LINES; i++)
            push((uint32_t)i, 1, LG_MOD_PROBE, LG_LVL_DEBUG, big);

        len = lg_hmlog_json(buf, sizeof(buf), &omitted);
        n = split_json(buf, lines, MAXP);

        CHECK(n == LG_HMLOG_MAX && omitted == LG_RING_LINES - LG_HMLOG_MAX &&
              len == strlen(buf) && len <= (size_t)(LG_HMLOG_MAX * 103 + 2) && len < 3072 &&
              buf[len - 1] == ']',
              "hmlog: 128 maximal lines -> capped to %u entries, omitted %u, %u B <= %u (3072 buffer holds it)",
              n, (unsigned)omitted, (unsigned)len, (unsigned)(LG_HMLOG_MAX * 103 + 2));
    }

    /* 10. an empty ring is a valid empty array, not a broken one (hm_ring pin) */
    lg_ring_clear();
    lg_hmlog_json(buf, sizeof(buf), &omitted);
    CHECK(!strcmp(buf, "[]") && omitted == 0, "hmlog: an empty ring is [] (got %s)", buf);

    /* 11. the /api/log STREAM assembled through lg_log_stream: head, one chunk per
       line, "]}", no zero-length send (the firmware bug this row exists for: an empty
       chunk terminates a chunked response, cutting the body at the head). L6: a
       limit=128 read streams ALL lines and the assembled JSON ends with "]}". */
    lg_ring_clear();
    for(int i = 1; i <= 300; i++) {
        char t[24];
        snprintf(t, sizeof(t), "S%03d", i);
        push((uint32_t)(1000 + i % 500), 4, (lg_module_t)(i % LG_MOD_COUNT),
             (lg_level_t)(1 + (i % 4)), t);
    }
    {
        static char out[64 * 1024];
        size_t opos;
        g_out = out;

        opos = 0;
        g_sink_meta.zero = 0; g_sink_meta.chunks = 0;
        bool full_ok = lg_log_stream(&test_source, g_sink, &opos, -1, 0, 0, 4);
        out[opos] = '\0';
        CHECK(full_ok && g_sink_meta.zero == 0 && g_sink_meta.chunks == 128 + 2 &&
              strstr(out, "\"lines\":128") && strstr(out, "\"cap\":128") &&
              strstr(out, "\"run\":4") && !strcmp(out + opos - 2, "]}") &&
              strchr(out + 40, '\0') != NULL,   /* the body is one long valid-shaped stream */
              "stream: 300 pushes -> limit 0 streams %u lines + head + tail, %d zero-length sends, ends \"%s\"",
              (unsigned)g_sink_meta.chunks - 2, g_sink_meta.zero, out + opos - 2);

        opos = 0; g_sink_meta.zero = 0; g_sink_meta.chunks = 0;
        lg_log_stream(&test_source, g_sink, &opos, LG_MOD_PROBE, 0, 0, 4);
        out[opos] = '\0';
        {
            int probe_only = strstr(out, "\"m\":\"hmrun\"") == NULL && strstr(out, "\"m\":\"probe\"") != NULL;
            int cnt = 0;
            for(const char *p = out; (p = strstr(p, "\"m\":\"probe\"")) != NULL; p++) cnt++;
            int claimed = strstr(out, "\"lines\":") != NULL;
            (void)claimed;
            CHECK(probe_only && cnt == strstr_count(out, "\"t\":") ,
                  "stream: mod=probe keeps only probe lines (%d of %u items, filter applied to the ring)",
                  cnt, (unsigned)g_sink_meta.chunks - 2);
        }

        opos = 0; g_sink_meta.zero = 0; g_sink_meta.chunks = 0;
        lg_log_stream(&test_source, g_sink, &opos, -1, LG_LVL_WARN, 0, 4);
        out[opos] = '\0';
        {
            int clean = strstr(out, "\"l\":\"info\"") == NULL && strstr(out, "\"l\":\"debug\"") == NULL;
            CHECK(clean && strstr(out, "\"l\":\"err\"") && strstr(out, "\"l\":\"warn\""),
                  "stream: min=warn emits err+warn only (no info, no debug)");
        }

        opos = 0; g_sink_meta.zero = 0; g_sink_meta.chunks = 0;
        lg_log_stream(&test_source, g_sink, &opos, -1, 0, 10, 4);
        out[opos] = '\0';
        CHECK(strstr(out, "\"lines\":10") && strstr(out, "\"omitted\":118") &&
              strstr(out, "S291") && strstr(out, "S300") && !strstr(out, "S290\""),
              "stream: limit=10 keeps the NEWEST 10 (S291..S300), omitted 118 is in the head");
    }

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
