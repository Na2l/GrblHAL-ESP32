/*
  beep.c - buzzer: M300 notes, $A<n> test tones and alarm/error tunes

  The MKS DLC32 MAX buzzer is on GPIO42 (AUXOUTPUT3, the header that is also
  mapped as the MIST output - using M7 while a tone plays fights over the pin).

  Commands / hooks:
    M300 S<Hz> P<ms>     play one note, blocking for its duration (Marlin-like)
    $A1 .. $A4           play alarm tune 1..4 (test, no machine state needed)
    $A0                  mute beeps            $A9  unmute  (reports the state)
    $A5                  replay the startup jingle (BUZZER_STARTUP_TUNE also
                        plays it ~2 s after boot)

  The alarm and status hooks run in the grbl task where blocking is not allowed,
  so tunes are played asynchronously: a delayed task starts the next note after
  the previous one's duration. Alarms are announced by default; error messages
  give one short blip, rate limited so a burst of errors cannot flood the
  parser. `$A0` silences both (not persisted - a reboot re-enables them).

  Cost: no buffers, no heap, no task of its own; one LEDC timer/channel, a few
  bytes of state and one delayed-task node while a tune plays.
*/
#include "driver.h"

#if BUZZER_ENABLE

#include <math.h>
#include <string.h>

#include "driver/ledc.h"

#include "grbl/alarms.h"
#include "grbl/gcode.h"
#include "grbl/hal.h"
#include "grbl/messages.h"
#include "grbl/motion_control.h"
#include "grbl/protocol.h"
#include "grbl/report.h"
#include "grbl/task.h"

#define BUZZER_LEDC_TIMER   LEDC_TIMER_2
#define BUZZER_LEDC_CHANNEL LEDC_CHANNEL_2

#define BEEP_FREQ_DEFAULT   1000.0f
#define BEEP_MS_DEFAULT     200.0f
#define BEEP_FREQ_MIN       40.0f
#define BEEP_FREQ_MAX       8000.0f
#define BEEP_MS_MAX         5000.0f

// Volume is the PWM duty on a passive buzzer: 1023 = full, 512 = 50 %, etc.
#define BEEP_VOL_ALARM      700     // alarms: loud
#define BEEP_VOL_TEST       620     // $A1..$A4 test tones
#define BEEP_VOL_ERROR      420     // error blips: less intrusive
#define BEEP_VOL_NOTE       512     // M300, explicit notes
#define BEEP_VOL_STARTUP    200     // startup jingle: quiet

typedef struct {
    uint16_t freq;          //!< Hz, 0 = pause
    uint16_t ms;            //!< duration
} beep_note_t;

// Alarm tunes: 1 = hard limit (urgent), 2 = soft limit, 3 = homing/probe,
// 4 = generic error blip. 4 bytes per note, all of it in flash.
static const beep_note_t tune_hard_limit[] = { { 2200, 70 }, { 0, 45 }, { 2200, 70 }, { 0, 45 }, { 2200, 110 } };
static const beep_note_t tune_soft_limit[] = { {  600, 160 }, { 0, 80 }, {  600, 160 } };
static const beep_note_t tune_homing[]     = { { 1200, 110 }, { 900, 110 }, { 600, 180 } };
static const beep_note_t tune_error[]      = { { 1600, 70 } };

// Startup jingle (the two-tone melody from the UI tests): 700/1400 Hz pairs,
// 150 ms each with short gaps and a longer break in the middle.
static const beep_note_t tune_startup[] = {
    {  700, 150 }, { 0, 50 }, { 1400, 150 }, { 0, 50 },
    {  700, 150 }, { 0, 50 }, { 1400, 150 }, { 0, 300 },
    {  700, 150 }, { 0, 50 }, { 1400, 150 }, { 0, 50 },
    {  700, 150 }, { 0, 50 }, { 1400, 150 }
};

#define TUNE_LEN(t) (sizeof(t) / sizeof(beep_note_t))

static const beep_note_t *tune_now = NULL;
static uint8_t tune_idx = 0, tune_len = 0;
static uint16_t tune_vol = BEEP_VOL_NOTE;
static bool tune_running = false;
static bool beeps_muted = false;
static uint32_t last_blip_ms = 0;

static user_mcode_ptrs_t beep_prev_mcode;
static alarm_message_ptr beep_prev_alarm;
static status_message_ptr beep_prev_status;
static on_unknown_sys_command_ptr beep_prev_sys;

// ---- LEDC ----------------------------------------------------------------

static void beep_silence (void)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BUZZER_LEDC_CHANNEL, 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BUZZER_LEDC_CHANNEL);
}

static bool beep_tone (uint16_t freq, uint16_t volume)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = BUZZER_LEDC_TIMER,
        .freq_hz = freq,
        .clk_cfg = LEDC_AUTO_CLK
    };
    ledc_channel_config_t channel = {
        .gpio_num = (gpio_num_t)BUZZER_PIN,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = BUZZER_LEDC_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = BUZZER_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0
    };

    if(ledc_timer_config(&timer) != ESP_OK || ledc_channel_config(&channel) != ESP_OK)
        return false;

    ledc_set_duty(LEDC_LOW_SPEED_MODE, BUZZER_LEDC_CHANNEL, volume > 1023 ? 1023 : volume);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BUZZER_LEDC_CHANNEL);

    return true;
}

// ---- asynchronous tune player -------------------------------------------

static void beep_step (void *data)
{
    beep_silence();

    if(tune_now == NULL || tune_idx >= tune_len) {
        tune_running = false;
        tune_now = NULL;
        return;
    }

    const beep_note_t *note = &tune_now[tune_idx++];

    if(note->freq)
        beep_tone(note->freq, tune_vol);

    task_add_delayed(beep_step, NULL, note->ms);
}

static void beep_play (const beep_note_t *tune, uint8_t len, uint16_t volume)
{
    if(tune == NULL || len == 0)
        return;

    tune_vol = volume ? volume : BEEP_VOL_NOTE;

    tune_now = tune;
    tune_idx = 0;
    tune_len = len;
    tune_running = true;
    beep_step(NULL);                  // start now; duration scheduling follows
}

static bool beep_busy (void)
{
    return tune_running;
}

// ---- M300 (blocking note) -----------------------------------------------

static user_mcode_type_t beep_check (user_mcode_t mcode)
{
    if(mcode == 300)
        return UserMCode_Generic1;

    return beep_prev_mcode.check ? beep_prev_mcode.check(mcode) : UserMCode_Unsupported;
}

static status_code_t beep_validate (parser_block_t *gc_block)
{
    if(gc_block->user_mcode != 300)
        return beep_prev_mcode.validate ? beep_prev_mcode.validate(gc_block) : Status_Unhandled;

    float freq = gc_block->words.s ? gc_block->values.s : BEEP_FREQ_DEFAULT;
    float ms = gc_block->words.p ? gc_block->values.p : BEEP_MS_DEFAULT;

    if(!isfinite(freq) || !isfinite(ms))
        return Status_GcodeValueWordMissing;
    if(freq < BEEP_FREQ_MIN || freq > BEEP_FREQ_MAX || ms <= 0.0f || ms > BEEP_MS_MAX)
        return Status_GcodeValueOutOfRange;

    // Consume the words we read, else the parser flags them as unused (error:36).
    gc_block->words.s = Off;
    gc_block->words.p = Off;

    return Status_OK;
}

static void beep_execute (sys_state_t state, parser_block_t *gc_block)
{
    if(gc_block->user_mcode != 300) {
        if(beep_prev_mcode.execute)
            beep_prev_mcode.execute(state, gc_block);
        return;
    }

    float freq = gc_block->words.s ? gc_block->values.s : BEEP_FREQ_DEFAULT;
    float ms = gc_block->words.p ? gc_block->values.p : BEEP_MS_DEFAULT;

    // A note asked for explicitly plays even when alarm beeps are muted.
    if(beep_tone((uint16_t)freq, BEEP_VOL_NOTE)) {
        mc_dwell(ms / 1000.0f);
        beep_silence();
    }
}

// ---- alarm / status tunes ------------------------------------------------

static alarm_code_t beep_alarm (alarm_code_t code)
{
    if(!beeps_muted) {
        switch(code) {
            case Alarm_HardLimit:
                beep_play(tune_hard_limit, TUNE_LEN(tune_hard_limit), BEEP_VOL_ALARM);
                break;
            case Alarm_SoftLimit:
                beep_play(tune_soft_limit, TUNE_LEN(tune_soft_limit), BEEP_VOL_ALARM);
                break;
            case Alarm_HomingFailReset:
            case Alarm_HomingFailDoor:
            case Alarm_HomingFailApproach:
                beep_play(tune_homing, TUNE_LEN(tune_homing), BEEP_VOL_ALARM);
                break;
            default:
                beep_play(tune_error, TUNE_LEN(tune_error), BEEP_VOL_ERROR);
                break;
        }
    }

    return beep_prev_alarm ? beep_prev_alarm(code) : code;
}

static status_code_t beep_status (status_code_t code)
{
    if(code != Status_OK && !beeps_muted) {
        uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
        // One short blip, at most every 400 ms: a failing stream can report
        // many errors in a row and must not become a siren.
        if((uint32_t)(now - last_blip_ms) > 400 && !beep_busy()) {
            last_blip_ms = now;
            beep_play(tune_error, TUNE_LEN(tune_error), BEEP_VOL_ERROR);
        }
    }

    return beep_prev_status ? beep_prev_status(code) : code;
}

// ---- $A0 / $A1..$A4 ------------------------------------------------------

static status_code_t beep_sys_command (sys_state_t state, char *line)
{
    if(line == NULL || line[0] != 'A' || line[2] != '\0')
        return beep_prev_sys ? beep_prev_sys(state, line) : Status_Unhandled;

    char msg[48];

    if(line[1] == '0') {
        beeps_muted = true;
        report_message("beeps muted ($A9 to re-enable)", Message_Info);
        return Status_OK;
    }

    if(line[1] == '9') {
        beeps_muted = false;
        report_message("beeps enabled", Message_Info);
        return Status_OK;
    }

    const beep_note_t *tune = NULL;
    uint8_t len = 0;

    switch(line[1]) {
        case '1': tune = tune_hard_limit; len = TUNE_LEN(tune_hard_limit); break;
        case '2': tune = tune_soft_limit; len = TUNE_LEN(tune_soft_limit); break;
        case '3': tune = tune_homing;     len = TUNE_LEN(tune_homing); break;
        case '4': tune = tune_error;      len = TUNE_LEN(tune_error); break;
        case '5': tune = tune_startup;    len = TUNE_LEN(tune_startup); break;
        default:
            return beep_prev_sys ? beep_prev_sys(state, line) : Status_Unhandled;
    }

    beep_play(tune, len, BEEP_VOL_TEST);
    snprintf(msg, sizeof(msg), "tune A%c (%u notes)", line[1], (unsigned)len);
    report_message(msg, Message_Info);

    return Status_OK;
}

// ---- startup tune --------------------------------------------------------

static void beep_startup_play (void *data)
{
    if(!beeps_muted && !beep_busy())
        beep_play(tune_startup, TUNE_LEN(tune_startup), BEEP_VOL_STARTUP);
}

// ---- init ----------------------------------------------------------------

void beep_init (void)
{
    memcpy(&beep_prev_mcode, &grbl.user_mcode, sizeof(user_mcode_ptrs_t));

    grbl.user_mcode.check = beep_check;
    grbl.user_mcode.validate = beep_validate;
    grbl.user_mcode.execute = beep_execute;

    beep_prev_alarm = grbl.report.alarm_message;
    grbl.report.alarm_message = beep_alarm;

    beep_prev_status = grbl.report.status_message;
    grbl.report.status_message = beep_status;

    beep_prev_sys = grbl.on_unknown_sys_command;
    grbl.on_unknown_sys_command = beep_sys_command;

#if BUZZER_STARTUP_TUNE
    // A couple of seconds after boot, so it does not fight the startup messages
    // or an alarm that is raised while initialising.
    task_add_delayed(beep_startup_play, NULL, 2000);
#endif
}

#endif // BUZZER_ENABLE
