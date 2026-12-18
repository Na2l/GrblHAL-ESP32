/*
  lg_record.c - the flight record codec, pure (string.h/stdio only). The file write
  and read are in main/lg.c (littlefs); what lives here is the SHAPE: the struct's
  bytes and the JSON numbers, host tested in tests/test_lg_record.c.

  A record is written per run, success or failure, and read back after a reset - the
  one artifact that survives with no debug level on and no reflash (design §4).
*/

#include "lg_record.h"

#include <stdio.h>
#include <string.h>

static lg_record_t lg_rec_run;             /* the record of the run in progress (static RAM) */

lg_record_t *lg_record_run (void)
{
    return &lg_rec_run;
}

void lg_record_reset (lg_record_t *r)
{
    if(r == NULL)
        return;

    memset(r, 0, sizeof(*r));
    r->magic = LG_REC_MAGIC;
    r->version = LG_REC_VERSION;
}

size_t lg_record_pack (const lg_record_t *r, uint8_t *blob, size_t len)
{
    if(r == NULL || blob == NULL || len < sizeof(lg_record_t))
        return 0;

    memcpy(blob, r, sizeof(lg_record_t));

    return sizeof(lg_record_t);
}

bool lg_record_unpack (const uint8_t *blob, size_t len, lg_record_t *r)
{
    lg_record_t next;

    if(blob == NULL || r == NULL || len < sizeof(lg_record_t))
        return false;

    memcpy(&next, blob, sizeof(next));

    /* mismatch = "no usable record", not an error (§4): report false, touch nothing */
    if(next.magic != LG_REC_MAGIC || next.version != LG_REC_VERSION)
        return false;

    if(next.n > HEIGHTMAP_MAX_GRID || next.count > LG_REC_POINTS)
        return false;

    *r = next;

    return true;
}

size_t lg_record_json_head (const lg_record_t *r, char *buf, size_t len)
{
    unsigned stored = r->count < LG_REC_POINTS ? r->count : LG_REC_POINTS;
    int n;

    if(r == NULL || buf == NULL || len == 0)
        return 0;

    /* numbers only, no strings - and `stored` next to `count` so a record can never
       claim per-point data it does not hold (test plan F6) */
    n = snprintf(buf, len,
                 "{\"ok\":true,\"record\":true,"
                 "\"n\":%u,\"count\":%u,\"stored\":%u,\"cap\":%u,"
                 "\"x0\":%.3f,\"y0\":%.3f,\"step\":%.3f,"
                 "\"z0_mz\":%.3f,\"ref_mz\":%.3f,\"floor_mz\":%.3f,"
                 "\"travel\":%.3f,\"depth\":%.3f,"
                 "\"ms_total\":%u,\"failed\":%u,\"alarm\":%u,\"probe_result\":%u,"
                 "\"pt\":[",
                 (unsigned)r->n, (unsigned)r->count, stored, (unsigned)LG_REC_POINTS,
                 (double)r->x0, (double)r->y0, (double)r->step,
                 (double)r->z0_mz, (double)r->ref_mz, (double)r->floor_mz,
                 (double)r->travel, (double)r->depth,
                 (unsigned)r->ms_total, (unsigned)r->failed, (unsigned)r->alarm,
                 (unsigned)r->probe_result);

    return n > 0 && (size_t)n < len ? (size_t)n : 0;
}

size_t lg_record_point_json (const lg_record_t *r, unsigned i, char *buf, size_t len)
{
    int n;

    if(r == NULL || buf == NULL || len == 0 || i >= r->count || i >= LG_REC_POINTS)
        return 0;

    n = snprintf(buf, len, "%s{\"i\":%u,\"touch\":%.3f,\"dev\":%.3f,\"ms\":%u,\"res\":%u}",
                 i ? "," : "", i, (double)r->pt[i].touch_mz, (double)r->pt[i].dev,
                 (unsigned)r->pt[i].ms, (unsigned)r->pt[i].result);

    return n > 0 && (size_t)n < len ? (size_t)n : 0;
}
