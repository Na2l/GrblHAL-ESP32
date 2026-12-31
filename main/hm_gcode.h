/*
  hm_gcode.h - heightmap compensation of a G-code file, one line at a time.

  Pure module (no grbl, no vfs): the firmware feeds it the source file line by line and
  writes what it emits to /<project>/comp/<file>; the host test feeds it the same files.

  What it does to each line:
    - G1 with an X/Y move is split Klipper-style: walk the move in steps of `seg_mm`, and emit
      a piece whenever the map offset has changed by `tol_mm` or more since the last emitted
      point; the end point is always emitted. Every emitted point carries Z + offset(x, y).
    - G0 is not split (it travels above the board); its end point is compensated.
    - every emitted code line starts with N<source line>, so the job progress and any error
      name the line of the ORIGINAL file.
    - comments and blank lines are copied unchanged.

  What it refuses (returns false, err says which line and why) instead of guessing:
    G2/G3 arcs, G91 incremental, G20 inches, G53/G28/G30/G92/G10 and other G codes outside
    a small whitelist, parameters/expressions, axis words other than X/Y/Z, a move whose X/Y
    or Z is not known yet, a map lookup that fails, and a file that is already compensated.
*/
#pragma once

#include <stdbool.h>
#include <stddef.h>

#define HMG_HEADER_TAG "(HMCOMP v1"         // first line of every compensated file
#define HMG_LINE_MAX   256                  // longest source line accepted
#define HMG_SEG_MM     2.0f                 // walk step along a G1 move
#define HMG_TOL_MM     0.01f                // emit a piece when the offset moved this much

/* Offset (mm, + = up) to add to a work Z at work (x, y). false = no usable offset. */
typedef bool (*hmg_offset_fn) (float wx, float wy, float *offset, void *ctx);

/* Write one complete output line (no newline included). false = write failed. */
typedef bool (*hmg_write_fn) (const char *line, void *ctx);

typedef struct {
    hmg_offset_fn offset;
    hmg_write_fn write;
    void *offset_ctx;
    void *write_ctx;
    float seg_mm, tol_mm;
    float x, y, z;                          // current WORK position (NAN = unknown)
    int motion;                             // 0 = G0, 1 = G1, -1 = unknown
    unsigned pieces;                        // emitted motion lines
    unsigned splits;                        // extra pieces created by splitting
    float off_min, off_max;                 // offset range applied
} hmg_t;

void hmg_init (hmg_t *g, hmg_offset_fn offset, void *offset_ctx, hmg_write_fn write, void *write_ctx);

/* Compensate one source line (1-based number `line_no`). false + err on refusal. */
bool hmg_line (hmg_t *g, const char *src, unsigned line_no, char *err, size_t errlen);
