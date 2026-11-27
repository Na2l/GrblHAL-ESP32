/* log.h - persistent console log on the SD card (/logs/session.log). */
#pragma once

#include "driver.h"                 // for LOG_ENABLE

#if LOG_ENABLE

/* Start the logger: writes a boot header and schedules the flush task. */
void log_init (void);

/* Append text to the log (buffered in RAM; flushed by the task). */
void log_write (const char *s);

#else

static inline void log_init (void) {}
static inline void log_write (const char *s) { (void)s; }

#endif
