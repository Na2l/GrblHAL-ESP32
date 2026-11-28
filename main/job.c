/*
  job.c - see job.h
*/
#include <string.h>

#include "job.h"

const char *job_state_name (job_state_t state)
{
    switch(state) {
        case Job_Running:
            return "running";
        case Job_Paused:
            return "paused";
        case Job_Error:
            return "error";
        default:
            return "idle";
    }
}

bool job_path_ok (const char *path)
{
    size_t len;

    if(path == NULL || (len = strlen(path)) < 2 || len >= JOB_PATH_MAX)
        return false;

    if(path[0] != '/')
        return false;

    return strstr(path, "..") == NULL && strchr(path, '\\') == NULL;
}

unsigned job_percent (size_t pos, size_t total)
{
    if(total == 0)
        return 0;

    if(pos >= total)
        return 100;

    return (unsigned)((pos * 100u) / total);
}

job_state_t job_state_from (bool streaming, bool hold, bool alarm)
{
    if(alarm)
        return Job_Error;

    if(!streaming)
        return Job_None;

    return hold ? Job_Paused : Job_Running;
}

job_park_step_t job_park_step (unsigned index)
{
    switch(index) {
        case 1:
            return Job_Park_Absolute;
        case 2:
            return Job_Park_Retract;
        case 3:
            return Job_Park_Absolute;
        case 4:
            return Job_Park_Origin;
        default:
            return Job_Park_None;
    }
}
