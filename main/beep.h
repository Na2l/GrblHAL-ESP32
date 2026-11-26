/*
  beep.h - M300 beep/tone on the onboard buzzer (user M-code, LEDC PWM).
*/
#pragma once

/* Register the M300 handler. Chained after any previously installed handler. */
void beep_init (void);
