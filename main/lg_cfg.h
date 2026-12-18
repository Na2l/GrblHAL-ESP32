/*
  lg_cfg.h - the logger's runtime module table and its storage codec
  (docs/DESIGN_LOGGER.md §3, decision D3).

  Pure: parse/format of the /cfg/log.json text, the defaults, and the live
  (on, level) table the gate macros read. The littlefs round trip (open/read/write)
  lives in main/lg.c - this file only owns the BYTES, so the codec is host tested
  here (tests/test_lg_cfg.c) and the endpoints can never disagree with the boot load
  about the format: there is exactly one codec in the tree.

  D3: config lives in littlefs, not NVS - this project's nvsRead()/nvsWrite() move one
  versioned settings blob (main/nvs.h), and the logger config is not the core's.
*/
#pragma once

#include "lg.h"

typedef struct {
    uint8_t on;                     /* 0 = module silenced at every level */
    uint8_t lvl;                    /* threshold: levels <= lvl are on    */
} lg_mod_cfg_t;

/* the typedef is forward-declared in lg.h before this file is included - one name,
   no C99 duplicate-typedef question */
struct lg_cfg_s {
    lg_mod_cfg_t mods[LG_MOD_COUNT];    /* enum order = file order = bit order */
};

/// Defaults (design §3): err+warn on for every module, info and debug off.
void lg_cfg_defaults (lg_cfg_t *cfg);

/// Parse the /cfg/log.json text. Strict and fail-closed: a NULL/empty text, a version
/// other than 1, or a mods array that is not exactly LG_MOD_COUNT valid entries means
/// "no usable config" - false, and `cfg` is left untouched (never half applied).
bool lg_cfg_parse (const char *text, lg_cfg_t *cfg);

/// Format the table as the file's exact bytes:
/// {"v":1,"mods":[{"on":1,"lvl":2},...]} in enum order.
/// Returns the length, or 0 when buf/cap cannot hold it (or cap < 256).
size_t lg_cfg_format (const lg_cfg_t *cfg, char *buf, size_t cap);

/// The live table, as a copy (for GET /api/log?cfg=1 and the bundle).
void lg_cfg_get_all (lg_cfg_t *out);

/// One module's live setting; false for an out-of-range module.
bool lg_cfg_get (lg_module_t mod, lg_mod_cfg_t *out);
