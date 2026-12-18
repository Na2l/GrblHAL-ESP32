/*
  lg.h - the diagnostic logger (docs/DESIGN_LOGGER.md v4).

  One ring, nine modules, four levels, a runtime gate, and a numeric flight record.
  The pure parts (ring, config codec, record codec) build and are host tested on the
  PC like main/hm_ring.c used to be; this header is the contract both halves share.

  The expansion below IS the gate: when a level is off, `fmt` and every argument stay
  unevaluated - no vsnprintf, no (double) conversions, no subtraction of machine
  positions (design §1). tests/test_lg_gate.c observes that from the caller's side.

  LOG_MAX_LEVEL (0..4, default 4) wraps the info/debug macro definitions: with 0 the
  info/debug macros compile to nothing and only err/warn strings remain in the image.
  A flash knob for a size-constrained variant, not a second product flavour (§7).
*/
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {              /* stable order: the bit position is the file's array index */
    LG_MOD_PROBE = 0,       /* reference probe, probe targets, probe results          */
    LG_MOD_HMRUN,           /* heightmap run: start/end/point/clamps                  */
    LG_MOD_SEQ,             /* ui_seq: each planned step and its line                 */
    LG_MOD_MOTION,          /* planned moves, clamps, state changes                   */
    LG_MOD_COMP,            /* Z compensation: per-job summary, not per move          */
    LG_MOD_UI,              /* page/API boundary events                               */
    LG_MOD_NET,             /* wifi/enet/httpd lifecycle                              */
    LG_MOD_JOB,             /* streaming job start/pause/end                          */
    LG_MOD_SDCARD,          /* mount/unmount/IO errors                                */
    LG_MOD_COUNT
} lg_module_t;

typedef enum { LG_LVL_ERR = 1, LG_LVL_WARN, LG_LVL_INFO, LG_LVL_DEBUG } lg_level_t;

/* One ring line (design §2): ts at write time, the run it belongs to, and the text.
   text is always NUL-terminated; a longer line is stored truncated with a trailing '~'. */
typedef struct {
    uint32_t ts_ms;     /* esp_timer_get_time()/1000, taken at write time */
    uint16_t run;       /* lg_run_id() at write time                      */
    uint8_t  mod;
    uint8_t  lvl;
    char     text[100]; /* formatted, may be truncated with "~"           */
} lg_line_t;

#define LG_RING_LINES 128            /* sized against the 9x9 grid: ~86 lines per info
                                        run fit; a debug run wraps visibly via lg_drops */
#define LG_HMLOG_MAX  24             /* /api/hmlog cap: 24 x 103 B + 2 <= its 3,072 B buf */
#define LG_EMIT_LOCAL 108            /* lg_emit's formatting buffer (design §1)           */

/* gate: arguments are NOT evaluated when the line is disabled */
#define LG_IS_ON(mod, lvl)      lg_enabled((mod), (lvl))
#define LG_E(mod, fmt, ...)     do { if(LG_IS_ON(mod, LG_LVL_ERR))  lg_emit(mod, LG_LVL_ERR,  fmt, ##__VA_ARGS__); } while(0)
#define LG_W(mod, fmt, ...)     do { if(LG_IS_ON(mod, LG_LVL_WARN)) lg_emit(mod, LG_LVL_WARN, fmt, ##__VA_ARGS__); } while(0)

#ifndef LOG_MAX_LEVEL
#define LOG_MAX_LEVEL 4
#endif

#if LOG_MAX_LEVEL >= 3
#define LG_I(mod, fmt, ...)     do { if(LG_IS_ON(mod, LG_LVL_INFO)) lg_emit(mod, LG_LVL_INFO, fmt, ##__VA_ARGS__); } while(0)
#else
#define LG_I(mod, fmt, ...)     do {} while(0)
#endif
#if LOG_MAX_LEVEL >= 4
#define LG_D(mod, fmt, ...)     do { if(LG_IS_ON(mod, LG_LVL_DEBUG)) lg_emit(mod, LG_LVL_DEBUG, fmt, ##__VA_ARGS__); } while(0)
#else
#define LG_D(mod, fmt, ...)     do {} while(0)
#endif

bool lg_enabled (lg_module_t mod, lg_level_t lvl);   /* one array load + one compare */
void lg_emit (lg_module_t mod, lg_level_t lvl, const char *fmt, ...);
void lg_set (lg_module_t mod, bool on, lg_level_t lvl);
size_t lg_drops (void);                               /* monotone; no reader clears it */
uint16_t lg_run_id (void);                            /* incremented by lg_run_begin() */
void lg_run_begin (void);                             /* wraps 65535 -> 1, never to 0  */

/* firmware-only (main/lg.c): boot, and the refused-target capture for design §5 row 14 */
void lg_init (void);
void lg_motion_target (float x, float y, float z);    /* hm_move_to captures before mc_line */

/* The pure halves share this header; each builds on the host without the other. */
#include "lg_ring.h"
typedef struct lg_cfg_s lg_cfg_t;         /* defined in lg_cfg.h (see the note there) */
#include "lg_cfg.h"
#include "lg_record.h"

/* firmware-only readers/persistence (main/lg.c). The ring accessors take the logger
   mutex for the single-slot copy; the file paths are the ONE definition of each. */
bool lg_ring_read (size_t i, lg_line_t *out);         /* i-th oldest held line, locked  */
size_t lg_ring_lines (void);                          /* held lines, locked             */
const char *lg_cfg_path (void);
const char *lg_record_path (void);
const char *lg_bundle_path (void);
bool lg_cfg_save (const lg_cfg_t *cfg);               /* the codec's only writer of the file */
bool lg_cfg_load (lg_cfg_t *cfg);                     /* and only reader                    */
bool lg_record_write (const lg_record_t *r);          /* both hm_start_probe exits (§4)     */
bool lg_record_read (lg_record_t *r);
bool lg_bundle_write (const char *diag_json);         /* /hm/bundle.json for /api/file      */
