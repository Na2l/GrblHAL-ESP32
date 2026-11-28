/*
  job.h - the job runner's arithmetic, isolated so it can be tested on the host
  (tests/test_job.c). The streaming itself is the SD card plugin's
  ($F=<file>, grbl/fs_stream.c); this file only decides what the UI may start
  and how progress is reported, which is where the mistakes live.
*/
#pragma once

#include <stdbool.h>
#include <stddef.h>

#define JOB_PATH_MAX 64

typedef enum {
    Job_None = 0,   // nothing running
    Job_Running,    // file streaming, planner moving
    Job_Paused,     // feed hold or tool change
    Job_Error       // stopped in alarm
} job_state_t;

const char *job_state_name (job_state_t state);

/* A path the runner accepts: absolute, bounded, no parent-directory games.
   Relative names would resolve against the plugin's working directory, which
   is not where the UI thinks it is. */
bool job_path_ok (const char *path);

/* Byte progress as a percentage, 0 when the size is unknown. */
unsigned job_percent (size_t pos, size_t total);

job_state_t job_state_from (bool streaming, bool hold, bool alarm);
