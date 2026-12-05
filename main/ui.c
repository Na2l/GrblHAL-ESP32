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
#include "job.h"
#include "ota.h"
#include "ui.h"
#include "log.h"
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
            heightmap_comp_range(&lo, &hi);
            if(heightmap_comp_count())
                snprintf(msg, sizeof(msg), "JOB: compensation on %lu moves, %.4f..%.4f mm",
                         (unsigned long)heightmap_comp_count(), (double)lo, (double)hi);
            else
                snprintf(msg, sizeof(msg), "JOB: no compensation applied (no map, or outside it)");
            report_message(msg, Message_Info);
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

static void ui_snapshot_task (void *arg)
{
    axes_signals_t lim = {0};
    control_signals_t ctl = {0};
    probe_state_t probe = {0};
    spindle_t *spindle;

    ui_status.state = (uint32_t)state_get();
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
             "\"spindle\":%s,\"wco_z\":%.3f,\"uptime\":%lu}",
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

    if(running)
        esp_ota_get_state_partition(running, &state);

    snprintf(version, sizeof(version), "%s-%s%s", BUILD_BRANCH, BUILD_COMMIT,
             BUILD_DIRTY[0] ? "-dirty" : "");

    snprintf(buf, sizeof(buf),
             "{\"version\":\"%s\",\"project\":\"%s\",\"idf\":\"%s\","
             "\"date\":\"%s\",\"time\":\"%s\",\"built\":\"%s\",\"api\":1,\"reset_reason\":%d,"
             "\"branch\":\"%s\",\"commit\":\"%s\",\"dirty\":\"%s\",\"core\":\"%s\",\"board\":\"%s\","
             "\"slot\":\"%s\",\"ota_state\":%d,\"free_heap\":%u,\"uptime\":%lu}",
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
             (unsigned long)ui_status.uptime_ms);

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
        return snprintf(buf, len, "{\"state\":\"%s\",\"line\":0,\"total\":%u,\"percent\":0}",
                        job_state_name(js), (unsigned)ui_job_total_lines);

    return snprintf(buf, len,
                    "{\"state\":\"%s\",\"file\":\"%s\",\"line\":%lu,\"total\":%u,\"percent\":%u}",
                    job_state_name(js), job->name,
                    (unsigned long)job->line_number, (unsigned)ui_job_total_lines,
                    job_percent(job->pos, job->size));
}

static esp_err_t ui_ok_job (httpd_req_t *req, bool ok, const char *msg)
{
    char job[192], buf[320];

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
    char path[JOB_PATH_MAX], action[8], line[JOB_PATH_MAX + 4];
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

    heightmap_comp_reset();                  // compensation range is per job
    ui_job_total_lines = ui_job_count_lines(path);
    ui_job_error = 0;
    ui_job_end_line = 0;
    ui_park_step = 0;
    ui_job_verdict_done = false;

    snprintf(line, sizeof(line), "$F=%s", path);

    // What the job starts from: the frame it will run in, and whether a map is in play. A
    // wrong offset or a stale map is visible here and nowhere else.
    {
        char msg[160];
        snprintf(msg, sizeof(msg), "JOB start %s | wco %.2f,%.2f,%.2f | work %.2f,%.2f,%.2f | map %s",
                 path,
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

static esp_err_t ui_diag_handler (httpd_req_t *req)
{
    static char buf[512];

    snprintf(buf, sizeof(buf),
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

    if(!strcmp(action, "probe")) {
        char vx[16], vy[16], vs[16];
        // Optional probe area from the UI (design centre + covering size), so
        // the grid follows the PCB instead of wherever the tool happens to be.
        if(ui_query_str(req, "x", vx, sizeof(vx)) &&
           ui_query_str(req, "y", vy, sizeof(vy)) &&
           ui_query_str(req, "size", vs, sizeof(vs)))
            heightmap_plugin_set_area((float)atof(vx), (float)atof(vy), (float)atof(vs));
        else
            heightmap_plugin_set_area(0.0f, 0.0f, 0.0f);      // no area: legacy behaviour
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
        // without a probe. Uses the same module calls the real probing uses.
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
    char out[768], esc[1024], job[192];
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
             "\"spindle\":%s,\"wco_z\":%.3f,\"uptime\":%lu,\"tool\":%u,\"tool_pending\":%d,"
             "\"home_z\":%.3f,\"tc_flags\":%u,\"tc_mode\":%u,"
             "\"state_raw\":%u,\"last_error\":%u,\"end_line\":%lu,"
             "\"fr\":%u,\"rr\":%u,\"zc\":%.4f,\"zcn\":%u,\"job\":%s,\"out\":\"%s\"}",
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
             esc);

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
        { .uri = "/api/jog",       .method = HTTP_GET,    .handler = ui_jog_handler },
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
    config.max_uri_handlers = 52;
    config.uri_match_fn = httpd_uri_match_wildcard;

    if(httpd_start(&ui_server, &config) != ESP_OK) {
        ui_server = NULL;
        if(++attempts < 10)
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
