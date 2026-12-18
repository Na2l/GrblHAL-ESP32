/*
  lg_record.h - Tier 0 (docs/DESIGN_LOGGER.md §4): one numeric flight record per
  heightmap run, kept whether or not any debug level is enabled. This is the artifact
  that makes a bad run explainable FROM A SHIPPED IMAGE.

  Pure codec: the struct, its pack/unpack (magic "HMR1" + version), and the JSON
  writers. The file lives at LITTLEFS_MOUNT_DIR "/hm/last_run.bin", written from BOTH
  exits of hm_start_probe by lg_record_write() (main/lg.c, firmware - it is the only
  thing here that touches the filesystem). GET /api/hmrun streams the JSON in chunks:
  the head (every number except the points, with count/stored/cap so a reader can never
  mistake "stored" for "measured") and one point at a time.
*/
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "heightmap.h"              /* HEIGHTMAP_MAX_GRID - pure header */

#define LG_REC_MAGIC   0x48524D31u  /* "HMR1" */
#define LG_REC_VERSION 1

typedef struct {
    uint32_t magic, version;
    uint16_t n;                               /* grid side                          */
    uint16_t count;                           /* points measured                    */
    float x0, y0, step;                       /* area                               */
    float z0_mz, ref_mz, floor_mz;            /* the numbers the run ran on          */
    float travel, depth;
    uint32_t ms_total;                        /* a 9x9 run is minutes, not seconds  */
    uint8_t failed;                           /* 0 = ready, else a lg_fail_t code   */
    uint8_t alarm;                            /* sys.alarm at the end, 0 = none     */
    uint8_t probe_result;                     /* hm_last_probe at the end           */
    uint8_t _pad;
    struct { float touch_mz, dev; uint32_t ms; uint8_t result; uint8_t _p[3]; }
             pt[HEIGHTMAP_MAX_GRID * HEIGHTMAP_MAX_GRID];   /* 81 = the largest legal grid */
} lg_record_t;

/* the failed-field codes: one per reason hm_start_probe can give (guard LG5/L11
   asserts every `why =` exit also sets a code - no reason records "unknown") */
typedef enum {
    LG_FAIL_NONE = 0,          /* the run completed                              */
    LG_FAIL_REF_RETRACT = 1,   /* retract after the reference probe rejected     */
    LG_FAIL_REF_RETRACT_MISS,  /* retract after the missed reference rejected    */
    LG_FAIL_FIRST_TRAVERSE,    /* traverse to the first point rejected           */
    LG_FAIL_TRAVERSE,          /* a grid traverse rejected                       */
    LG_FAIL_NO_CONTACT_FIRST,  /* nothing touched: reference and first point     */
    LG_FAIL_NO_CONTACT_TRAVEL, /* no contact within the probe travel            */
    LG_FAIL_PROBE_ABORT,       /* probe cycle aborted                           */
    LG_FAIL_BAD_VALUE,         /* heightmap_add_point rejected the value        */
    LG_FAIL_POINT_RETRACT,     /* retract after a point rejected                */
    LG_FAIL_INCOMPLETE         /* heightmap_complete said the map is short      */
} lg_fail_t;

#define LG_REC_POINTS (HEIGHTMAP_MAX_GRID * HEIGHTMAP_MAX_GRID)

/// The static record the running probe fills (design §7: static RAM, no heap).
lg_record_t *lg_record_run (void);

/// magic + version + zeroes, count = 0. Call at the run's entry.
void lg_record_reset (lg_record_t *r);

/// The bytes as they go to the file: a fixed-size blob. Returns sizeof or 0.
size_t lg_record_pack (const lg_record_t *r, uint8_t *blob, size_t len);

/// Blob -> record. A NULL/short blob, a foreign magic or another version is
/// "no usable record": false (not an error), and `r` is left untouched (§4).
bool lg_record_unpack (const uint8_t *blob, size_t len, lg_record_t *r);

/// {"ok":true,"record":true,...all numbers...,"count":u,"stored":u,"cap":81,"pt":[
/// (the caller streams the points and closes with "]}"). Numbers only, no strings.
size_t lg_record_json_head (const lg_record_t *r, char *buf, size_t len);

/// ,{"i":u,"touch":-90.958,"dev":0.012,"ms":1234,"res":1} - leading comma when i > 0.
size_t lg_record_point_json (const lg_record_t *r, unsigned i, char *buf, size_t len);
