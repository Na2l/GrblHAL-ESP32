/*
  hm_gcode.c - see hm_gcode.h. Pure C99, compiled on the host by tests/test_hm_gcode.c.
*/
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hm_gcode.h"

static void hmg_err (char *err, size_t errlen, unsigned line_no, const char *why)
{
    if(err && errlen)
        snprintf(err, errlen, "line %u: %s", line_no, why);
}

void hmg_init (hmg_t *g, hmg_offset_fn offset, void *offset_ctx, hmg_write_fn write, void *write_ctx)
{
    memset(g, 0, sizeof(*g));
    g->offset = offset;
    g->offset_ctx = offset_ctx;
    g->write = write;
    g->write_ctx = write_ctx;
    g->seg_mm = HMG_SEG_MM;
    g->tol_mm = HMG_TOL_MM;
    g->x = g->y = g->z = NAN;
    g->motion = -1;
    g->off_min = 1e9f;
    g->off_max = -1e9f;
}

/* Emit one motion line: N<line> G<m> X Y Z(+offset) [F]. */
static bool hmg_emit (hmg_t *g, unsigned line_no, int motion, float x, float y, float z,
                      const char *f, char *err, size_t errlen)
{
    char out[96];
    float off;

    if(!g->offset(x, y, &off, g->offset_ctx) || !isfinite(off)) {
        hmg_err(err, errlen, line_no, "no map offset at this X/Y");
        return false;
    }
    if(off < g->off_min) g->off_min = off;
    if(off > g->off_max) g->off_max = off;

    snprintf(out, sizeof(out), "N%u G%d X%.4f Y%.4f Z%.4f%s%s",
             line_no, motion, (double)x, (double)y, (double)(z + off), f[0] ? " F" : "", f);
    g->pieces++;

    if(!g->write(out, g->write_ctx)) {
        hmg_err(err, errlen, line_no, "write failed");
        return false;
    }
    return true;
}

bool hmg_line (hmg_t *g, const char *src, unsigned line_no, char *err, size_t errlen)
{
    char code[HMG_LINE_MAX];
    char fbuf[24] = "";
    size_t len = strlen(src), n = 0;
    bool has_x = false, has_y = false, has_z = false;
    char rest[HMG_LINE_MAX] = "";           /* non-motion words of this line (M/S/T/P, modal G) */
    size_t rn = 0;
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    int motion = g->motion;

    if(len >= HMG_LINE_MAX) {
        hmg_err(err, errlen, line_no, "line too long");
        return false;
    }

    if(line_no == 1 && strncmp(src, HMG_HEADER_TAG, strlen(HMG_HEADER_TAG)) == 0) {
        hmg_err(err, errlen, line_no, "file is already compensated");
        return false;
    }

    /* strip comments: (...) and ; to end of line */
    {
        int paren = 0;
        for(size_t i = 0; i < len; i++) {
            char c = src[i];
            if(paren) { if(c == ')') paren = 0; continue; }
            if(c == '(') { paren = 1; continue; }
            if(c == ';') break;
            if(c == '\r' || c == '\n') continue;
            code[n++] = (char)toupper((unsigned char)c);
        }
        code[n] = '\0';
    }

    /* no code at all: copy the line as it was (comment, blank, %) */
    {
        bool blank = true;
        for(size_t i = 0; i < n; i++)
            if(!isspace((unsigned char)code[i]) && code[i] != '%') { blank = false; break; }
        if(blank)
            return g->write(src, g->write_ctx) ? true : (hmg_err(err, errlen, line_no, "write failed"), false);
    }

    /* parse words */
    for(const char *p = code; *p; ) {
        char letter;
        char *end;
        const char *word;
        double v;

        if(isspace((unsigned char)*p)) { p++; continue; }
        word = p;
        letter = *p++;
        if(!isalpha((unsigned char)letter)) {
            hmg_err(err, errlen, line_no, "expressions/parameters are not supported");
            return false;
        }
        while(isspace((unsigned char)*p)) p++;
        v = strtod(p, &end);
        if(end == p) {
            hmg_err(err, errlen, line_no, "word without a number");
            return false;
        }

        switch(letter) {
            case 'G': {
                int gv = (int)lround(v * 10.0);     /* G38.2 -> 382 etc. */
                switch(gv) {
                    case 0:   motion = 0; break;
                    case 10:  motion = 1; break;
                    case 210: case 900: case 940: case 170: case 400: case 490: case 800:
                    case 540: case 610: case 640: case 40:            /* G21 G90 G94 G17 G40 G49 G80 G54 G61 G64 G4 */
                        rn += (size_t)snprintf(rest + rn, sizeof(rest) - rn, "%s%.*s", rn ? " " : "", (int)(end - word), word);
                        break;
                    case 20: case 30:
                        hmg_err(err, errlen, line_no, "G2/G3 arcs are not supported - export the file as lines");
                        return false;
                    case 910:
                        hmg_err(err, errlen, line_no, "G91 incremental is not supported");
                        return false;
                    case 200:
                        hmg_err(err, errlen, line_no, "G20 inches is not supported");
                        return false;
                    default:
                        hmg_err(err, errlen, line_no, "unsupported G code");
                        return false;
                }
                break;
            }
            case 'X': vx = (float)v; has_x = true; break;
            case 'Y': vy = (float)v; has_y = true; break;
            case 'Z': vz = (float)v; has_z = true; break;
            case 'F': snprintf(fbuf, sizeof(fbuf), "%.*s", (int)(end - p), p); break;
            case 'N': break;                                       /* source numbers are replaced */
            case 'M': case 'S': case 'T': case 'P':
                rn += (size_t)snprintf(rest + rn, sizeof(rest) - rn, "%s%.*s", rn ? " " : "", (int)(end - word), word);
                break;
            default:
                hmg_err(err, errlen, line_no, "unsupported axis or word");
                return false;
        }
        p = end;
    }

    g->motion = motion;

    if(!has_x && !has_y && !has_z) {
        /* no motion on this line (feed, spindle, tool, modes): copy it, numbered */
        char out[HMG_LINE_MAX + 16];
        snprintf(out, sizeof(out), "N%u %s", line_no, code);
        return g->write(out, g->write_ctx) ? true : (hmg_err(err, errlen, line_no, "write failed"), false);
    }

    /* The line's non-motion words (spindle, tool, modes) run BEFORE its motion in grbl's
       block order, so they go on their own line first. */
    if(rn) {
        char out[HMG_LINE_MAX + 16];
        snprintf(out, sizeof(out), "N%u %s", line_no, rest);
        if(!g->write(out, g->write_ctx)) {
            hmg_err(err, errlen, line_no, "write failed");
            return false;
        }
    }

    if(motion < 0) {
        hmg_err(err, errlen, line_no, "axis words before any G0/G1");
        return false;
    }

    {
        float x1 = has_x ? vx : g->x, y1 = has_y ? vy : g->y, z1 = has_z ? vz : g->z;

        if(isnan(x1) || isnan(y1) || isnan(z1)) {
            /* Z-only moves before X/Y is known (the opening "G0 Z5") cannot be compensated
               without a position; they run above the board, so pass them through unchanged. */
            if(!has_x && !has_y && has_z && motion == 0) {
                char out[HMG_LINE_MAX + 16];
                snprintf(out, sizeof(out), "N%u %s", line_no, code);
                g->z = z1;
                return g->write(out, g->write_ctx) ? true : (hmg_err(err, errlen, line_no, "write failed"), false);
            }
            hmg_err(err, errlen, line_no, "position not known yet (X, Y and Z must be set first)");
            return false;
        }

        if(motion == 1 && !isnan(g->x) && !isnan(g->y) && !isnan(g->z)) {
            float x0 = g->x, y0 = g->y, z0 = g->z;
            float dx = x1 - x0, dy = y1 - y0;
            float lxy = sqrtf(dx * dx + dy * dy);

            if(lxy > g->seg_mm) {
                float last_off, o;
                if(!g->offset(x0, y0, &last_off, g->offset_ctx) || !isfinite(last_off)) {
                    hmg_err(err, errlen, line_no, "no map offset at this X/Y");
                    return false;
                }
                for(float d = g->seg_mm; d < lxy; d += g->seg_mm) {
                    float t = d / lxy;
                    float px = x0 + dx * t, py = y0 + dy * t, pz = z0 + (z1 - z0) * t;
                    if(!g->offset(px, py, &o, g->offset_ctx) || !isfinite(o)) {
                        hmg_err(err, errlen, line_no, "no map offset at this X/Y");
                        return false;
                    }
                    if(fabsf(o - last_off) >= g->tol_mm) {
                        if(!hmg_emit(g, line_no, 1, px, py, pz, fbuf, err, errlen))
                            return false;
                        fbuf[0] = '\0';                    /* feed is modal: once is enough */
                        g->splits++;
                        last_off = o;
                    }
                }
            }
        }

        if(!hmg_emit(g, line_no, motion, x1, y1, z1, fbuf, err, errlen))
            return false;

        g->x = x1; g->y = y1; g->z = z1;
    }

    return true;
}
