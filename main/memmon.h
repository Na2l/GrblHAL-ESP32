/*
  memmon.h - memory headroom, measured on the machine.

  Every 10 s while a job streams (and once at job start and job end) one line goes to the log
  (RAM ring + /logs/session.log): free heap now, the LOWEST free heap since boot, the largest
  free block, and the grblHAL task's stack margin. A warning is logged when a number crosses its
  floor, so a run that came close is visible afterwards. Nothing here allocates.
*/
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MEMMON_PERIOD_MS      10000u   // a line every 10 s while a job runs
#define MEMMON_HEAP_FLOOR     40000u   // warn below this free heap (bytes)
#define MEMMON_BLOCK_FLOOR    16000u   // warn below this largest free block (bytes)
#define MEMMON_STACK_FLOOR      512u   // warn below this stack margin (bytes)

void memmon_init (void);

/* The numbers as JSON fields (no braces), for /api/info. Returns the length written. */
int memmon_json (char *buf, size_t len);

/* Called from an HTTP handler: records the web server task's own stack margin. */
void memmon_note_httpd (void);
