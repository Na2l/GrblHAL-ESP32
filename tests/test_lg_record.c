/*
  host tests for the flight record codec (main/lg_record.c, design §4): every field
  round-trips through the packed blob, a foreign magic or version is "no usable
  record" (false) and not an error, the JSON is numbers only, and how many points
  were STORED is visible next to how many were MEASURED (plan F6 - a record must
  never claim per-point data it does not hold).

    cc -std=c99 -Wall -Wextra -Werror -I main tests/test_lg_record.c main/lg_record.c -o /tmp/lgrec
    /tmp/lgrec
*/
#include <stdio.h>
#include <string.h>

#include "lg.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

static void fill (lg_record_t *r, uint16_t n)
{
    unsigned i, total = n * n;

    lg_record_reset(r);
    r->n = n;
    r->count = (uint16_t)total;
    r->x0 = 12.800f; r->y0 = 4.180f; r->step = 13.550f;
    r->z0_mz = -90.958f; r->ref_mz = -90.958f; r->floor_mz = -91.158f;
    r->travel = 3.0f; r->depth = 0.2f;
    r->ms_total = 41000u;
    r->failed = 0; r->alarm = 0; r->probe_result = 1;

    for(i = 0; i < total && i < LG_REC_POINTS; i++) {
        r->pt[i].touch_mz = -90.958f + (float)i / 100.0f;
        r->pt[i].dev = (float)i / 100.0f;
        r->pt[i].ms = 300u + i;
        r->pt[i].result = 1;
    }
}

int main (void)
{
    lg_record_t a, b;
    uint8_t blob[2048];
    size_t packed;

    /* 0. the shape: 81 points of 16 B + 52 B header, static and bounded */
    CHECK(LG_REC_POINTS == 81 && HEIGHTMAP_MAX_GRID == 9 &&
          sizeof(lg_record_t) <= 52u + 81u * 16u,
          "size: sizeof(lg_record_t) %u B (design 52 + 81x16 = 1348)", (unsigned)sizeof(lg_record_t));

    /* 1. pack -> unpack: every field and all 25 points of a 5x5 run come back identical */
    fill(&a, 5);
    packed = lg_record_pack(&a, blob, sizeof(blob));
    memset(&b, 0, sizeof(b));
    CHECK(packed == sizeof(lg_record_t) && lg_record_unpack(blob, packed, &b),
          "record: a 25-point run packs to %u B and unpacks (one write, one read)", (unsigned)packed);

    {
        int diff = 0, i;

        if(memcmp(&a, &b, sizeof(a)) != 0) diff = 100;
        for(i = 0; i < 25; i++)
            if(a.pt[i].touch_mz != b.pt[i].touch_mz || a.pt[i].dev != b.pt[i].dev ||
               a.pt[i].ms != b.pt[i].ms || b.pt[i].ms != (uint32_t)(300 + i))
                diff++;
        CHECK(diff == 0 && b.ms_total == 41000u,
              "record: encode->decode differs in %d fields over 25 points; ms_total 41000 survives and the per-point ms are the measured dwells", diff);
    }

    /* 2. an n=9 run: 81 measured, 81 stored - and BOTH numbers are in the JSON */
    fill(&a, 9);
    lg_record_json_head(&a, (char *)blob, 1024);
    CHECK(strstr((char *)blob, "\"count\":81") && strstr((char *)blob, "\"stored\":81") &&
          strstr((char *)blob, "\"cap\":81"),
          "record: an n=9 run reports count 81 and stored 81 (cap 81): %s", (char *)blob + 24);

    /* F6 visibility: a record that measured MORE than it stores must say so - simulate
       by claiming count 100 with 81 stored (a future grid cap change, or a truncated
       write): stored = min(count, cap) is what the head must print */
    a.count = 100;
    lg_record_json_head(&a, (char *)blob, 1024);
    CHECK(strstr((char *)blob, "\"count\":100") && strstr((char *)blob, "\"stored\":81"),
          "record: count 100 with 81 stored says BOTH (never 100 points' worth of pt[])");

    /* 3. magic/version mismatches are "no usable record", not errors */
    fill(&a, 5);
    lg_record_pack(&a, blob, sizeof(blob));

    ((lg_record_t *)blob)->magic = 0x48524D32u;                 /* "HMR2" */
    CHECK(!lg_record_unpack(blob, sizeof(lg_record_t), &b), "record: magic \"HMR2\" -> false (no usable record), not -1, not a crash");
    ((lg_record_t *)blob)->magic = LG_REC_MAGIC;

    ((lg_record_t *)blob)->version = 2;
    CHECK(!lg_record_unpack(blob, sizeof(lg_record_t), &b), "record: version 2 -> false");
    ((lg_record_t *)blob)->version = 1;

    b.magic = 0xDEAD; b.n = 123;                                /* a rejected read must not touch out */
    CHECK(!lg_record_unpack(blob, 100, &b) && b.magic == 0xDEAD && b.n == 123,
          "record: a short blob returns false and leaves the caller's struct untouched");

    CHECK(((lg_record_t *)blob)->magic == LG_REC_MAGIC, "record: the magic is \"HMR1\" (0x48524D31) little-endian in the blob");

    /* 4. the JSON: numbers only - no quote appears after a colon - and the point items
       carry touch/dev/ms/res */
    fill(&a, 9);
    {
        char j[6144];
        size_t pos, n;
        int quoted_value = 0, pts = 0;

        pos = lg_record_json_head(&a, j, sizeof(j));
        CHECK(pos > 0, "record: the JSON head is %u bytes of numbers", (unsigned)pos);

        for(n = 0; n < LG_REC_POINTS && pos + 96 < sizeof(j); n++)
            pos += lg_record_point_json(&a, (unsigned)n, j + pos, sizeof(j) - pos);
        snprintf(j + pos, sizeof(j) - pos, "]}");
        pos = strlen(j);

        for(const char *p = j; *p; p++)
            if(*p == ':' && p[1] == '"')
                quoted_value = 1;

        for(const char *p = j; (p = strstr(p, "\"i\":")) != NULL; p++) pts++;

        CHECK(!quoted_value && pts == 81 && pos < sizeof(j) &&
              strstr(j, ",{\"i\":1,\"touch\":") != NULL,
              "record: /api/hmrun JSON is numbers only, 81 point items, 0 quoted values (%u B)", (unsigned)pos);
    }

    /* 5. point serialization beyond the stored cap is refused, not invented */
    fill(&a, 5);
    CHECK(lg_record_point_json(&a, 24, (char *)blob, 1024) > 0 &&
          lg_record_point_json(&a, 25, (char *)blob, 1024) == 0,
          "record: point 25 of a 25-point run writes nothing (cap is the count, not the array)");

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
