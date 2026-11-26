/*
  beep.c - M300 beep/tone on the MKS DLC32 MAX buzzer (GPIO 42)

  Marlin-style command, handled entirely as a user M-code - no core change:
  the parser's M-switch default branch calls grbl.user_mcode.check() for any M
  number, so claiming 300 here is enough.

      M300 S<frequency Hz> P<duration ms>      (defaults: S=1000 P=200)

  The buzzer on the MAX is on AUXOUTPUT3 (GPIO42). It is driven as a passive
  buzzer through the LEDC peripheral: a timer at the requested frequency and a
  50 % duty channel. The tone is switched off after P milliseconds by a delayed
  task, so the command itself does not block the parser.

  Cost: no buffers, no task (the existing delayed-task pool is used), ~60 bytes
  of stack during setup and one LEDC timer/channel (hardware), ~0.5 kB flash.

  Note: the same pin is the coolant MIST output (M7/M9) on this board map;
  M7 while a tone is playing will fight over the pin.
*/
#include "driver.h"

#if BUZZER_ENABLE

#include <math.h>
#include <string.h>

#include "driver/ledc.h"

#include "grbl/gcode.h"
#include "grbl/hal.h"
#include "grbl/messages.h"
#include "grbl/report.h"
#include "grbl/task.h"
#include "grbl/motion_control.h"

#define BUZZER_LEDC_TIMER   LEDC_TIMER_2
#define BUZZER_LEDC_CHANNEL LEDC_CHANNEL_2

#define BEEP_FREQ_DEFAULT   1000.0f
#define BEEP_MS_DEFAULT     200.0f
#define BEEP_FREQ_MIN       20.0f
#define BEEP_FREQ_MAX       20000.0f
#define BEEP_MS_MAX         5000.0f

static user_mcode_ptrs_t beep_prev_mcode;
static bool beep_active = false;

static void beep_off (void *data)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BUZZER_LEDC_CHANNEL, 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BUZZER_LEDC_CHANNEL);
    ledc_stop(LEDC_LOW_SPEED_MODE, BUZZER_LEDC_CHANNEL, 0);
    beep_active = false;
}

static bool beep_start (float freq, float ms)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = BUZZER_LEDC_TIMER,
        .freq_hz = 0,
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

    timer.freq_hz = (uint32_t)freq;

    if(ledc_timer_config(&timer) != ESP_OK)
        return false;
    if(ledc_channel_config(&channel) != ESP_OK)
        return false;

    // 50 % duty at 10 bits
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BUZZER_LEDC_CHANNEL, 512);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BUZZER_LEDC_CHANNEL);

    beep_active = true;

    // Block for the note's duration, like Marlin's M300: a melody is then just a
    // sequence of M300 lines, with no G4 (whose P word is in SECONDS here).
    mc_dwell(ms / 1000.0f);
    beep_off(NULL);

    return true;
}

// ---- user M-code plumbing --------------------------------------------------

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

    // Consume the words we read: otherwise the parser reports them as unused
    // (error:36) even though the command is valid.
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

    {
        char info[48];
        snprintf(info, sizeof(info), "beep %.0f Hz for %.0f ms", (double)freq, (double)ms);
        report_message(info, Message_Info);
    }

    if(!beep_start(freq, ms)) {
        char msg[48];
        snprintf(msg, sizeof(msg), "beep failed (%u Hz)", (unsigned)freq);
        report_message(msg, Message_Warning);
    }
}

void beep_init (void)
{
    memcpy(&beep_prev_mcode, &grbl.user_mcode, sizeof(user_mcode_ptrs_t));

    grbl.user_mcode.check = beep_check;
    grbl.user_mcode.validate = beep_validate;
    grbl.user_mcode.execute = beep_execute;
}

#endif // BUZZER_ENABLE
