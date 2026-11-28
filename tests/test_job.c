/*
  host tests for the job runner's arithmetic (main/job.h) - what the UI may
  start and how progress is reported.
*/
#include <stdio.h>
#include <string.h>

#include "job.h"

static int fails = 0;
#define CHECK(c, ...) do { if(!(c)) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } \
                           else { printf("PASS  "); printf(__VA_ARGS__); printf("\n"); } } while(0)

int main (void)
{
    /* paths: absolute, inside the card, no parent-directory games */
    CHECK(job_path_ok("/relay4/top.nc"), "absolute path accepted");
    CHECK(!job_path_ok("top.nc"), "relative path refused (would resolve against the plugin CWD)");
    CHECK(!job_path_ok(""), "empty path refused");
    CHECK(!job_path_ok("/relay4/../../secret"), "parent traversal refused");
    CHECK(!job_path_ok("/relay4/top.nc\\x"), "backslash refused");

    char too_long[JOB_PATH_MAX + 2];
    memset(too_long, 'a', sizeof(too_long));
    too_long[0] = '/';
    too_long[sizeof(too_long) - 1] = '\0';
    CHECK(!job_path_ok(too_long), "path longer than the buffer refused");

    /* progress */
    CHECK(job_percent(0, 2000) == 0, "0 of 2000 = 0%%");
    CHECK(job_percent(1000, 2000) == 50, "1000 of 2000 = 50%%");
    CHECK(job_percent(2000, 2000) == 100, "end of file = 100%%");
    CHECK(job_percent(10, 0) == 0, "unknown size reports 0%%, not 100%%");

    /* state derivation: an alarm outranks everything else */
    CHECK(job_state_from(false, false, false) == Job_None, "not streaming = idle");
    CHECK(job_state_from(true, false, false) == Job_Running, "streaming = running");
    CHECK(job_state_from(true, true, false) == Job_Paused, "feed hold = paused");
    CHECK(job_state_from(true, false, true) == Job_Error, "alarm = error, even while streaming");
    CHECK(!strcmp(job_state_name(Job_Paused), "paused"), "state names are the strings the UI sends");

    /* park after a job: a fixed order, and it terminates */
    CHECK(job_park_step(1) == Job_Park_Absolute, "park 1: absolute mode first");
    CHECK(job_park_step(2) == Job_Park_Retract, "park 2: retract (relative, not to a stored height)");
    CHECK(job_park_step(3) == Job_Park_Absolute, "park 3: back to absolute before the coordinate move");
    CHECK(job_park_step(4) == Job_Park_Origin, "park 4: origin in machine coordinates");
    CHECK(job_park_step(5) == Job_Park_None && job_park_step(0) == Job_Park_None,
          "park ends after %d steps", JOB_PARK_STEPS);

    printf(fails ? "\n%d FAILURES\n" : "\nOK (0 failures)\n", fails);

    return fails != 0;
}
