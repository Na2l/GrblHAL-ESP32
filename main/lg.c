/*
  lg.c - the firmware half of the diagnostic logger (docs/DESIGN_LOGGER.md §1, §3, §4).

  Everything that cannot be host tested lives here, in as little code as possible:
  the mutex around the ring's single memcpy, the esp_timer clock read at write time,
  the littlefs round trips (/cfg/log.json, /hm/last_run.bin, /hm/bundle.json), the
  grbl.on_state_change handler (row 12) and the soft-limit target it reports (row 14).

  Rules the guards enforce (design §8): no malloc/free, no filesystem work on the emit
  path, no formatting inside the mutex, no log call from an ISR or the planner.
*/

#include "driver.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_system.h"
#include "esp_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "grbl/alarms.h"
#include "grbl/driver_opts.h"
#include "grbl/hal.h"
#include "grbl/system.h"
#include "grbl/vfs.h"

#include "lg.h"
#include "log.h"

/* one definition of each path, prefixed with the littlefs mount (the plan's F2:
   littlefs mounts at LITTLEFS_MOUNT_DIR, so a bare "/cfg/..." resolves against nothing) */
#define LG_CFG_DIR     LITTLEFS_MOUNT_DIR "/cfg"
#define LG_CFG_PATH    LG_CFG_DIR "/log.json"
#define LG_HM_DIR      LITTLEFS_MOUNT_DIR "/hm"
#define LG_REC_PATH    LG_HM_DIR "/last_run.bin"
#define LG_BUNDLE_PATH LG_HM_DIR "/bundle.json"

static SemaphoreHandle_t lg_mutex;
static on_state_change_ptr lg_prev_state;

/* §5 row 14: hm_move_to captures the machine target it is about to ask for; the state
   handler below reports it if that ask ended in Alarm_SoftLimit. */
static float lg_motion_xyz[3];
static bool lg_motion_valid;

/* ---- the ring lock (design §1: "one short mutex around the ring memcpy") ------ */

static void lg_lock (void)
{
    if(lg_mutex)
        xSemaphoreTake(lg_mutex, portMAX_DELAY);
}

static void lg_unlock (void)
{
    if(lg_mutex)
        xSemaphoreGive(lg_mutex);
}

/* ---- the emit path ----------------------------------------------------------- */

void lg_emit (lg_module_t mod, lg_level_t lvl, const char *fmt, ...)
{
    lg_line_t line;
    char text[LG_EMIT_LOCAL];               /* 108-byte local, design §1 - format BEFORE the lock */
    va_list ap;
    int n;

    if(fmt == NULL || (unsigned)mod >= LG_MOD_COUNT)
        return;

    va_start(ap, fmt);
    n = vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    if(n < 0)
        return;

    line.ts_ms = (uint32_t)(esp_timer_get_time() / 1000);   /* taken at WRITE time (§2, guard L9) */
    line.run = lg_run_id();
    line.mod = (uint8_t)mod;
    line.lvl = (uint8_t)lvl;
    memcpy(line.text, text, sizeof(line.text));

    lg_lock();
    lg_ring_add(&line);                     /* the one memcpy; no fs, no report, no format inside */
    lg_unlock();

    /* Durable copy: the same line goes to the SD card log (/logs/session.log) through the
       EXISTING sink in main/log.c, which batches into a 1 KB ring and flushes once a second.
       The RAM ring above is the live view; this is the one that survives a reset. No HTTP,
       no bundle, no flash write per line. */
    {
        char sd[LG_EMIT_LOCAL + 32];
        snprintf(sd, sizeof(sd), "[%lu] %s %s %s\n", (unsigned long)line.ts_ms,
                 lg_mod_name(mod), lg_lvl_name(lvl), text);
        log_write(sd);
    }
}

/* readers take the same lock for the one-slot copy (httpd task vs grbl task) */
bool lg_ring_read (size_t i, lg_line_t *out)
{
    bool ok;

    lg_lock();
    ok = lg_ring_get(i, out);
    lg_unlock();

    return ok;
}

size_t lg_ring_lines (void)
{
    size_t n;

    lg_lock();
    n = lg_ring_count();
    lg_unlock();

    return n;
}

const char *lg_cfg_path (void) { return LG_CFG_PATH; }
const char *lg_record_path (void) { return LG_REC_PATH; }
const char *lg_bundle_path (void) { return LG_BUNDLE_PATH; }

void lg_motion_target (float x, float y, float z)
{
    lg_motion_xyz[0] = x;
    lg_motion_xyz[1] = y;
    lg_motion_xyz[2] = z;
    lg_motion_valid = true;
}

/* ---- the state handler (design §5 rows 12 + 14) ------------------------------- */

static const char *lg_state_name (sys_state_t state)
{
    if(state & STATE_ALARM) return "alarm";
    if(state & STATE_ESTOP) return "estop";
    if(state & STATE_SLEEP) return "sleep";
    if(state & STATE_TOOL_CHANGE) return "tool change";
    if(state & STATE_SAFETY_DOOR) return "door";
    if(state & STATE_HOLD) return "hold";
    if(state & STATE_JOG) return "jog";
    if(state & STATE_CYCLE) return "cycle";
    if(state & STATE_HOMING) return "homing";
    if(state & STATE_CHECK_MODE) return "check mode";

    return "idle";
}

static void lg_state_handler (sys_state_t state)
{
    /* F12: sys.alarm is cleared on any transition OUT of alarm (state_machine.c), so it
       is only meaningful read under STATE_ALARM - the same test main/ui.c:314 makes. */
    uint8_t alarm = (state & STATE_ALARM) ? (uint8_t)sys.alarm : 0;

    if(alarm != 0)
        LG_W(LG_MOD_MOTION, "state: %s, code %u", lg_state_name(state), (unsigned)alarm);
    else
        LG_I(LG_MOD_MOTION, "state: %s", lg_state_name(state));

    if(alarm == Alarm_SoftLimit && lg_motion_valid) {     /* row 14: the refused target */
        LG_W(LG_MOD_MOTION, "soft limit: refused target x=%.3f y=%.3f z=%.3f (alarm %u)",
             (double)lg_motion_xyz[0], (double)lg_motion_xyz[1], (double)lg_motion_xyz[2],
             (unsigned)alarm);
        lg_motion_valid = false;
    }

    if(lg_prev_state)
        lg_prev_state(state);
}

/* ---- littlefs round trips ----------------------------------------------------- */

static void lg_ensure_dir (const char *dir)
{
    vfs_stat_t st;

    if(vfs_stat(dir, &st) != 0)
        vfs_mkdir(dir);
}

static bool lg_file_write (const char *dir, const char *path, const void *data, size_t len)
{
    vfs_file_t *f;
    bool ok = false;

    lg_ensure_dir(dir);

    if((f = vfs_open(path, "w")) != NULL) {
        ok = vfs_write(data, 1, len, f) == len;
        vfs_close(f);
    }

    return ok;
}

static bool lg_file_read (const char *path, void *data, size_t cap, size_t *got)
{
    vfs_file_t *f;
    int n;

    *got = 0;

    if((f = vfs_open(path, "r")) == NULL)
        return false;

    n = vfs_read(data, 1, cap, f);
    vfs_close(f);

    if(n <= 0)
        return false;

    *got = (size_t)n;

    return true;
}

bool lg_cfg_save (const lg_cfg_t *cfg)
{
    char text[256];

    if(lg_cfg_format(cfg, text, sizeof(text)) == 0)
        return false;

    return lg_file_write(LG_CFG_DIR, LG_CFG_PATH, text, strlen(text));
}

bool lg_cfg_load (lg_cfg_t *cfg)
{
    char text[256];
    size_t got;
    lg_cfg_t next;

    /* the ONLY parse in the tree (guard L5): boot reads, POST writes, same codec */
    if(!lg_file_read(LG_CFG_PATH, text, sizeof(text) - 1, &got))
        return false;

    text[got] = '\0';

    if(!lg_cfg_parse(text, &next))          /* absent or version-mismatched -> defaults (§3) */
        return false;

    *cfg = next;

    return true;
}

bool lg_record_write (const lg_record_t *r)
{
    if(r == NULL)
        return false;

    /* the file IS the packed struct (lg_record_pack is a same-ABI memcpy; a reader
       validates magic/version via lg_record_unpack - §4) */
    return lg_file_write(LG_HM_DIR, LG_REC_PATH, r, sizeof(lg_record_t));
}

bool lg_record_read (lg_record_t *r)
{
    uint8_t blob[sizeof(lg_record_t)];
    size_t got;

    if(!lg_file_read(LG_REC_PATH, blob, sizeof(blob), &got))
        return false;

    return lg_record_unpack(blob, got, r);
}

/* ---- the debug bundle (design §2): one JSON file for the existing /api/file ----- */

static bool lg_bundle_chunk (vfs_file_t *f, const char *s)
{
    return vfs_write(s, 1, strlen(s), f) == strlen(s);
}

/* the bundle's ring section goes through the ONE writer (/api/log uses the same):
   a sink that appends to the open file, and a source that reads through the mutex.
   Fixing the stream fixed both readers at once - that was the point of lg_log_stream. */
static bool lg_sink_file (void *ctx, const char *data, size_t len)
{
    return vfs_write(data, 1, len, (vfs_file_t *)ctx) == len;
}

static const lg_source_t lg_fw_source = { lg_ring_lines, lg_ring_read };

bool lg_bundle_write (const char *diag_json)
{
    vfs_file_t *f;
    lg_cfg_t cfg;
    lg_record_t rec;
    char chunk[272];
    size_t n, i;

    lg_ensure_dir(LG_HM_DIR);

    if((f = vfs_open(LG_BUNDLE_PATH, "w")) == NULL)
        return false;

    lg_bundle_chunk(f, "{\"ok\":true,\"parts\":[\"diag\",\"cfg\",\"record\",\"log\"],\"diag\":");
    lg_bundle_chunk(f, diag_json && *diag_json ? diag_json : "{}");

    lg_cfg_get_all(&cfg);
    n = lg_cfg_format(&cfg, chunk, sizeof(chunk));
    lg_bundle_chunk(f, ",\"cfg\":");
    lg_bundle_chunk(f, n ? chunk : "{}");

    if(lg_record_read(&rec)) {
        n = lg_record_json_head(&rec, chunk, sizeof(chunk));
        if(n) {
            lg_bundle_chunk(f, ",\"record\":");
            lg_bundle_chunk(f, chunk);
            for(i = 0; i < rec.count && i < LG_REC_POINTS; i++)
                if(lg_record_point_json(&rec, (unsigned)i, chunk, sizeof(chunk)))
                    lg_bundle_chunk(f, chunk);
            lg_bundle_chunk(f, "]}");
        } else
            lg_bundle_chunk(f, ",\"record\":false");
    } else
        lg_bundle_chunk(f, ",\"record\":false");

    lg_bundle_chunk(f, ",\"log\":");

    /* the whole answer of GET /api/log, written as the bundle's log object -
       head, one chunk per line, "]}", never an empty chunk */
    {
        bool ok = lg_log_stream(&lg_fw_source, lg_sink_file, f, -1, LG_LVL_DEBUG, 0, lg_run_id());

        /* the stream's own answer already ends with "]}": the lines array and its object.
           One more brace closes the bundle; a second one made the file "...]}}}" and every
           JSON parser reject it with "Extra data" (found on the board, 671 B, char 670). */
        lg_bundle_chunk(f, "}");
        (void)ok;
        vfs_close(f);

        return ok;
    }
}

/* ---- boot ---------------------------------------------------------------------- */

void lg_init (void)
{
    lg_cfg_t cfg;
    unsigned i;
    bool from_file;

    lg_mutex = xSemaphoreCreateMutex();

    from_file = lg_cfg_load(&cfg);           /* boot read, the codec's only other call site */

    if(from_file)
        for(i = 0; i < LG_MOD_COUNT; i++)
            lg_set((lg_module_t)i, cfg.mods[i].on != 0, (lg_level_t)cfg.mods[i].lvl);

    lg_prev_state = grbl.on_state_change;
    grbl.on_state_change = lg_state_handler;

    lg_emit(LG_MOD_UI, LG_LVL_INFO, "logger up: reset %d, config %s, ring %u lines",
            (int)esp_reset_reason(), from_file ? "file" : "defaults", (unsigned)LG_RING_LINES);
}
