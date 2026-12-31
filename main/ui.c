/*
  ui.c - embedded web UI server (grblHAL ESP32 driver / MKS DLC32 MAX)

  Serves a self-contained single page app on port 80 plus a small JSON API.
  Replaces the stock ESP3D-WebUI page. See docs/WEBUI_DESIGN.md.

  Threading: HTTP handlers run in the esp_http_server task (core 0). They never
  touch grbl state directly: a snapshot task running in the grbl task context
  copies state/positions/pins ~10 Hz into `ui_status`. Commands are injected
  with grbl.enqueue_gcode() / protocol_enqueue_realtime_command().
*/

#include "driver.h"

#if UI_ENABLE

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_http_server.h"
#include "esp_app_format.h"
#include "esp_ota_ops.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_system.h"

#include "grbl/gcode.h"
#include "grbl/hal.h"
#include "grbl/machine_limits.h"
#include "grbl/probe.h"
#include "grbl/protocol.h"
#include "grbl/report.h"
#include "grbl/settings.h"
#include "grbl/spindle_control.h"
#include "grbl/state_machine.h"
#include "grbl/stream.h"
#include "grbl/system.h"
#include "grbl/task.h"
#include "grbl/vfs.h"

#include "sdcard/fs_stream.h"

#include "build_stamp.h"
#include "heightmap.h"
#include "hm_gcode.h"
#include "job.h"
#include "lg.h"
#include "motion_defaults.h"
#include "ui_seq.h"
#include "ota.h"
#include "ui.h"
#include "log.h"
#include "memmon.h"
#include "app_assets.h"   // generated: manifest, SW, icons, gzip + plain page

#define UI_HTTP_PORT 80
#define UI_JSON_MAX 3072

typedef struct {
    volatile uint32_t state;                // state_t is a bitmask: STATE_TOOL_CHANGE is bit 9
    volatile float pos[N_AXIS];
    volatile float mpos[N_AXIS];         // machine coords: pos + work offset
    volatile uint8_t limits;
    volatile uint8_t homed;              // axes_signals_t: which axes homed since reset
    volatile bool probe;
    volatile bool door;
    volatile bool estop;
    volatile bool spindle;
    volatile uint8_t alarm;
    volatile uint8_t last_alarm;
    volatile float wco_z;
    volatile uint32_t job_line;           // last line the stream reported, for the verdict
    volatile uint8_t tool;               // T number the parser holds (for the tool-change dialog)
    volatile uint8_t tc_flags;           // $341, so the UI can toggle one bit without clobbering others
    volatile uint8_t tc_mode;            // $342 tool change mode (0 = Manual)
    volatile uint32_t uptime_ms;
} ui_status_t;

static ui_status_t ui_status;
static httpd_handle_t ui_server = NULL;

// Park after a job (docs/TODO.md section 1): when the stream ends the tool is in
// the work, so retract and go back over the origin. This runs from the grbl task
// one command per snapshot, only while the machine is Idle - it never fights an
// alarm and never guesses a position.
static volatile uint8_t ui_park_step;        // 0 = idle, 1..4 = G90 / retract / G90 / XY
static uint8_t ui_job_error;                 // last_error of the file that ended
static uint32_t ui_job_end_line;
static on_file_end_ptr ui_on_file_end;
static on_program_completed_ptr ui_on_program_completed;
static volatile bool ui_job_verdict_done;    // one verdict per job, whoever reports it first
static volatile uint8_t ui_limits_seen;      // limit inputs seen since last clear
static uint8_t ui_limits_prev;

// ---------------------------------------------------------------------------
// Output capture (so the UI terminal can show replies): prefix the active
// stream writer, append to a bounded ring buffer.
// ---------------------------------------------------------------------------

#define UI_RB_SIZE 8192

static char ui_rb[UI_RB_SIZE];
static volatile uint32_t ui_rb_head, ui_rb_tail;
static stream_write_ptr ui_orig_write;

static IRAM_ATTR void ui_write (const char *s)
{
    const char *p = s;

    while(*s) {
        uint32_t next = (ui_rb_head + 1) % UI_RB_SIZE;
        if(next == ui_rb_tail)
            break;                          // drop when full
        ui_rb[ui_rb_head] = *s++;
        ui_rb_head = next;
    }

    log_write(p);                       // persistent copy on the SD card

    if(ui_orig_write)
        ui_orig_write(p);
}

// ---------------------------------------------------------------------------
// Snapshot (grbl task context)
// ---------------------------------------------------------------------------

// One command per tick while Idle: G90, retract 5 mm, G90, then G53 over the
// origin (machine coordinates = work zero + offset). Retract is relative on
// purpose - it does not depend on where the file stopped or on a Z reference.
// Runs one line of the requested sequence per tick, only while the machine is idle. The
// page asks for an action; the G-code lives here (ui_seq.c), one mover per action.
static void ui_seq_tick (void)
{
    char line[48];
    int r;

    if(!ui_seq_active())
        return;

    if(state_get() != STATE_IDLE || hal.stream.file != NULL) {
        if(state_get() & STATE_ALARM) {
            report_message("SEQ: cancelled by alarm", Message_Warning);
            ui_seq_cancel();
        }
        return;
    }

    for(int guard = 0; guard < 8 && ui_seq_active(); guard++) {
        r = ui_seq_peek(line, sizeof(line));
        if(r < 0) { ui_seq_cancel(); return; }
        if(r == 0) { ui_seq_commit(); continue; }      // this step is not needed
        if(!grbl.enqueue_gcode(line))
            return;                                    // busy: try again on the next tick
        ui_seq_commit();
        return;                                        // one line per tick
    }
}

static void ui_park_tick (void)
{
    char line[48];

    if(ui_park_step == 0)
        return;

    if(state_get() != STATE_IDLE || hal.stream.file != NULL) {
        if(state_get() & STATE_ALARM) {
            report_message("PARK: cancelled by alarm", Message_Warning);
            ui_park_step = 0;
        }
        return;
    }

    if(state_get() != STATE_IDLE || hal.stream.file != NULL) {
        if(state_get() & STATE_ALARM)
            ui_park_step = 0;               // an alarm outranks parking
        return;
    }

    switch(job_park_step(ui_park_step)) {
        case Job_Park_Absolute:
            strcpy(line, "G90");
            break;
        case Job_Park_Retract:
            {
                // A blind relative retract jams the axis when the head is already at the
                // top of travel: clamp it to the homed Z position.
                float mpos[N_AXIS];
                float up = 5.0f;

                system_convert_array_steps_to_mpos(mpos, sys.position);

                if(mpos[Z_AXIS] + up > sys.home_position[Z_AXIS])
                    up = sys.home_position[Z_AXIS] - mpos[Z_AXIS];

                if(up < 0.05f) {                 // no room left: nothing to retract
                    ui_park_step = 3;
                    return;
                }
                snprintf(line, sizeof(line), "G91G0Z%.3f", (double)up);
            }
            break;
        case Job_Park_Origin:
            {
                // Contains, not equals: homed is a mask of every axis (X, Y and Z here),
                // so comparing it to X|Y cancelled the move on a fully homed machine.
                uint8_t need = (uint8_t)(((uint8_t)1 << X_AXIS) | ((uint8_t)1 << Y_AXIS));
                coord_system_data_t g30;

                if((sys.homed.mask & need) != need) {
                    report_message("PARK: X/Y not homed, staying retracted", Message_Warning);
                    ui_park_step = 0;
                    return;
                }

                // The park target is the CONFIGURED G30 position read from settings - never
                // the parser's cached work offsets. Those read 0 once a program has ended or
                // the controller was reset, which turned this line into "G53 G0 X0 Y0": a
                // drive to machine zero, into the X/Y limit switches.
                if(!settings_read_coord_data(CoordinateSystem_G30, &g30) ||
                   (fabsf(g30.coord.values[X_AXIS]) < 0.001f && fabsf(g30.coord.values[Y_AXIS]) < 0.001f)) {
                    report_message("PARK: no G30 park position configured, staying retracted", Message_Info);
                    ui_park_step = 0;
                    return;
                }

                snprintf(line, sizeof(line), "G53G0X%.3fY%.3f",
                         (double)g30.coord.values[X_AXIS], (double)g30.coord.values[Y_AXIS]);
            }
            break;
        default:
            ui_park_step = 0;
            return;
    }

    // enqueue_gcode refuses while the previous command is still queued, so a slow
    // move just retries on the next tick.
    if(grbl.enqueue_gcode(line)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "PARK %u: %s", (unsigned)ui_park_step, line);
        report_message(msg, Message_Info);
        ui_park_step = ui_park_step >= JOB_PARK_STEPS ? 0 : (uint8_t)(ui_park_step + 1);
    }
}

// The verdict and the park, recorded once per job. Two paths can end a program - the
// stream reaching EOF and M2/M30 completing it - and which one fires depends on the
// file, so both report here.
static void ui_job_finished (void)
{
    if(ui_job_verdict_done)
        return;

    ui_job_verdict_done = true;
    heightmap_comp_set_precompensated(false);   // live compensation is back for anything after the job

    {
        // The stream has usually released its job info by the time a program completes,
        // so the last line the snapshot saw is the reliable number here.
        stream_job_t *job = stream_get_job_info();
        ui_job_end_line = job ? (uint32_t)job->line_number : ui_status.job_line;
        ui_job_error = gc_state.last_error != Status_OK ? (uint8_t)gc_state.last_error : 0;

        // What the heightmap compensation did during this job - the one number that says
        // whether it was in effect and by how much.
        {
            float lo, hi;
            char msg[128];
            uint32_t skipped;
            heightmap_comp_range(&lo, &hi);
            skipped = heightmap_skip_count();   // fail-open moves of this job (R7)
            if(heightmap_comp_count())
                snprintf(msg, sizeof(msg), "JOB: compensation on %lu moves, %u skipped, %.4f..%.4f mm",
                         (unsigned long)heightmap_comp_count(), (unsigned)skipped, (double)lo, (double)hi);
            else if(skipped)
                snprintf(msg, sizeof(msg), "JOB: no compensation applied - %u moves ran uncorrected (implausible offsets)",
                         (unsigned)skipped);
            else
                snprintf(msg, sizeof(msg), "JOB: no compensation applied (no map, or outside it)");
            report_message(msg, Message_Info);
#if CUTTER_COMP_ENABLE
            heightmap_comp_summary();   // design §5 row 8: the same numbers as ONE logger line per job
#endif
        }
    }

    // Parking needs a machine frame; without one, retracting to a coordinate would be
    // a move to a meaningless number.
    if(ui_park_step == 0 && (sys.homed.mask != 0) && (state_get() & STATE_ALARM) == 0)
        ui_park_step = 1;
}

// Chained: the SD plugin may have its own handlers; ours only notes what happened.
static status_code_t ui_job_end (vfs_file_t *handle, status_code_t status)
{
    if(ui_on_file_end != NULL)
        status = ui_on_file_end(handle, status);

    ui_job_finished();

    return status;
}

static void ui_program_completed (program_flow_t program_flow, bool check_mode)
{
    ui_job_finished();

    if(ui_on_program_completed != NULL)
        ui_on_program_completed(program_flow, check_mode);
}

static volatile bool ui_comp_seen;            // the compensated copy has started streaming
static volatile uint8_t ui_comp_wait;         // snapshots since the start, before it streamed

static void ui_snapshot_task (void *arg)
{
    axes_signals_t lim = {0};
    control_signals_t ctl = {0};
    probe_state_t probe = {0};
    spindle_t *spindle;

    ui_status.state = (uint32_t)state_get();
    // A stopped or reset job may end without the file-end callback: once the copy HAS streamed
    // and nothing streams any more, the precompensated flag must not survive into a terminal or
    // jog move. (Before the stream opens, ui_comp_seen is false, so the start is not undone.)
    if(heightmap_comp_precompensated()) {
        if(stream_is_file())
            ui_comp_seen = true;
        else if(ui_comp_seen || ++ui_comp_wait > 50) {     // 50 x 100 ms: $F never opened
            heightmap_comp_set_precompensated(false);
            ui_comp_seen = false;
        }
    }
    ui_status.alarm = (ui_status.state & STATE_ALARM) ? (uint8_t)sys.alarm : 0;
    if(ui_status.alarm != 0)
        ui_status.last_alarm = ui_status.alarm;
    // grbl's own machine position - exactly what the realtime status report
    // prints as MPos: steps/step_per_mm, so every offset (G54.., G92, tool) is
    // already accounted for. Do not derive it from WPos + WCO.
    system_convert_array_steps_to_mpos((float *)ui_status.mpos, sys.position);

    // Work position = machine - offsets, computed here rather than copied from
    // gc_state.position: the parser's cached position is not re-synced when an
    // offset changes (G10 L20), so right after zeroing it still held the machine
    // values and the UI showed X -213 instead of X 0.
    {
        uint_fast8_t idx;
        for(idx = 0; idx < N_AXIS; idx++)
            ui_status.pos[idx] = ui_status.mpos[idx] - gc_get_offset(idx, false);
    }

    if(hal.limits.get_state)
        lim = limit_signals_merge(hal.limits.get_state());
    if(hal.control.get_state)
        ctl = hal.control.get_state();
    if(hal.probe.get_state)
        probe = hal.probe.get_state();

    ui_status.limits = lim.mask;
    ui_status.homed = sys.homed.mask;
    ui_limits_seen |= (uint8_t)(lim.mask & ~ui_limits_prev);
    ui_limits_prev = lim.mask;
    {
        stream_job_t *job = stream_get_job_info();
        if(job != NULL)
            ui_status.job_line = (uint32_t)job->line_number;
    }
    ui_status.tool = gc_state.tool ? (uint8_t)gc_state.tool->tool_id : (uint8_t)settings.tool_id;
    ui_status.tc_flags = (uint8_t)((settings.flags.no_restore_position_after_M6 ? 0 : 0b001) |
                                   (settings.flags.tool_change_at_g30 ? 0b010 : 0) |
                                   (settings.flags.tool_change_fast_pulloff ? 0b100 : 0));
    ui_status.tc_mode = (uint8_t)settings.tool_change.mode;
    ui_status.probe = probe.triggered;
    ui_status.door = ctl.safety_door_ajar;
    ui_status.estop = ctl.e_stop;
    ui_status.wco_z = gc_get_offset(Z_AXIS, false);
    ui_status.uptime_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    ui_status.spindle = false;
    if((spindle = gc_spindle_get(-1)) != NULL)
        ui_status.spindle = spindle->state.on;

    // Keep the terminal capture attached if the active stream changed
    // (e.g. a client connected over telnet/WebUI after boot).
    if(hal.stream.write != NULL && hal.stream.write != ui_write) {
        ui_orig_write = hal.stream.write;
        hal.stream.write = ui_write;
    }

    ui_park_tick();
    ui_seq_tick();

    task_add_delayed(ui_snapshot_task, NULL, 100);
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static const char *ui_state_name (uint32_t state)
{
    if(state & STATE_ALARM)
        return "Alarm";

    if(state & STATE_SAFETY_DOOR)
        return "Door";

    if(state & STATE_ESTOP)
        return "E-Stop";

    if(state & STATE_HOLD)
        return "Hold";

    if(state & STATE_JOG)
        return "Jog";

    if(state & STATE_HOMING)
        return "Homing";

    if(state & STATE_TOOL_CHANGE)
        return "Tool change";

    if(state & STATE_CYCLE)
        return "Run";

    if(state & STATE_CHECK_MODE)
        return "Check";

    if(state & STATE_SLEEP)
        return "Sleep";

    return "Idle";
}

static bool ui_query (httpd_req_t *req, char *buf, size_t len)
{
    return httpd_req_get_url_query_str(req, buf, len) == ESP_OK;
}

static void ui_url_decode (char *s)
{
    char *d = s;

    while(*s) {
        if(*s == '%' && s[1] && s[2]) {
            char hex[3] = { s[1], s[2], 0 };
            *d++ = (char)strtol(hex, NULL, 16);
            s += 3;
        } else if(*s == '+') {
            *d++ = ' ';
            s++;
        } else
            *d++ = *s++;
    }

    *d = '\0';
}

static bool ui_query_str (httpd_req_t *req, const char *key, char *out, size_t len)
{
    char query[256];

    if(!ui_query(req, query, sizeof(query)))
        return false;

    if(httpd_query_key_value(query, key, out, len) != ESP_OK)
        return false;

    ui_url_decode(out);

    return true;
}

static float ui_query_float (httpd_req_t *req, const char *key, float def)
{
    char value[32];

    return ui_query_str(req, key, value, sizeof(value)) ? (float)atof(value) : def;
}

static void ui_json_escape (const char *in, char *out, size_t len)
{
    size_t o = 0;

    while(*in && o + 7 < len) {
        unsigned char c = (unsigned char)*in++;
        switch(c) {

            case '"':
            case '\\':
                out[o++] = '\\';
                out[o++] = (char)c;
                break;

            case '\n':
                out[o++] = '\\';
                out[o++] = 'n';
                break;

            case '\r':
                out[o++] = '\\';
                out[o++] = 'r';
                break;

            case '\t':
                out[o++] = '\\';
                out[o++] = 't';
                break;

            default:
                if(c < 0x20) {
                    o += (size_t)snprintf(out + o, len - o, "\\u%04x", c);
                } else
                    out[o++] = (char)c;
        }
    }

    out[o < len ? o : len - 1] = '\0';
}

static esp_err_t ui_send_json (httpd_req_t *req, const char *json)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t ui_ok (httpd_req_t *req, bool ok, const char *msg)
{
    char buf[160];

    if(ok || msg == NULL)
        snprintf(buf, sizeof(buf), "{\"ok\":%s}", ok ? "true" : "false");
    else
        snprintf(buf, sizeof(buf), "{\"ok\":false,\"msg\":\"%s\"}", msg);

    return ui_send_json(req, buf);
}

// ---------------------------------------------------------------------------
// Handlers
// ---------------------------------------------------------------------------

// The page is generated by scripts/gen_assets.py with the build stamp already
// substituted, both as plain text and as a precompressed gzip blob. Keeping the
// stamp at generation time is what makes a static gzip stream possible.
static bool ui_accepts_gzip (httpd_req_t *req)
{
    size_t len = httpd_req_get_hdr_value_len(req, "Accept-Encoding");

    if(len == 0 || len >= 128)
        return false;

    char enc[128];
    if(httpd_req_get_hdr_value_str(req, "Accept-Encoding", enc, sizeof(enc)) != ESP_OK)
        return false;

    return strstr(enc, "gzip") != NULL;
}

static esp_err_t ui_root_handler (httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");
    httpd_resp_set_hdr(req, "Expires", "0");
    httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");

    if(ui_accepts_gzip(req)) {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        return httpd_resp_send(req, (const char *)index_html_gz, (ssize_t)index_html_gz_len);
    }

    return httpd_resp_send(req, index_html, (ssize_t)strlen(index_html));
}

// The air-test UI, same serving rules as the stock page, own URI.
static esp_err_t ui_newui_handler (httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");
    httpd_resp_set_hdr(req, "Expires", "0");
    httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");

    if(ui_accepts_gzip(req)) {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        return httpd_resp_send(req, (const char *)newui_html_gz, (ssize_t)newui_html_gz_len);
    }

    return httpd_resp_send(req, newui_html, (ssize_t)strlen(newui_html));
}

// "Machine is set up" is a property of the controller, not of the browser that
// happened to dismiss the hint: it lives in the NVS partition, so it survives a
// reload, a different phone, and SD card removal.
#define UI_SETUP_NS   "cncui"
#define UI_SETUP_KEY  "setup_done"

static bool ui_setup_done (void)
{
    nvs_handle_t h;
    uint8_t done = 0;

    if(nvs_open(UI_SETUP_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, UI_SETUP_KEY, &done);
        nvs_close(h);
    }

    return done != 0;
}

// Which axes this machine actually has. Steppers give no feedback, so the
// operator declares it; everything else respects the mask (DRO, jog, wizard).
#define UI_AXES_KEY   "axes_mask"
#define UI_AXES_DEFAULT 0x07      // X | Y | Z

static uint8_t ui_axes_mask (void)
{
    nvs_handle_t h;
    uint8_t mask = UI_AXES_DEFAULT;

    if(nvs_open(UI_SETUP_NS, NVS_READONLY, &h) == ESP_OK) {
        if(nvs_get_u8(h, UI_AXES_KEY, &mask) != ESP_OK)
            mask = UI_AXES_DEFAULT;
        nvs_close(h);
    }

    return mask & ((1u << N_AXIS) - 1u);
}

static esp_err_t ui_axes_handler (httpd_req_t *req)
{
    char value[8];
    char letters[N_AXIS + 1];
    uint_fast8_t idx = 0, n = 0;

    if(req->method == HTTP_GET) {
        uint8_t mask = ui_axes_mask();
        char buf[64];
        for(idx = 0; idx < N_AXIS; idx++)
            if(mask & (1u << idx)) letters[n++] = idx < 3 ? (char)('X' + idx) : 'A';
        letters[n] = '\0';                       // NUL-terminate before printing
        snprintf(buf, sizeof(buf), "{\"ok\":true,\"mask\":%u,\"letters\":\"%s\"}", (unsigned)mask, letters);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, buf);
    }

    if(!ui_query_str(req, "mask", value, sizeof(value)))
        return ui_ok(req, false, "missing mask");

    uint8_t mask = (uint8_t)strtoul(value, NULL, 10) & ((1u << N_AXIS) - 1u);
    if(mask == 0)
        return ui_ok(req, false, "no axes selected");

    nvs_handle_t h;
    if(nvs_open(UI_SETUP_NS, NVS_READWRITE, &h) != ESP_OK)
        return ui_ok(req, false, "nvs open failed");

    esp_err_t err = nvs_set_u8(h, UI_AXES_KEY, mask);
    if(err == ESP_OK)
        err = nvs_commit(h);
    nvs_close(h);

    return ui_ok(req, err == ESP_OK, "nvs write failed");
}

static esp_err_t ui_setup_handler (httpd_req_t *req)
{
    char value[8];

    if(req->method == HTTP_GET) {
        char buf[64];
        snprintf(buf, sizeof(buf), "{\"ok\":true,\"done\":%s}", ui_setup_done() ? "true" : "false");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, buf);
    }

    bool done = ui_query_str(req, "done", value, sizeof(value)) ? (value[0] == '1') : true;

    nvs_handle_t h;
    if(nvs_open(UI_SETUP_NS, NVS_READWRITE, &h) != ESP_OK)
        return ui_ok(req, false, "nvs open failed");

    esp_err_t err = done ? nvs_set_u8(h, UI_SETUP_KEY, 1) : nvs_erase_key(h, UI_SETUP_KEY);
    if(err == ESP_OK)
        err = nvs_commit(h);
    nvs_close(h);

    return ui_ok(req, err == ESP_OK, "nvs write failed");
}

static double ui_num (float v)
{
    return isfinite(v) ? (double)v : 0.0;      // an unwired axis must not emit NaN
}

static esp_err_t ui_status_handler (httpd_req_t *req)
{
    char buf[768];

    snprintf(buf, sizeof(buf),
             "{\"state\":\"%s\",\"x\":%.3f,\"y\":%.3f,\"z\":%.3f,"
#if N_AXIS > 3
             "\"a\":%.3f,"
#endif
             "\"mx\":%.3f,\"my\":%.3f,\"mz\":%.3f,"
             "\"limits\":%u,\"limits_seen\":%u,\"homed\":%u,\"alarm\":%u,\"last_alarm\":%u,"
             "\"probe\":%s,\"door\":%s,\"estop\":%s,"
             // clearance_mm is the firmware's own number (main/motion_defaults.h), so the
             // page never has to carry a copy of it: the wizard reads it from here.
             "\"spindle\":%s,\"wco_z\":%.3f,\"clearance_mm\":%.3f,\"uptime\":%lu}",
             // Live state, not ui_status: the snapshot is 100 ms old, and a tool change
             // that started in between made the UI show "Idle" over a suspended job - so
             // the dialog never opened.
             (gc_state.flags.tool_change || (state_get() & STATE_TOOL_CHANGE)) ? "Tool change"
                                                                              : ui_state_name((uint32_t)state_get()),
             ui_num(ui_status.pos[X_AXIS]), ui_num(ui_status.pos[Y_AXIS]), ui_num(ui_status.pos[Z_AXIS]),
#if N_AXIS > 3
             ui_num(ui_status.pos[3]),
#endif
             ui_num(ui_status.mpos[X_AXIS]), ui_num(ui_status.mpos[Y_AXIS]), ui_num(ui_status.mpos[Z_AXIS]),
             (unsigned)ui_status.limits,
             (unsigned)ui_limits_seen,
             (unsigned)ui_status.homed,
             (unsigned)ui_status.alarm,
             (unsigned)ui_status.last_alarm,
             ui_status.probe ? "true" : "false",
             ui_status.door ? "true" : "false",
             ui_status.estop ? "true" : "false",
             ui_status.spindle ? "true" : "false",
             ui_num(ui_status.wco_z),
             (double)PCB_CLEARANCE_MM,
             (unsigned long)ui_status.uptime_ms);

    return ui_send_json(req, buf);
}

static esp_err_t ui_info_handler (httpd_req_t *req)
{
    const esp_app_desc_t *desc = esp_ota_get_app_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    char buf[896];
    // The app descriptor's version is baked when CMake configures the build, so
    // it lags behind incremental builds. Report the compiled-in stamp instead,
    // the same one the UI header shows.
    char version[80];
    char mem[200];                  // memmon: min free heap, largest block, stack margins

    memmon_note_httpd();            // this handler runs on the web server task
    memmon_json(mem, sizeof(mem));

    if(running)
        esp_ota_get_state_partition(running, &state);

    snprintf(version, sizeof(version), "%s-%s%s", BUILD_BRANCH, BUILD_COMMIT,
             BUILD_DIRTY[0] ? "-dirty" : "");

    snprintf(buf, sizeof(buf),
             "{\"version\":\"%s\",\"project\":\"%s\",\"idf\":\"%s\","
             "\"date\":\"%s\",\"time\":\"%s\",\"built\":\"%s\",\"api\":1,\"reset_reason\":%d,"
             "\"branch\":\"%s\",\"commit\":\"%s\",\"dirty\":\"%s\",\"core\":\"%s\",\"board\":\"%s\","
             "\"slot\":\"%s\",\"ota_state\":%d,\"free_heap\":%u,\"uptime\":%lu,%s}",
             version,
             desc ? desc->project_name : "?",
             desc ? desc->idf_ver : "?",
             desc ? desc->date : "?",
             desc ? desc->time : "?",
             BUILD_STAMP,
             (int)esp_reset_reason(),
             BUILD_BRANCH, BUILD_COMMIT, BUILD_DIRTY, BUILD_CORE,
#ifdef BOARD_NAME
             BOARD_NAME,
#else
             "?",
#endif
             running ? running->label : "?",
             (int)state,
             (unsigned)esp_get_free_heap_size(),
             (unsigned long)ui_status.uptime_ms,
             mem);

    return ui_send_json(req, buf);
}

static esp_err_t ui_command_handler (httpd_req_t *req)
{
    char line[192];
    int len = httpd_req_recv(req, line, sizeof(line) - 1);

    if(len <= 0)
        return ui_ok(req, false, "empty");

    line[len] = '\0';

    while(len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
        line[--len] = '\0';

    if(len == 0)
        return ui_ok(req, false, "empty");

    // Every command the UI sends is echoed to the log with its arguments: when a
    // command "does nothing", the first question is whether it arrived intact.
    {
        char echo[208];
        snprintf(echo, sizeof(echo), "> %s" ASCII_EOL, line);
        log_write(echo);
    }

    // grbl.enqueue_gcode() refuses while the controller is in ALARM, which made
    // the UI's own Unlock ($X) button useless exactly when it is needed. System
    // commands are run in the grbl task instead.
    return ui_ok(req, grbl.enqueue_gcode(line), "busy");
}

// Feed a byte the way an input character is fed. NOT straight to
// protocol_enqueue_realtime_command(): while a tool change is pending the active stream
// installs its own handler (stream.c:237, await_toolchange_ack), and calling the protocol
// handler directly bypassed it - the 0xA3 never reached the stream, so a tool change
// could not be released from the UI at all.
static bool ui_rt_command (uint8_t c)
{
    // CMD_TOOL_ACK is a stream-level byte: only a suspended stream consumes it, and it
    // restores the input handler. Everything else belongs to the realtime dispatcher,
    // which is also what clears a pending tool change on cycle start (protocol.c:1043) -
    // sending 0x7E through the stream handler instead meant it never got there.
    if(c == CMD_TOOL_ACK)
        return stream_inject_rt(c);

    bool ok = protocol_enqueue_realtime_command(c);

    return ok || stream_inject_rt(c);      // streams that redirect input still see it
}

static esp_err_t ui_realtime_handler (httpd_req_t *req)
{
    char value[8];

    if(!ui_query_str(req, "c", value, sizeof(value)))
        return ui_ok(req, false, "missing c");

    return ui_ok(req, ui_rt_command((uint8_t)strtol(value, NULL, 16)), "busy");
}

// ---------------------------------------------------------------------------
// Job runner. The streaming itself is the SD card plugin ($F=<file>); these
// endpoints expose it and report progress. One function builds the job JSON so
// the poll and the start/stop replies cannot drift apart.

static size_t ui_job_total_lines;     // line count of the file being run, 0 if unknown
static char ui_job_last_file[JOB_PATH_MAX];   // the file those numbers belong to
static char ui_job_comp_file[JOB_PATH_MAX];   // the compensated copy that runs, "" = the source runs

// ---- compensated copy (/<dir>/comp/<name>) ----------------------------------------------------
// With a ready map the job runs a COMPENSATED COPY of the file: every G1 split along the map
// (hm_gcode.c) and every Z corrected. The source is never touched. The copy's first line records
// what it was built from; it is rebuilt whenever that no longer matches - another map, the mirror
// switched, or the source changed - so a stale copy can never run.

static bool ui_comp_offset (float wx, float wy, float *off, void *ctx)
{
    (void)ctx;
    if(heightmap_get_mirror_x()) {
        const heightmap_t *hm = heightmap_get();
        if(hm)
            wx = hm_mirror_x(wx, hm->x0, hm->dx, hm->n);
    }
    return heightmap_offset(wx, wy, 0.0f, off) && hm_comp_decide(true, *off) == Hm_Comp_Apply;
}

static bool ui_comp_write (const char *line, void *ctx)
{
    vfs_file_t *f = (vfs_file_t *)ctx;
    return vfs_puts(line, f) >= 0 && vfs_puts("\n", f) >= 0;
}

// /a/b/top.nc -> /a/b/comp/top.nc (false when it does not fit)
static bool ui_comp_path (const char *src, char *dir, char *out, size_t len)
{
    const char *leaf = strrchr(src, '/');
    int w;

    if(leaf == NULL)
        return false;
    w = snprintf(dir, len, "%.*s/comp", (int)(leaf - src), src);
    if(w < 0 || (size_t)w >= len)
        return false;
    w = snprintf(out, len, "%s%s", dir, leaf);
    return w > 0 && (size_t)w < len;
}

// The provenance line: source size + mtime, map checksum, mirror, split settings.
static void ui_comp_header (const char *src, const vfs_stat_t *st, char *buf, size_t len)
{
    snprintf(buf, len, HMG_HEADER_TAG " src=%s size=%lu mtime=%lld map=0x%08lx mirror_x=%u seg=%.2f tol=%.3f)",
             src, (unsigned long)st->st_size,
#ifdef ESP_PLATFORM
             (long long)st->st_mtim,
#else
             (long long)st->st_mtime,
#endif
             (unsigned long)heightmap_checksum(), (unsigned)heightmap_get_mirror_x(),
             (double)HMG_SEG_MM, (double)HMG_TOL_MM);
}

// Is `comp` a copy built from exactly this source, map and mirror?
static bool ui_comp_fresh (const char *comp, const char *want)
{
    vfs_file_t *f = vfs_open(comp, "r");
    char line[200];
    size_t n = 0;
    char c;

    if(f == NULL)
        return false;
    while(n < sizeof(line) - 1 && vfs_read(&c, 1, 1, f) == 1 && c != '\n')
        line[n++] = c;
    line[n] = '\0';
    vfs_close(f);

    return strcmp(line, want) == 0;
}

// Build /<dir>/comp/<name> from `src`. Written to .tmp first, renamed only when complete.
static bool ui_comp_build (const char *src, const char *dir, const char *comp, const char *header,
                           char *err, size_t errlen)
{
    char tmp[JOB_PATH_MAX + 8], line[HMG_LINE_MAX];
    vfs_file_t *in, *out;
    hmg_t g;
    unsigned ln = 0;
    size_t n = 0;
    bool ok = true, overflow = false;
    char c;

    snprintf(tmp, sizeof(tmp), "%s.tmp", comp);
    vfs_mkdir(dir);                                    // exists already: fine

    if((in = vfs_open(src, "r")) == NULL) {
        snprintf(err, errlen, "cannot read %s", src);
        return false;
    }
    if((out = vfs_open(tmp, "w")) == NULL) {
        vfs_close(in);
        snprintf(err, errlen, "cannot write %s", tmp);
        return false;
    }

    hmg_init(&g, ui_comp_offset, NULL, ui_comp_write, out);
    ok = ui_comp_write(header, out);

    while(ok) {
        size_t got = vfs_read(&c, 1, 1, in);
        if(got == 1 && c != '\n') {
            if(n < sizeof(line) - 1)
                line[n++] = c;
            else
                overflow = true;
            continue;
        }
        if(got != 1 && n == 0)
            break;                                     // EOF, nothing pending
        line[n] = '\0';
        if(overflow) {
            snprintf(err, errlen, "line %u: line too long", ln + 1);
            ok = false;
            break;
        }
        ok = hmg_line(&g, line, ++ln, err, errlen);
        n = 0;
        if(got != 1)
            break;                                     // last line had no newline
    }

    vfs_close(in);
    vfs_close(out);

    if(ok) {
        vfs_unlink(comp);
        if(vfs_rename(tmp, comp) != 0) {
            snprintf(err, errlen, "cannot rename %s", tmp);
            ok = false;
        }
    }
    if(!ok)
        vfs_unlink(tmp);
    else {
        char msg[160];
        snprintf(msg, sizeof(msg), "COMP built %s: %u lines, %u moves (%u split), offset %.4f..%.4f mm",
                 comp, ln, g.pieces, g.splits, (double)g.off_min, (double)g.off_max);
        report_message(msg, Message_Info);
    }

    return ok;
}

/* What runs for `src`: the source itself with no map, or its compensated copy (rebuilt when
   stale). false + err when a map is ready but the copy cannot be built - the job must not run
   uncompensated by surprise. */
static bool ui_comp_prepare (const char *src, char *run, size_t runlen, char *err, size_t errlen)
{
    char dir[JOB_PATH_MAX], comp[JOB_PATH_MAX], header[200];
    vfs_stat_t st;

    ui_job_comp_file[0] = '\0';
    snprintf(run, runlen, "%s", src);

    if(heightmap_get_state() != Heightmap_Ready)
        return true;                                   // no map: the source runs as it is

    if(!ui_comp_path(src, dir, comp, sizeof(comp))) {
        snprintf(err, errlen, "path too long for the compensated copy");
        return false;
    }
    if(vfs_stat(src, &st) != 0) {
        snprintf(err, errlen, "file not found");
        return false;
    }

    ui_comp_header(src, &st, header, sizeof(header));
    if(!ui_comp_fresh(comp, header) && !ui_comp_build(src, dir, comp, header, err, errlen))
        return false;

    snprintf(run, runlen, "%s", comp);
    snprintf(ui_job_comp_file, sizeof(ui_job_comp_file), "%s", comp);
    return true;
}

// GET/POST /api/hmcomp?path=/<proj>/top.nc - the compensated copy on demand. GET reports
// what is on the card (exists/fresh/path); POST creates or recreates it: the same build
// the job path runs, forced here so the operator can have the file before the job does.
// A ready map is required - the offsets ARE the compensation, and a copy built without
// one would be a lie in the header. The source file is never touched.
static esp_err_t ui_hmcomp_handler (httpd_req_t *req)
{
    char path[JOB_PATH_MAX] = "";
    char dir[JOB_PATH_MAX], comp[JOB_PATH_MAX], header[200], err[120], out[JOB_PATH_MAX + 96];
    vfs_stat_t st;
    bool fresh = false, exists = false;

    if(!ui_query_str(req, "path", path, sizeof(path)) || path[0] != '/')
        return ui_ok(req, false, "bad path");
    if(!ui_comp_path(path, dir, comp, sizeof(comp)))
        return ui_ok(req, false, "path too long for the compensated copy");

    if(req->method == HTTP_GET) {
        if(vfs_stat(comp, &st) == 0) {
            exists = true;
            // The provenance header names the SOURCE's size and mtime: stat the source,
            // not the copy, or freshness can never match (the copy's own stat is different).
            vfs_stat_t src;
            if(vfs_stat(path, &src) == 0) {
                ui_comp_header(path, &src, header, sizeof(header));
                fresh = ui_comp_fresh(comp, header);
            }
        }
        snprintf(out, sizeof(out), "{\"ok\":true,\"exists\":%s,\"fresh\":%s,\"path\":\"%s\"}",
                 exists ? "true" : "false", fresh ? "true" : "false", comp);
        return ui_send_json(req, out);
    }

    if(heightmap_get_state() != Heightmap_Ready)
        return ui_ok(req, false, "a ready heightmap is required first");
    if(vfs_stat(path, &st) != 0)
        return ui_ok(req, false, "file not found");

    ui_comp_header(path, &st, header, sizeof(header));
    // The button says "create / recreate": every click rebuilds and overwrites. The
    // old copy lives until the atomic rename below, so a failed build never leaves
    // the project without one; the freshness check stays a read-only status report.
    if(!ui_comp_build(path, dir, comp, header, err, sizeof(err)))
        return ui_ok(req, false, err);

    snprintf(out, sizeof(out), "{\"ok\":true,\"rebuilt\":true,\"path\":\"%s\"}", comp);
    return ui_send_json(req, out);
}

static size_t ui_job_count_lines (const char *path)
{
    vfs_file_t *file;
    char c;
    size_t lines = 0;

    // Files here are a few hundred lines; counting once at start is cheaper than
    // carrying a second reader through the stream.
    if(path == NULL || (file = vfs_open(path, "r")) == NULL)
        return 0;

    while(vfs_read(&c, 1, 1, file) == 1) {
        if(c == '\n')
            lines++;
    }

    vfs_close(file);

    return lines;
}

static int ui_job_json (char *buf, size_t len)
{
    stream_job_t *job = stream_get_job_info();
    sys_state_t state = state_get();
    job_state_t js = job_state_from(job != NULL,
                                    (state & (STATE_HOLD|STATE_TOOL_CHANGE)) != 0,
                                    (state & STATE_ALARM) != 0);

    if(job == NULL)
        // The line count outlives the job: report the FILE it belongs to as well, or a page for
        // another file reads the previous file's total as its own (drills.nc showing top.nc's
        // 11911 lines). The UI compares the two names and shows the numbers as "last run".
        return snprintf(buf, len, "{\"state\":\"%s\",\"file\":\"%s\",\"comp\":\"%s\",\"line\":0,\"total\":%u,\"percent\":0}",
                        job_state_name(js), ui_job_last_file, ui_job_comp_file, (unsigned)ui_job_total_lines);

    /* "file" is the SOURCE the operator chose; "comp" is the compensated copy that streams.
       The copy numbers its lines N<source line>, so "line" is a line of the source. */
    return snprintf(buf, len,
                    "{\"state\":\"%s\",\"file\":\"%s\",\"comp\":\"%s\",\"line\":%lu,\"total\":%u,\"percent\":%u}",
                    job_state_name(js), ui_job_comp_file[0] ? ui_job_last_file : job->name, ui_job_comp_file,
                    (unsigned long)job->line_number, (unsigned)ui_job_total_lines,
                    job_percent(job->pos, job->size));
}

static esp_err_t ui_ok_job (httpd_req_t *req, bool ok, const char *msg)
{
    char job[288], buf[448];

    ui_job_json(job, sizeof(job));

    if(ok || msg == NULL)
        snprintf(buf, sizeof(buf), "{\"ok\":%s,\"job\":%s}", ok ? "true" : "false", job);
    else
        snprintf(buf, sizeof(buf), "{\"ok\":false,\"msg\":\"%s\",\"job\":%s}", msg, job);

    return ui_send_json(req, buf);
}

// POST /api/job?path=/<project>/<file>   start
// POST /api/job?action=pause|resume      hold / cycle start (tool change: ack byte)
static esp_err_t ui_job_handler (httpd_req_t *req)
{
    char path[JOB_PATH_MAX], action[8], line[JOB_PATH_MAX + 4], run[JOB_PATH_MAX], err[96];
    vfs_stat_t st;

    if(ui_query_str(req, "action", action, sizeof(action))) {
        if(!strcmp(action, "pause"))
            return ui_ok_job(req, ui_rt_command(CMD_FEED_HOLD), "busy");
        if(!strcmp(action, "resume")) {
            // While a tool change is pending only the ack byte releases the stream;
            // cycle start there is silently ignored (docs/TODO.md section 2). Say which
            // one was sent: a hang must be diagnosable from the job log.
            bool tc = (state_get() & STATE_TOOL_CHANGE) != 0 || gc_state.flags.tool_change;
            bool ok;

            if(tc) {
                // Cycle start is what clears the pending tool change (and it resumes the
                // stream); the ack byte then restores an input handler a streaming build
                // may have swapped out. Order matters: flag first, then the byte.
                ok = ui_rt_command(CMD_CYCLE_START);
                stream_inject_rt(CMD_TOOL_ACK);
                report_message("Tool change: cycle start + ack 0xA3", Message_Info);
            } else {
                ok = ui_rt_command(CMD_CYCLE_START);
                report_message("Cycle start 0x81", Message_Info);
            }

            return ui_ok_job(req, ok, "busy");
        }
        return ui_ok_job(req, false, "unknown action");
    }

    if(!ui_query_str(req, "path", path, sizeof(path)))
        return ui_ok_job(req, false, "missing path");
    if(!job_path_ok(path))
        return ui_ok_job(req, false, "bad path");
    if(stream_is_file())
        return ui_ok_job(req, false, "job already running");
    if(state_get() != STATE_IDLE)
        return ui_ok_job(req, false, "machine not idle");
    if(sys.homed.mask == 0)
        return ui_ok_job(req, false, "not homed");
    if(vfs_stat(path, &st) != 0 || st.st_mode.directory)
        return ui_ok_job(req, false, "file not found");

    // With a map the compensated copy runs (built or rebuilt here); without one the source.
    if(!ui_comp_prepare(path, run, sizeof(run), err, sizeof(err))) {
        // 47 chars of prose + path + err must fit without the compiler's truncation
        // warning becoming an error (JOB_PATH_MAX + err + prose < 224).
        char msg[224];
        snprintf(msg, sizeof(msg), "JOB refused: compensated copy of %s not built - %s", path, err);
        report_message(msg, Message_Warning);
        return ui_ok_job(req, false, err);
    }
    ui_comp_seen = false;
    ui_comp_wait = 0;
    heightmap_comp_set_precompensated(ui_job_comp_file[0] != '\0');

    heightmap_comp_reset();                  // compensation range is per job
    ui_job_total_lines = ui_job_count_lines(path);
    strncpy(ui_job_last_file, path, sizeof(ui_job_last_file) - 1);
    ui_job_last_file[sizeof(ui_job_last_file) - 1] = '\0';
    ui_job_error = 0;
    ui_job_end_line = 0;
    ui_park_step = 0;
    ui_job_verdict_done = false;

    snprintf(line, sizeof(line), "$F=%s", run);

    // What the job starts from: the frame it will run in, and whether a map is in play. A
    // wrong offset or a stale map is visible here and nowhere else.
    {
        char msg[160];
        snprintf(msg, sizeof(msg), "JOB start %s%s | wco %.2f,%.2f,%.2f | work %.2f,%.2f,%.2f | map %s",
                 path, ui_job_comp_file[0] ? " (compensated copy)" : "",
                 (double)gc_get_offset(X_AXIS,false), (double)gc_get_offset(Y_AXIS,false),
                 (double)gc_get_offset(Z_AXIS,false),
                 (double)ui_status.pos[X_AXIS], (double)ui_status.pos[Y_AXIS], (double)ui_status.pos[Z_AXIS],
                 heightmap_get_state() == Heightmap_Ready ? "ready" : "none");
        report_message(msg, Message_Info);
    }

    return ui_ok_job(req, grbl.enqueue_gcode(line), "busy");
}

// DELETE /api/job - soft reset: ends the stream and leaves the machine Idle.
// Tool change settings: mode, parking options and the stored park position, read on demand
// by the settings card. Read here rather than in /api/poll: settings_read_coord_data() goes
// through the NVS layer and rewrites a zero vector if the stored entry fails its checksum,
// which is not something to do four times a second.
// GET/POST /api/hmflip: the machine-level X mirror of the surface map, a TEST switch. POST ?on=0|1
// sets it for this boot only - it is not stored, every boot starts with it OFF (operator,
// 2026-12-29: the flag exists to retest a failed job). GET reports the current state.
static esp_err_t ui_hmflip_handler (httpd_req_t *req)
{
    if(req->method == HTTP_POST) {
        char value[8] = "";
        if(ui_query_str(req, "on", value, sizeof(value)))
            heightmap_set_mirror_x(value[0] == '1');
    }
    char buf[48];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"mirrorX\":%u}", (unsigned)heightmap_get_mirror_x());
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t ui_toolchange_handler (httpd_req_t *req)
{
    char buf[256];
    coord_system_data_t g30;
    bool has_g30 = settings_read_coord_data(CoordinateSystem_G30, &g30);

    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"mode\":%u,\"opts\":%u,\"has_g30\":%s,"
             "\"x\":%.3f,\"y\":%.3f,\"z\":%.3f,\"tool\":%d,\"pending\":%d}",
             (unsigned)settings.tool_change.mode,
             (unsigned)((settings.flags.no_restore_position_after_M6 ? 0 : 0b001) |
                        (settings.flags.tool_change_at_g30 ? 0b010 : 0) |
                        (settings.flags.tool_change_fast_pulloff ? 0b100 : 0)),
             has_g30 ? "true" : "false",
             (double)g30.coord.values[X_AXIS],
             (double)g30.coord.values[Y_AXIS],
             (double)g30.coord.values[Z_AXIS],
             gc_state.tool ? (int)gc_state.tool->tool_id : -1,
             (int)gc_state.tool_pending);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, buf);
}

// Tool-change re-probe (operator flow, 2026-12-23): M6 parks, the bit is swapped, and
// THEN the operator jogs over copper and presses "Probe Z0 here" in the dialog - or
// presses OK to keep the previous bit's zero when the bits are the same length.
// The search cannot be a queued G38.3: during Tool change the planner is suspended and
// enqueued moves only run after resume, i.e. after the holes that need the new zero.
// Jog ($J) does run in this state, so the search is a sequence of 0.1 mm jogs with a
// probe-pin poll between them, capped at a 5 mm window; on contact the touch becomes
// work Z0, on no contact the zero is left alone and the operator told.
static bool tp_active;
static int tp_steps;

static void ui_toolprobe_tick (void *arg)
{
    if(!tp_active)
        return;

    if(state_get() != STATE_TOOL_CHANGE) {      // resumed, stopped or alarmed
        tp_active = false;
        return;
    }

    probe_state_t probe = {0};
    if(hal.probe.get_state)
        probe = hal.probe.get_state();

    if(probe.triggered) {
        float mz = (float)sys.position[Z_AXIS] / settings.axis[Z_AXIS].steps_per_mm;
        gc_state.modal.g5x_offset.data.coord.values[Z_AXIS] += mz - gc_get_offset(Z_AXIS, false);
        tp_active = false;
        report_message("TOOL CHANGE: Z0 re-probed at the new bit's touch", Message_Info);
        return;
    }

    if(tp_steps >= 50) {                        // 50 x 0.1 mm: the search window
        tp_active = false;
        report_message("TOOL CHANGE: probe found no contact - Z0 unchanged", Message_Warning);
        return;
    }

    if(grbl.enqueue_gcode("$J=G91 Z-0.100 F120")) {
        tp_steps++;
        task_add_delayed(ui_toolprobe_tick, NULL, 120);
    } else {
        task_add_delayed(ui_toolprobe_tick, NULL, 60);   // queue busy: retry, uncounted
    }
}

static esp_err_t ui_toolchange_post (httpd_req_t *req)
{
    char action[16] = "";
    ui_query_str(req, "action", action, sizeof(action));

    if(strcmp(action, "probe"))
        return ui_ok(req, false, "unknown action");
    if(state_get() != STATE_TOOL_CHANGE)
        return ui_ok(req, false, "not in tool change");
    if(tp_active)
        return ui_ok(req, false, "probe already running");

    tp_active = true;
    tp_steps = 0;
    task_add_delayed(ui_toolprobe_tick, NULL, 50);
    return ui_ok(req, true, NULL);
}

// Stop in two steps: feed hold first, then reset once the planner has stopped. A reset
// taken while a cycle is moving leaves the controller in Alarm 3 (abort during cycle),
// which the operator then has to unlock - the job should end in Idle instead.
static void ui_job_stop_tick (void *arg)
{
    static uint_fast8_t tries;
    static uint8_t still;
    static int32_t last[N_AXIS];
    uint_fast8_t idx;
    bool moving = false;

    if(tries == 0) {                              // first call: take the position
        for(idx = 0; idx < N_AXIS; idx++)
            last[idx] = (int32_t)sys.position[idx];
        still = 0;
    }

    tries++;

    // Wait for the AXES to stop, not for the state: a feed hold changes the state to HOLD
    // at once while the planner is still decelerating, and a reset taken then aborts the
    // cycle (Alarm 3).
    for(idx = 0; idx < N_AXIS; idx++)
        moving |= last[idx] != (int32_t)sys.position[idx];

    for(idx = 0; idx < N_AXIS; idx++)
        last[idx] = (int32_t)sys.position[idx];

    still = moving ? 0 : (uint8_t)(still + 1);

    if(still < 3 && tries < 25) {
        task_add_delayed(ui_job_stop_tick, NULL, 150);
        return;
    }

    tries = 0;

    ui_rt_command(CMD_RESET);
}

static esp_err_t ui_job_stop_handler (httpd_req_t *req)
{
    ui_rt_command(CMD_FEED_HOLD);
    task_add_delayed(ui_job_stop_tick, NULL, 200);

    return ui_ok_job(req, true, NULL);
}


// Snapshot of what the controller knows, appended to command responses so the
// caller never has to guess (or read a poll that has not caught up).
static int ui_state_fields (char *buf, size_t len)
{
    float mpos[N_AXIS];
    uint_fast8_t idx;

    system_convert_array_steps_to_mpos(mpos, sys.position);

    int n = snprintf(buf, len, "\"state\":\"%s\",\"homed\":%u",
                     ui_state_name((uint8_t)state_get()), (unsigned)sys.homed.mask);
    for(idx = 0; idx < 3; idx++)
        n += snprintf(buf + n, len - n, ",\"%c\":%.3f,\"m%c\":%.3f,\"wco_%c\":%.3f",
                      'x' + (int)idx, (double)(mpos[idx] - gc_get_offset(idx, false)),
                      'x' + (int)idx, (double)mpos[idx],
                      'x' + (int)idx, (double)gc_get_offset(idx, false));
    return n;
}

// {"ok":true,<state snapshot>} - the caller adopts these values instead of
// assuming what the controller did.
static esp_err_t ui_ok_state (httpd_req_t *req, bool ok, const char *msg)
{
    char buf[384];
    int n = snprintf(buf, sizeof(buf), "{\"ok\":%s", ok ? "true" : "false");
    if(!ok && msg)
        n += snprintf(buf + n, sizeof(buf) - n, ",\"msg\":\"%s\"", msg);
    n += snprintf(buf + n, sizeof(buf) - n, ",");
    n += ui_state_fields(buf + n, sizeof(buf) - n);
    snprintf(buf + n, sizeof(buf) - n, "}");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

// POST /api/seq?name=<sequence>&<params>  - start one of the firmware-owned sequences.
// The page sends the intent and the data it owns (the stored origin, a rectangle); it never
// sends G-code for these actions.
static esp_err_t ui_seq_handler (httpd_req_t *req)
{
    char name[16] = "";
    float p[6] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    ui_seq_id_t id = UI_SEQ_NONE;

    if(!ui_query_str(req, "name", name, sizeof(name)))
        return ui_ok(req, false, "missing name");

    if(!strcmp(name, "clearance")) {
        id = UI_SEQ_CLEARANCE;
    } else if(!strcmp(name, "probe.z")) {
        id = UI_SEQ_PROBE_Z;
        p[0] = ui_query_float(req, "dist", 10.0f);
        p[1] = ui_query_float(req, "feed", 50.0f);
        p[0] = ui_query_float(req, "feed", 50.0f);       // the search depth is a machine limit
    } else if(!strcmp(name, "trace")) {
        id = UI_SEQ_TRACE;
        p[0] = ui_query_float(req, "x0", 0.0f);
        p[1] = ui_query_float(req, "y0", 0.0f);
        p[2] = ui_query_float(req, "x1", 0.0f);
        p[3] = ui_query_float(req, "y1", 0.0f);
    } else if(!strcmp(name, "move.center")) {
        id = UI_SEQ_MOVE_CENTER;
        p[0] = ui_query_float(req, "x", 0.0f);
        p[1] = ui_query_float(req, "y", 0.0f);
    } else if(!strcmp(name, "tune")) {
        id = UI_SEQ_TUNE;
    } else if(!strcmp(name, "bit.lift")) {
        id = UI_SEQ_BIT_LIFT;
        p[0] = ui_query_float(req, "mm", 5.0f);
    } else if(!strcmp(name, "wcs.return")) {
        id = UI_SEQ_WCS_RETURN;
        p[0] = ui_query_float(req, "x", 0.0f);
        p[1] = ui_query_float(req, "y", 0.0f);
        p[2] = ui_query_float(req, "z", NAN);            // no stored Z: skip the Z steps
    } else
        return ui_ok(req, false, "unknown sequence");

    if(!strcmp(name, "cancel")) {          // HALT and Cancel both end up here
        ui_seq_cancel();
        return ui_ok(req, true, NULL);
    }

    if(ui_seq_active())
        return ui_ok(req, false, "sequence running");

    if(state_get() != STATE_IDLE)
        return ui_ok(req, false, "machine not idle");

    ui_seq_start(id, p, 6);

    return ui_ok(req, true, NULL);
}

static esp_err_t ui_jog_handler (httpd_req_t *req)
{
    char axis[4] = "x";
    char line[64];
    float d = ui_query_float(req, "d", 1.0f);
    float feed = ui_query_float(req, "feed", 1000.0f);

    ui_query_str(req, "axis", axis, sizeof(axis));

    if((axis[0] != 'x' && axis[0] != 'y' && axis[0] != 'z' && axis[0] != 'a') ||
        d == 0.0f || d > 200.0f || d < -200.0f)
        return ui_ok(req, false, "bad args");

    snprintf(line, sizeof(line), "$J=G91 %c%.3f F%.0f",
             (char)(axis[0] & 0xDF), (double)d, (double)feed);

    return ui_ok_state(req, grbl.enqueue_gcode(line), "busy");
}

static esp_err_t ui_zero_handler (httpd_req_t *req)
{
    char axis[8] = "xy";
    float mpos[N_AXIS];
    char buf[128];

    ui_query_str(req, "axis", axis, sizeof(axis));

    system_convert_array_steps_to_mpos(mpos, sys.position);

    // The command runs asynchronously, but the result is known now: the current
    // machine position becomes work zero on the zeroed axes. Returning it saves
    // the caller from reading a poll that has not caught up yet.
    if(axis[0] == 'z') {
        if(!grbl.enqueue_gcode("G10 L20 P1 Z0"))
            return ui_ok(req, false, "busy");
        snprintf(buf, sizeof(buf), "{\"ok\":true,\"z\":0.000,\"wco_z\":%.3f}", (double)mpos[Z_AXIS]);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, buf);
    }

    if(axis[0] == 'a') {
        if(!grbl.enqueue_gcode("G10 L20 P1 A0"))
            return ui_ok(req, false, "busy");
        snprintf(buf, sizeof(buf), "{\"ok\":true,\"a\":0.000,\"wco_a\":%.3f}", (double)mpos[3]);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, buf);
    }

    if(!grbl.enqueue_gcode("G10 L20 P1 X0 Y0"))
        return ui_ok(req, false, "busy");

    snprintf(buf, sizeof(buf), "{\"ok\":true,\"x\":0.000,\"y\":0.000,\"wco_x\":%.3f,\"wco_y\":%.3f}",
             (double)mpos[X_AXIS], (double)mpos[Y_AXIS]);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t ui_home_handler (httpd_req_t *req)
{
    return ui_ok_state(req, grbl.enqueue_gcode("$H"), "busy");
}

// GET /api/file?path=/wos.json - raw file contents (the UI stores the last
// work origin on the SD card and needs to read it back).
static esp_err_t ui_file_read_handler (httpd_req_t *req)
{
    char path[64] = "";
    char buf[256];
    vfs_file_t *file;
    size_t len;
    esp_err_t res = ESP_OK;

    if(!ui_query_str(req, "path", path, sizeof(path)) || path[0] != '/' || strstr(path, ".."))
        return ui_ok(req, false, "bad path");

    if((file = vfs_open(path, "r")) == NULL) {
        httpd_resp_set_status(req, "404 Not Found");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"msg\":\"not found\"}");
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    while((len = vfs_read(buf, 1, sizeof(buf), file)) > 0) {
        if((res = httpd_resp_send_chunk(req, buf, (ssize_t)len)) != ESP_OK)
            break;
    }

    vfs_close(file);

    return res == ESP_OK ? httpd_resp_send_chunk(req, NULL, 0) : res;
}

static esp_err_t ui_files_handler (httpd_req_t *req)
{
    char path[64] = "/";
    vfs_dir_t *dir;
    vfs_dirent_t *dirent;
    char *buf = malloc(UI_JSON_MAX);
    size_t pos = 0;
    unsigned count = 0;

    ui_query_str(req, "path", path, sizeof(path));

    if(buf == NULL)
        return ui_ok(req, false, "oom");

    pos += (size_t)snprintf(buf + pos, UI_JSON_MAX - pos,
                            "{\"ok\":true,\"path\":\"");

    {
        char esc[96];
        ui_json_escape(path, esc, sizeof(esc));
        pos += (size_t)snprintf(buf + pos, UI_JSON_MAX - pos, "%s", esc);
    }

    pos += (size_t)snprintf(buf + pos, UI_JSON_MAX - pos, "\",\"files\":[");

    if((dir = vfs_opendir(path)) != NULL) {

        while((dirent = vfs_readdir(dir)) != NULL && count < 60) {
            char esc[192];

            if(dirent->name[0] == '.')
                continue;

            ui_json_escape(dirent->name, esc, sizeof(esc));
            pos += (size_t)snprintf(buf + pos, UI_JSON_MAX - pos,
                                    "%s{\"n\":\"%s\",\"s\":%u,\"d\":%s}",
                                    count ? "," : "", esc,
                                    (unsigned)dirent->size,
                                    dirent->st_mode.directory ? "true" : "false");
            count++;
        }

        vfs_closedir(dir);
    }

    pos += (size_t)snprintf(buf + pos, UI_JSON_MAX - pos, "],\"count\":%u}", count);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, buf, (ssize_t)pos);
    free(buf);

    return ESP_OK;
}

static esp_err_t ui_files_upload_handler (httpd_req_t *req)
{
    char path[64] = "";
    char dir[4] = "";
    char buf[512];
    vfs_file_t *file;
    size_t total = 0;
    int len;

    if(!ui_query_str(req, "path", path, sizeof(path)) || path[0] != '/')
        return ui_ok(req, false, "bad path");

    // POST /api/files?path=/<dir>&dir=1 creates a directory instead of
    // uploading: the PCB wizard needs a project folder per job, and the FAT
    // layer has no way to create one implicitly from a file path.
    if(ui_query_str(req, "dir", dir, sizeof(dir)) && dir[0] == '1') {
        vfs_stat_t st;
        // Idempotent: an existing project folder is not an error for the wizard.
        if(vfs_stat(path, &st) == 0 && st.st_mode.directory)
            return ui_ok(req, true, NULL);
        return ui_ok(req, vfs_mkdir(path) == 0, "mkdir failed");
    }

    if((file = vfs_open(path, "w")) == NULL)
        return ui_ok(req, false, "cannot create");

    // Receive into a block-sized buffer and write full blocks: writing 512-byte
    // pieces to the card runs at a few hundred bytes per second and truncates
    // anything the size of a real G-code file before the client gives up.
    {
        static uint8_t block[4096];
        size_t fill = 0;
        int retries = 0;

        while(true) {
            len = httpd_req_recv(req, (char *)block + fill, sizeof(block) - fill);
            if(len == HTTPD_SOCK_ERR_TIMEOUT && retries++ < 10)
                continue;                       // slow client: keep waiting
            if(len <= 0)
                break;
            retries = 0;
            fill += (size_t)len;
            if(fill == sizeof(block)) {
                if(vfs_write(block, 1, fill, file) != fill) {
                    vfs_close(file);
                    return ui_ok(req, false, "write failed");
                }
                total += fill;
                fill = 0;
            }
        }

        if(fill && vfs_write(block, 1, fill, file) == fill)
            total += fill;
        else if(fill)
            len = -1;
    }

    vfs_close(file);

    return ui_ok(req, len == 0, "transfer error");
}

static esp_err_t ui_files_delete_handler (httpd_req_t *req)
{
    char path[64] = "";

    if(!ui_query_str(req, "path", path, sizeof(path)) || path[0] != '/')
        return ui_ok(req, false, "bad path");

    // A directory is removed with rmdir (only when empty - no recursive delete
    // by accident) and a file with unlink.
    vfs_stat_t st;
    if(vfs_stat(path, &st) == 0 && st.st_mode.directory)
        return ui_ok(req, vfs_rmdir(path) == 0, "rmdir failed (folder not empty?)");

    return ui_ok(req, vfs_unlink(path) == 0, "delete failed");
}

static esp_err_t ui_hm_log_handler (httpd_req_t *req)
{
    static char buf[3072];
    char om[12];
    unsigned omitted = heightmap_plugin_log_json(buf, sizeof(buf));

    // The array is capped at LG_HMLOG_MAX so a full 128-line ring cannot truncate the
    // JSON (design §2 v4, F3); the number it left out goes in a header - a bare array
    // has nowhere else to put it, and a short log must be a visible fact.
    snprintf(om, sizeof(om), "%u", omitted);
    httpd_resp_set_hdr(req, "X-LG-Omitted", om);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    return httpd_resp_sendstr(req, buf);
}

// ---------------------------------------------------------------------------
// The diagnostic logger endpoints (docs/DESIGN_LOGGER.md §2, §3)
// ---------------------------------------------------------------------------

static void ui_diag_fields (char *buf, size_t len);   // defined with the diag handler below

// GET /api/log?limit=N&mod=probe&min=info   - the ring, STREAMED (design §2 v4).
// The assembly lives in the pure module (lg_log_stream) so its exact byte sequence -
// head, one chunk per line, "]}", never an empty chunk - is host tested (the first
// firmware image terminated the body at the head because an empty separator chunk IS
// the chunked-response terminator in esp_http_server). The callbacks below are the
// locked ring readers; the handler owns no static JSON buffer, so it cannot truncate.
static bool lg_sink_httpd (void *ctx, const char *data, size_t len)
{
    return httpd_resp_send_chunk((httpd_req_t *)ctx, data, (ssize_t)len) == ESP_OK;
}

static bool lg_src_get (size_t i, lg_line_t *out)
{
    return lg_ring_read(i, out);
}

static size_t lg_src_count (void)
{
    return lg_ring_lines();
}

static esp_err_t ui_log_get_handler (httpd_req_t *req)
{
    static const lg_source_t lg_fw_source = { lg_src_count, lg_src_get };
    lg_module_t mod;
    lg_level_t min = LG_LVL_DEBUG;
    char v[16];
    unsigned limit = 0;                        // 0 = every held line (cap is the ring)

    // ?cfg=1 answers with the module table instead of the ring (design §3)
    if(ui_query_str(req, "cfg", v, sizeof(v)) && v[0] == '1') {
        char buf[768];                          // 9 rows x ~64 B, a local: no static buffer
        lg_cfg_t cfg;
        size_t pos;
        unsigned m;

        pos = (size_t)snprintf(buf, sizeof(buf),
                               "{\"max\":%d,\"drops\":%u,\"lines\":%u,\"size\":%u,\"cfg\":[",
                               LOG_MAX_LEVEL, (unsigned)lg_drops(), (unsigned)lg_ring_lines(),
                               (unsigned)LG_RING_LINES);

        lg_cfg_get_all(&cfg);
        for(m = 0; m < LG_MOD_COUNT; m++)
            pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
                                    "%s{\"id\":\"%s\",\"name\":\"%s\",\"on\":%u,\"lvl\":\"%s\",\"lv\":%u}",
                                    m ? "," : "", lg_mod_name((lg_module_t)m), lg_mod_title((lg_module_t)m),
                                    (unsigned)cfg.mods[m].on, lg_lvl_name((lg_level_t)cfg.mods[m].lvl),
                                    (unsigned)cfg.mods[m].lvl);

        snprintf(buf + pos, sizeof(buf) - pos, "]}");

        return ui_send_json(req, buf);
    }

    mod = LG_MOD_COUNT;                          // no filter below the count
    if(ui_query_str(req, "mod", v, sizeof(v))) {
        if(!lg_mod_by_name(v, &mod))
            return ui_ok(req, false, "unknown module");
    }

    if(ui_query_str(req, "min", v, sizeof(v))) {
        if(!lg_lvl_by_name(v, &min))
            return ui_ok(req, false, "unknown level");
    }

    {
        char lv[16];
        if(ui_query_str(req, "limit", lv, sizeof(lv))) {
            long want = atol(lv);
            if(want <= 0 || want > (long)LG_RING_LINES)
                return ui_ok(req, false, "limit out of range");   // the cap is the ring, not a guess
            limit = (unsigned)want;
        }
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    if(!lg_log_stream(&lg_fw_source, lg_sink_httpd, req,
                      mod == LG_MOD_COUNT ? -1 : (int)mod, (int)min, limit, lg_run_id()))
        return ESP_FAIL;

    return ESP_OK;
}

// POST /api/log  {"id":"probe","on":1,"lvl":4}  - set one module, persist, answer the
// new state (design §3). Body first; query parameters as a fallback (every POST route in
// this file takes them too).
static esp_err_t ui_log_post_handler (httpd_req_t *req)
{
    char body[128] = "";
    char id[16] = "";
    int on = -1, lvl = 0;
    lg_module_t mod;
    lg_cfg_t cfg;

    if(req->content_len > 0) {
        int got = httpd_req_recv(req, body, sizeof(body) - 1);
        if(got > 0)
            body[got] = '\0';
    }

    {   // minimal field scan - the codec for this POST lives in lg_cfg (one format, one parse)
        const char *p;

        if((p = strstr(body, "\"id\"")) != NULL && (p = strchr(p, ':')) != NULL && *++p == '"') {
            unsigned k = 0;
            while(p[1] && p[1] != '"' && k < sizeof(id) - 1)
                id[k++] = *++p;
            id[k] = '\0';
        }
        if((p = strstr(body, "\"on\"")) != NULL && (p = strchr(p, ':')) != NULL)
            on = atoi(p + 1);
        if((p = strstr(body, "\"lvl\"")) != NULL && (p = strchr(p, ':')) != NULL)
            lvl = atoi(p + 1);
    }

    if(!id[0])
        ui_query_str(req, "id", id, sizeof(id));
    if(on < 0)
        on = (int)ui_query_float(req, "on", 1.0f);
    if(!lvl)
        lvl = (int)ui_query_float(req, "lvl", 0.0f);

    if(!lg_mod_by_name(id, &mod) || (on != 0 && on != 1) || lvl < LG_LVL_ERR || lvl > LG_LVL_DEBUG)
        return ui_ok(req, false, "bad id/on/lvl");

    lg_set(mod, on != 0, (lg_level_t)lvl);

    lg_cfg_get_all(&cfg);
    if(!lg_cfg_save(&cfg))                          // the only writer of /cfg/log.json (§3)
        return ui_ok(req, false, "persist failed");

    LG_I(LG_MOD_UI, "log cfg: %s %s lvl %d", lg_mod_name(mod), on ? "on" : "off", lvl);

    {
        char buf[128];
        lg_mod_cfg_t m;
        lg_cfg_get(mod, &m);
        snprintf(buf, sizeof(buf),
                 "{\"ok\":true,\"id\":\"%s\",\"name\":\"%s\",\"on\":%u,\"lvl\":\"%s\",\"lv\":%u}",
                 lg_mod_name(mod), lg_mod_title(mod), (unsigned)m.on,
                 lg_lvl_name((lg_level_t)m.lvl), (unsigned)m.lvl);
        return ui_send_json(req, buf);
    }
}

// POST /api/log/bundle - write /hm/bundle.json (ring + /api/diag fields + config + record)
// and return its path; the existing GET /api/file serves the download (design §2).
static esp_err_t ui_log_bundle_handler (httpd_req_t *req)
{
    static char diag[512];

    ui_diag_fields(diag, sizeof(diag));

    if(!lg_bundle_write(diag))
        return ui_ok(req, false, "bundle write failed");

    {
        char buf[128];
        snprintf(buf, sizeof(buf), "{\"ok\":true,\"path\":\"%s\"}", lg_bundle_path());
        return ui_send_json(req, buf);
    }
}

// GET /api/hmrun - the last run's flight record as JSON numbers (design §4). A missing,
// foreign-magic or version-mismatched file is "no usable record", not an error.
static esp_err_t ui_hmrun_handler (httpd_req_t *req)
{
    static char head[384];
    static char chunk[96];
    lg_record_t rec;

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    if(!lg_record_read(&rec) || !lg_record_json_head(&rec, head, sizeof(head)))
        return ui_send_json(req, "{\"ok\":true,\"record\":false,\"msg\":\"no usable record\"}");

    if(httpd_resp_send_chunk(req, head, HTTPD_RESP_USE_STRLEN) != ESP_OK)
        return ESP_FAIL;

    for(unsigned i = 0; i < rec.count && i < LG_REC_POINTS; i++)
        if(lg_record_point_json(&rec, i, chunk, sizeof(chunk)) &&
           httpd_resp_send_chunk(req, chunk, HTTPD_RESP_USE_STRLEN) != ESP_OK)
            return ESP_FAIL;

    return httpd_resp_send_chunk(req, "]}", 2);
}

// One builder, two readers: GET /api/diag and the bundle file use the SAME fields,
// so the bundle can never disagree with the endpoint it claims to include.
static void ui_diag_fields (char *buf, size_t len)
{
    snprintf(buf, len,
             "{\"ok\":true,\"hook_installed\":%s,\"orig_set\":%s,\"head\":%u,\"tail\":%u,"
             "\"write_ptr\":%u,\"ui_write_ptr\":%u,"
             // Job/stream state: a suspended file stream is invisible in '?' and in the
             // poll's state name, so it is reported here while the tool change is sorted out.
             "\"state\":%u,\"streaming\":%s,\"tc_flag\":%s,\"suspend\":%u,"
             "\"tool\":%d,\"pending\":%d,\"tc_mode\":%u,\"tc_opts\":%u,"
             // Tool change needs the HAL hooks AND a stream that can suspend; both are
             // decided at init time from the mode that was stored then.
             "\"tc_hook\":%s,\"suspend_fn\":%s,\"ack_hook\":%s}",
             hal.stream.write == ui_write ? "true" : "false",
             ui_orig_write != NULL ? "true" : "false",
             (unsigned)ui_rb_head, (unsigned)ui_rb_tail,
             (unsigned)(uintptr_t)hal.stream.write,
             (unsigned)(uintptr_t)ui_write,
             (unsigned)state_get(),
             stream_is_file() ? "true" : "false",
             gc_state.flags.tool_change ? "true" : "false",
             (unsigned)stream_is_rx_suspended(),
             gc_state.tool ? (int)gc_state.tool->tool_id : -1,
             (int)gc_state.tool_pending,
             (unsigned)settings.tool_change.mode,
             (unsigned)((settings.flags.no_restore_position_after_M6 ? 0 : 0b001) |
                        (settings.flags.tool_change_at_g30 ? 0b010 : 0) |
                        (settings.flags.tool_change_fast_pulloff ? 0b100 : 0)),
             hal.tool.change != NULL ? "true" : "false",
             hal.stream.suspend_read != NULL ? "true" : "false",
             grbl.on_toolchange_ack != NULL ? "true" : "false");
}

static esp_err_t ui_diag_handler (httpd_req_t *req)
{
    static char buf[512];

    ui_diag_fields(buf, sizeof(buf));

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t ui_pins_raw_handler (httpd_req_t *req)
{
    static const uint8_t pins[] = { 39, 40, 41, 48, 37, 38 };
    static const char *names[] = { "X", "Y", "Z", "A", "Probe", "Door" };
    static char buf[384];
    size_t pos = 0;
    size_t i;

    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "{\"ok\":true,\"pins\":[");

    for(i = 0; i < sizeof(pins); i++)
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
                                "%s{\"n\":\"%s\",\"gpio\":%u,\"l\":%d}",
                                i ? "," : "", names[i], (unsigned)pins[i],
                                gpio_get_level((gpio_num_t)pins[i]));

    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "]}");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, (ssize_t)pos);
}

static esp_err_t ui_alarm_clear_handler (httpd_req_t *req)
{
    ui_status.last_alarm = 0;
    return ui_ok(req, true, NULL);
}

static esp_err_t ui_limits_clear_handler (httpd_req_t *req)
{
    ui_limits_seen = 0;
    ui_limits_prev = ui_status.limits;
    return ui_ok(req, true, NULL);
}

static esp_err_t ui_sd_mount_handler (httpd_req_t *req)
{
    return ui_ok(req, grbl.enqueue_gcode("$FM"), "busy");
}

static esp_err_t ui_sd_unmount_handler (httpd_req_t *req)
{
    return ui_ok(req, grbl.enqueue_gcode("$FU"), "busy");
}

static esp_err_t ui_settings_handler (httpd_req_t *req)
{
    static char buf[1024];
    size_t pos = 0;
    uint8_t i;

    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
                            "{\"ok\":true,\"axes\":[");

    for(i = 0; i < N_AXIS; i++) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
                                "%s{\"letter\":\"%c\",\"steps\":%.3f,\"rate\":%.1f,"
                                "\"accel\":%.1f,\"travel\":%.1f,\"dir_inv\":%u}",
                                i ? "," : "",
                                "XYZABCUVW"[i],
                                (double)settings.axis[i].steps_per_mm,
                                (double)settings.axis[i].max_rate,
                                (double)settings.axis[i].acceleration,
                                (double)settings.axis[i].max_travel,
                                (unsigned)((settings.steppers.dir_invert.mask >> i) & 1));
    }

    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
                            "],\"step_invert\":%u,\"dir_invert\":%u,"
                            "\"limits\":{\"invert\":%u,\"hard\":%u,\"soft\":%u,\"homing\":%u,\"pullup_disable\":%u},"
                            "\"homingcfg\":{\"dir\":%u,\"pulloff\":%.2f,\"debounce\":%u,\"cycles\":%u,"
                            "\"feed\":%.1f,\"seek\":%.1f}}",
                            (unsigned)settings.steppers.step_invert.mask,
                            (unsigned)settings.steppers.dir_invert.mask,
                            (unsigned)settings.limits.invert.mask,
                            (unsigned)settings.limits.flags.hard_enabled,
                            (unsigned)settings.limits.soft_enabled.mask,
                            (unsigned)settings.homing.flags.enabled,
                            (unsigned)settings.limits.disable_pullup.mask,
                            (unsigned)settings.homing.dir_mask.mask,
                            (double)settings.homing.pulloff,
                            (unsigned)settings.homing.debounce_delay,
                            (unsigned)settings.homing.locate_cycles,
                            (double)settings.axis[0].homing_feed_rate,
                            (double)settings.axis[0].homing_seek_rate);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    return httpd_resp_send(req, buf, (ssize_t)pos);
}

static esp_err_t ui_heightmap_handler (httpd_req_t *req)
{
    // Live, not just when it is complete: probing publishes each point as it lands so
    // the UI can paint the grid while the probe walks it. Unprobed points are sent as
    // null - we never invent a value for them, and nothing that applies compensation
    // reads this (heightmap_get_live() is reporting only; heightmap_get() stays
    // fail-closed).
    const heightmap_t *hm = heightmap_get_live();
    const char *state = heightmap_state_name(heightmap_get_state());
    char *buf = malloc(UI_JSON_MAX);
    size_t pos;

    if(buf == NULL)
        return ui_ok(req, false, "oom");

    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    if(hm != NULL)
        pos = heightmap_json(hm, state, (float)ui_status.wco_z, buf, UI_JSON_MAX);
    else
        pos = 0;

    if(pos == 0) {
        // No map yet, or it would not fit the buffer: report the state only.
        snprintf(buf, UI_JSON_MAX, "{\"ok\":true,\"state\":\"%s\"}", state);
        pos = strlen(buf);
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, buf, (ssize_t)pos);
    free(buf);

    return ESP_OK;
}

static esp_err_t ui_heightmap_action_handler (httpd_req_t *req)
{
    char action[16] = "";

    ui_query_str(req, "action", action, sizeof(action));

    /* Row 13: which action, with which parameters - the operator action is a fact
       worth keeping after the page moved on. */
    LG_I(LG_MOD_UI, "heightmap action: %s", action[0] ? action : "(none)");

    if(!strcmp(action, "probe")) {
        char vx[16], vy[16], vsx[16] = "", vsy[16] = "";
        // Optional probe area from the UI (design centre + the width and height that
        // cover it), so the grid follows the PCB instead of wherever the tool happens to
        // be. A rectangle: the design is usually wider than it is tall, and a square grid
        // sized by the short side leaves a band of the board unmeasured. `size` is still
        // accepted for an older page and means a square.
        if(ui_query_str(req, "x", vx, sizeof(vx)) && ui_query_str(req, "y", vy, sizeof(vy))) {
            if(!ui_query_str(req, "sx", vsx, sizeof(vsx)))
                ui_query_str(req, "size", vsx, sizeof(vsx));        // older page: a square
            if(!ui_query_str(req, "sy", vsy, sizeof(vsy)))
                snprintf(vsy, sizeof(vsy), "%s", vsx);
            heightmap_plugin_set_area((float)atof(vx), (float)atof(vy),
                                      (float)atof(vsx), (float)atof(vsy));
        } else
            heightmap_plugin_set_area(0.0f, 0.0f, 0.0f, 0.0f);    // no area: legacy behaviour
        heightmap_plugin_set_resume(ui_query_str(req, "resume", vx, sizeof(vx)));
        return ui_ok(req, grbl.enqueue_gcode("M102"), "busy");
    }

    if(!strcmp(action, "clear"))
        return ui_ok(req, grbl.enqueue_gcode("M104"), "busy");

    if(!strcmp(action, "load")) {
        // Body: the map text saved by the UI (see heightmap_plugin_load_text).
        static char body[2048];
        char err[64] = "";
        int len = req->content_len;

        if(len <= 0 || len >= (int)sizeof(body))
            return ui_ok(req, false, "map too large");
        if(state_get() != STATE_IDLE)
            return ui_ok(req, false, "machine not idle");

        int got = httpd_req_recv(req, body, (size_t)len);
        if(got <= 0)
            return ui_ok(req, false, "empty body");
        body[got] = '\0';

        if(!heightmap_plugin_load_text(body, err, sizeof(err)))
            return ui_ok(req, false, err);

        return ui_ok(req, true, NULL);
    }

#if HM_TEST_INJECT
    if(!strcmp(action, "inject")) {
        // Bench only: build a map with a known ramp so the compensation can be measured
        // without a probe. Uses the same module calls the real probing uses. Never
        // mid-job: like the load handler above, the machine must be idle (R5).
        if(state_get() != STATE_IDLE)
            return ui_ok(req, false, "machine not idle");

        char v[16], buf[192];
        float x0 = 0.0f, y0 = 0.0f, size = 10.0f, ramp = 0.2f;
        float wco = gc_get_offset(Z_AXIS, false);
        uint8_t ix, iy;

        if(ui_query_str(req, "x", v, sizeof(v))) x0 = (float)atof(v);
        if(ui_query_str(req, "y", v, sizeof(v))) y0 = (float)atof(v);
        if(ui_query_str(req, "size", v, sizeof(v))) size = (float)atof(v);
        if(ui_query_str(req, "ramp", v, sizeof(v))) ramp = (float)atof(v);

        if(size < 1.0f || size > 200.0f || fabsf(ramp) > 5.0f)
            return ui_ok(req, false, "size 1..200 mm, |ramp| <= 5 mm");

        if(!heightmap_begin(3, x0, y0, size / 2.0f, size / 2.0f))
            return ui_ok(req, false, "could not start the map");

        for(ix = 0; ix < 3; ix++)
            for(iy = 0; iy < 3; iy++)
                heightmap_add_point(ix, iy, wco + ramp * (float)ix / 2.0f);   // ramp along X

        if(!heightmap_complete())
            return ui_ok(req, false, "could not complete the map");

        snprintf(buf, sizeof(buf),
                 "{\"ok\":true,\"injected\":true,\"n\":3,\"x0\":%.3f,\"y0\":%.3f,\"size\":%.3f,\"ramp\":%.3f,\"wco_z\":%.3f}",
                 (double)x0, (double)y0, (double)size, (double)ramp, (double)wco);

        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, buf);
    }
#endif

    return ui_ok(req, false, "bad action");
}

static esp_err_t ui_poll_handler (httpd_req_t *req)
{
    static char buf[2048];
    // Live, not the snapshot: the snapshot task runs in the grbl loop, and that loop is
    // blocked while a tool change waits for its ACK. Reading ui_status there meant the
    // poll showed a frozen "Run" and the tool change was invisible to the UI.
    uint32_t live_state = (uint32_t)state_get();
    bool tool_change = gc_state.flags.tool_change || (live_state & STATE_TOOL_CHANGE) != 0;
    char out[768], esc[1024], job[288];   // job: two 64-char paths now (source + compensated copy)
    size_t len = 0;
    char val[8];
    bool with_console = ui_query_str(req, "console", val, sizeof(val)) && val[0] == '1';
    uint32_t tail = ui_rb_tail;
    uint32_t head = ui_rb_head;

    if(with_console) {
        while(tail != head && len < sizeof(out) - 1) {
            out[len++] = ui_rb[tail];
            tail = (tail + 1) % UI_RB_SIZE;
        }
        ui_rb_tail = tail;
    }

    out[len] = '\0';
    ui_json_escape(out, esc, sizeof(esc));

    snprintf(buf, sizeof(buf),
             "{\"state\":\"%s\",\"x\":%.3f,\"y\":%.3f,\"z\":%.3f,"
#if N_AXIS > 3
             "\"a\":%.3f,"
#endif
             "\"mx\":%.3f,\"my\":%.3f,\"mz\":%.3f,"
             "\"limits\":%u,\"limits_seen\":%u,\"homed\":%u,\"alarm\":%u,\"last_alarm\":%u,"
             "\"probe\":%s,\"door\":%s,\"estop\":%s,"
             "\"spindle\":%s,\"wco_z\":%.3f,\"clearance_mm\":%.3f,\"uptime\":%lu,"
             "\"tool\":%u,\"tool_pending\":%d,"
             "\"home_z\":%.3f,\"tc_flags\":%u,\"tc_mode\":%u,"
             "\"state_raw\":%u,\"last_error\":%u,\"end_line\":%lu,"
             "\"fr\":%u,\"rr\":%u,\"zc\":%.4f,\"zcn\":%u,\"job\":%s,\"out\":\"%s\","
             // the closing brace of the whole object is the third } here: the seq object is
             // nested, and forgetting it produced JSON that no browser could parse
             "\"seq\":{\"name\":\"%s\",\"step\":%u,\"total\":%u,\"state\":\"%s\",\"ok\":%u},"
             "\"probe_z_mz\":%.3f,\"probe_z_ok\":%u,"
             "\"probe_ok\":%u}",
             tool_change ? "Tool change" : ui_state_name(live_state),
             ui_num(ui_status.pos[X_AXIS]), ui_num(ui_status.pos[Y_AXIS]), ui_num(ui_status.pos[Z_AXIS]),
#if N_AXIS > 3
             ui_num(ui_status.pos[3]),
#endif
             ui_num(ui_status.mpos[X_AXIS]), ui_num(ui_status.mpos[Y_AXIS]), ui_num(ui_status.mpos[Z_AXIS]),
             (unsigned)ui_status.limits,
             (unsigned)ui_limits_seen,
             (unsigned)ui_status.homed,
             (unsigned)ui_status.alarm,
             (unsigned)ui_status.last_alarm,
             ui_status.probe ? "true" : "false",
             ui_status.door ? "true" : "false",
             ui_status.estop ? "true" : "false",
             ui_status.spindle ? "true" : "false",
             ui_num(ui_status.wco_z),
             (double)PCB_CLEARANCE_MM,
             (unsigned long)ui_status.uptime_ms,
             (unsigned)ui_status.tool,
             (int)gc_state.tool_pending,
             (double)sys.home_position[Z_AXIS],
             (unsigned)ui_status.tc_flags,
             (unsigned)ui_status.tc_mode,
             (unsigned)live_state,
             (unsigned)ui_job_error,
             (unsigned long)ui_job_end_line,
             (unsigned)sys.override.feed_rate,        // live feed override, percent
             (unsigned)sys.override.rapid_rate,
             (double)heightmap_comp_last(),           // last Z compensation applied (mm)
             (unsigned)heightmap_comp_count(),
             (ui_job_json(job, sizeof(job)), job),
             esc,
             ui_seq_name(ui_seq_current()), ui_seq_step(), ui_seq_steps(),
             ui_seq_run_state() == UI_SEQ_RUNNING ? "running" :
             (ui_seq_run_state() == UI_SEQ_FAILED ? "failed" : "done"),
             (unsigned)(ui_seq_result_ok() ? 1 : 0),
             (double)ui_seq_probe_contact_mz(),
             (unsigned)ui_seq_probe_contact_ok(),
             (unsigned)(sys.flags.probe_succeeded ? 1 : 0));

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    return httpd_resp_sendstr(req, buf);
}

static esp_err_t ui_output_handler (httpd_req_t *req)
{
    char buf[1024];
    size_t len = 0;
    uint32_t tail = ui_rb_tail;
    uint32_t head = ui_rb_head;

    while(tail != head && len < sizeof(buf) - 1) {
        buf[len++] = ui_rb[tail];
        tail = (tail + 1) % UI_RB_SIZE;
    }

    ui_rb_tail = tail;
    buf[len] = '\0';

    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    return httpd_resp_send(req, buf, (ssize_t)len);
}

#if OTA_ENABLE
static esp_err_t ui_fw_status_handler (httpd_req_t *req)
{
    return ota_http_status(req);
}

static esp_err_t ui_fw_post_handler (httpd_req_t *req)
{
    return ota_http_post(req);
}

static esp_err_t ui_fw_rollback_handler (httpd_req_t *req)
{
    return ui_ok(req, grbl.enqueue_gcode("$RB"), "busy");
}
#endif

#define UI_ICON_HANDLER(fn, arr) \
    static esp_err_t fn(httpd_req_t *req) { \
        httpd_resp_set_type(req, "image/png"); \
        httpd_resp_set_hdr(req, "Cache-Control", "max-age=604800"); \
        return httpd_resp_send(req, (const char *)arr, sizeof(arr)); \
    }

static esp_err_t ui_manifest_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/manifest+json");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, app_manifest_json, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t ui_sw_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/javascript");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, app_sw_js, HTTPD_RESP_USE_STRLEN);
}

UI_ICON_HANDLER(ui_icon32_handler, icon32_png)
UI_ICON_HANDLER(ui_icon48_handler, icon48_png)
UI_ICON_HANDLER(ui_app180_handler, app180_png)
UI_ICON_HANDLER(ui_app192_handler, app192_png)
UI_ICON_HANDLER(ui_app512_handler, app512_png)
UI_ICON_HANDLER(ui_appmask512_handler, appmask512_png)

// ---------------------------------------------------------------------------
// Server start
// ---------------------------------------------------------------------------

static void ui_start (void *arg)
{
    static uint8_t attempts = 0;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    static const httpd_uri_t routes[] = {
        { .uri = "/",              .method = HTTP_GET,    .handler = ui_root_handler },
        { .uri = "/newui",           .method = HTTP_GET,    .handler = ui_newui_handler },
        { .uri = "/test",            .method = HTTP_GET,    .handler = ui_newui_handler },
        { .uri = "/manifest.webmanifest", .method = HTTP_GET, .handler = ui_manifest_handler },
        { .uri = "/sw.js",         .method = HTTP_GET,    .handler = ui_sw_handler },
        { .uri = "/icon-32.png",   .method = HTTP_GET,    .handler = ui_icon32_handler },
        { .uri = "/icon-48.png",   .method = HTTP_GET,    .handler = ui_icon48_handler },
        { .uri = "/app-180.png",   .method = HTTP_GET,    .handler = ui_app180_handler },
        { .uri = "/app-192.png",   .method = HTTP_GET,    .handler = ui_app192_handler },
        { .uri = "/app-512.png",   .method = HTTP_GET,    .handler = ui_app512_handler },
        { .uri = "/app-maskable-512.png", .method = HTTP_GET, .handler = ui_appmask512_handler },
        { .uri = "/api/status",    .method = HTTP_GET,    .handler = ui_status_handler },
        { .uri = "/api/info",      .method = HTTP_GET,    .handler = ui_info_handler },
        { .uri = "/api/command",   .method = HTTP_POST,   .handler = ui_command_handler },
        { .uri = "/api/realtime",  .method = HTTP_GET,    .handler = ui_realtime_handler },
        { .uri = "/api/job",       .method = HTTP_POST,   .handler = ui_job_handler },
        { .uri = "/api/job",       .method = HTTP_DELETE, .handler = ui_job_stop_handler },
        { .uri = "/api/toolchange", .method = HTTP_GET,   .handler = ui_toolchange_handler },
        { .uri = "/api/hmflip",     .method = HTTP_GET,    .handler = ui_hmflip_handler },
        { .uri = "/api/hmcomp",     .method = HTTP_GET,    .handler = ui_hmcomp_handler },
        { .uri = "/api/hmcomp",     .method = HTTP_POST,   .handler = ui_hmcomp_handler },
        { .uri = "/api/hmflip",     .method = HTTP_POST,   .handler = ui_hmflip_handler },
        { .uri = "/api/toolchange", .method = HTTP_POST,  .handler = ui_toolchange_post },
        { .uri = "/api/jog",       .method = HTTP_GET,    .handler = ui_jog_handler },
        { .uri = "/api/seq",       .method = HTTP_POST,   .handler = ui_seq_handler },
        { .uri = "/api/zero",      .method = HTTP_GET,    .handler = ui_zero_handler },
        { .uri = "/api/home",      .method = HTTP_GET,    .handler = ui_home_handler },
        { .uri = "/api/files",     .method = HTTP_GET,    .handler = ui_files_handler },
        { .uri = "/api/file",      .method = HTTP_GET,    .handler = ui_file_read_handler },
        { .uri = "/api/files",     .method = HTTP_POST,   .handler = ui_files_upload_handler },
        { .uri = "/api/files",     .method = HTTP_DELETE, .handler = ui_files_delete_handler },
        { .uri = "/api/settings",   .method = HTTP_GET,     .handler = ui_settings_handler },
        { .uri = "/api/setup",      .method = HTTP_GET,     .handler = ui_setup_handler },
        { .uri = "/api/setup",      .method = HTTP_POST,    .handler = ui_setup_handler },
        { .uri = "/api/axes",       .method = HTTP_GET,     .handler = ui_axes_handler },
        { .uri = "/api/axes",       .method = HTTP_POST,    .handler = ui_axes_handler },
        { .uri = "/api/limits/clear", .method = HTTP_POST,   .handler = ui_limits_clear_handler },
        { .uri = "/api/alarm/clear", .method = HTTP_POST,   .handler = ui_alarm_clear_handler },
        { .uri = "/api/diag",      .method = HTTP_GET,     .handler = ui_diag_handler },
        { .uri = "/api/hmlog",     .method = HTTP_GET,     .handler = ui_hm_log_handler },
        { .uri = "/api/log",       .method = HTTP_GET,     .handler = ui_log_get_handler },
        { .uri = "/api/log",       .method = HTTP_POST,    .handler = ui_log_post_handler },
        { .uri = "/api/log/bundle", .method = HTTP_POST,   .handler = ui_log_bundle_handler },
        { .uri = "/api/hmrun",     .method = HTTP_GET,     .handler = ui_hmrun_handler },
        { .uri = "/api/pins/raw",  .method = HTTP_GET,     .handler = ui_pins_raw_handler },
        { .uri = "/api/sd/mount",   .method = HTTP_POST,   .handler = ui_sd_mount_handler },
        { .uri = "/api/sd/unmount", .method = HTTP_POST,   .handler = ui_sd_unmount_handler },
        { .uri = "/api/heightmap", .method = HTTP_GET,    .handler = ui_heightmap_handler },
        { .uri = "/api/heightmap", .method = HTTP_POST,   .handler = ui_heightmap_action_handler },
        { .uri = "/api/output",    .method = HTTP_GET,    .handler = ui_output_handler },
        { .uri = "/api/poll",      .method = HTTP_GET,    .handler = ui_poll_handler },
#if OTA_ENABLE
        { .uri = "/api/fw/status", .method = HTTP_GET,    .handler = ui_fw_status_handler },
        { .uri = "/api/fw",        .method = HTTP_POST,   .handler = ui_fw_post_handler },
        { .uri = "/api/fw/rollback", .method = HTTP_POST, .handler = ui_fw_rollback_handler },
#endif
    };

    if(ui_server != NULL)
        return;

    config.server_port = UI_HTTP_PORT;
    config.ctrl_port = UI_HTTP_PORT + 1;
    config.stack_size = 10240;
    config.task_priority = 5;
    config.core_id = 0;                     // keep core 1 free for grbl
    config.max_uri_handlers = 56;
    config.uri_match_fn = httpd_uri_match_wildcard;

    if(httpd_start(&ui_server, &config) != ESP_OK) {
        ui_server = NULL;
        // A slow Wi-Fi association at boot used to exhaust 10 tries and leave port 80
        // dead for good while the OTA server (which retries from the grbl task) kept
        // answering: keep retrying for a couple of minutes before giving up.
        if(++attempts < 150)
            task_add_delayed(ui_start, NULL, 1000);
        else
            report_plugin("WebUI", "start failed");
        return;
    }

    {
        size_t i;
        for(i = 0; i < sizeof(routes) / sizeof(httpd_uri_t); i++)
            httpd_register_uri_handler(ui_server, &routes[i]);
    }

    report_plugin("WebUI", "2.0");
}

static void ui_start_deferred (void *arg)
{
    // Let lwIP/network stack come up first (same pattern as the OTA server).
    task_add_delayed(ui_start, NULL, 2000);
}

void ui_init (void)
{
    memset(&ui_status, 0, sizeof(ui_status));

    // Prefix the stream writer so the UI terminal can show replies.
    if(hal.stream.write != NULL) {
        ui_orig_write = hal.stream.write;
        hal.stream.write = ui_write;
    }

    ui_on_file_end = grbl.on_file_end;
    grbl.on_file_end = ui_job_end;

    ui_on_program_completed = grbl.on_program_completed;
    grbl.on_program_completed = ui_program_completed;

    task_run_on_startup(ui_start_deferred, NULL);
    task_add_delayed(ui_snapshot_task, NULL, 500);
}

#endif // UI_ENABLE
