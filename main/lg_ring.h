/*
  lg_ring.h - the logger's line store: a static ring of LG_RING_LINES lg_line_t with
  drop-oldest semantics (docs/DESIGN_LOGGER.md §2). Pure (stdio/string only): the wrap
  arithmetic, the drop counting and the JSON writers are host tested in
  tests/test_lg_ring.c instead of being trusted - an off-by-one here silently reorders
  the log, and 24 lines of "24 lines came back" is true for a reordered log too.

  Replaces main/hm_ring.c (folded in, design §11 step 1). The mutex is NOT here:
  the caller (main/lg.c) holds it for the one memcpy of lg_ring_add; keeping this file
  lock-free is what makes it compilable on the host.
*/
#pragma once

#include "lg.h"

/// Append one line: the single memcpy of the emit path, plus drop accounting.
/// Caller holds the ring mutex. Never allocates, never blocks.
void lg_ring_add (const lg_line_t *line);

/// Forget the lines, not the facts: `drops` is monotone (design §2, F10 of the plan -
/// a count a reader could clear is not a count). Also resets the run id to "no run".
void lg_ring_clear (void);

/// Lines currently held (<= LG_RING_LINES).
size_t lg_ring_count (void);

/// The i-th oldest held line, oldest first. false when i is out of range.
bool lg_ring_get (size_t i, lg_line_t *out);

/// Identity tables in enum order. `name` is the API id ("probe"), `title` the page label.
const char *lg_mod_name (lg_module_t mod);
const char *lg_mod_title (lg_module_t mod);
const char *lg_lvl_name (lg_level_t lvl);
bool lg_mod_by_name (const char *id, lg_module_t *mod);
bool lg_lvl_by_name (const char *name, lg_level_t *lvl);

/// One ring line as the /api/log item {"t":ms,"m":"probe","l":"info","s":"..."};
/// the text is JSON-escaped. Worst case 148 B - the streaming caller owns a 160 B local.
size_t lg_line_json (const lg_line_t *line, char *buf, size_t len);

/* One reader's callbacks. The firmware passes lock-wrapped accessors (main/lg.c); the host
   passes the bare ones - which is what makes the STREAM ASSEMBLY of /api/log host
   testable, and why the empty-chunk bug the board found (a zero-length send terminates a
   chunked response, cutting the body at the head) is now asserted by a host case (L6). */
typedef struct {
    size_t (*count) (void);
    bool (*get) (size_t i, lg_line_t *out);        /* i-th oldest held line */
} lg_source_t;

typedef bool (*lg_sink_t) (void *ctx, const char *data, size_t len);   /* false = stop */

/// The whole GET /api/log answer: head {"drops","lines","omitted","cap","run","log":[,
/// one chunk per line, "]}" - NEVER a zero-length send. limit 0 = all; it keeps the
/// NEWEST lines and counts the rest as omitted. Returns the sink's final verdict.
bool lg_log_stream (const lg_source_t *src, lg_sink_t sink, void *ctx,
                    int mod, int min_lvl, unsigned limit, uint16_t run);

/// The /api/hmlog alias: a BARE JSON array of plain strings, only LG_MOD_PROBE and
/// LG_MOD_HMRUN lines, capped at LG_HMLOG_MAX (the newest that fit), oldest first:
/// ["line 1","line 2"]. `omitted` (optional) receives the filtered-away count.
/// Returns bytes written. The shape is today's (main/hm_ring.c), the buffer is 3,072 B.
size_t lg_hmlog_json (char *buf, size_t len, size_t *omitted);
