/*
  memmon.c - see memmon.h.
*/
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_heap_caps.h"

#include "grbl/hal.h"
#include "grbl/stream.h"
#include "grbl/task.h"

#include "lg.h"
#include "memmon.h"

static uint32_t mm_stack_grbl = UINT32_MAX;    // lowest grblHAL task stack margin seen (bytes)
static uint32_t mm_stack_httpd = UINT32_MAX;   // lowest web server task stack margin seen (bytes)
static bool mm_was_running;
static uint32_t mm_tick;                       // 1 s ticks since the last line while running

static uint32_t mm_stack_now (void)
{
    // FreeRTOS on ESP-IDF counts the high-water mark in BYTES (StackType_t is uint8_t).
    return (uint32_t)uxTaskGetStackHighWaterMark(NULL);
}

void memmon_note_httpd (void)
{
    uint32_t s = mm_stack_now();
    if(s < mm_stack_httpd)
        mm_stack_httpd = s;
}

int memmon_json (char *buf, size_t len)
{
    return snprintf(buf, len,
                    "\"free_heap\":%u,\"min_free_heap\":%u,\"largest_block\":%u,"
                    "\"stack_free_grbl\":%u,\"stack_free_httpd\":%u",
                    (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
                    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                    (unsigned)(mm_stack_grbl == UINT32_MAX ? 0 : mm_stack_grbl),
                    (unsigned)(mm_stack_httpd == UINT32_MAX ? 0 : mm_stack_httpd));
}

static void memmon_line (const char *why)
{
    uint32_t heap = esp_get_free_heap_size(), low = esp_get_minimum_free_heap_size();
    uint32_t block = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    bool low_mem = low < MEMMON_HEAP_FLOOR || block < MEMMON_BLOCK_FLOOR ||
                   mm_stack_grbl < MEMMON_STACK_FLOOR || mm_stack_httpd < MEMMON_STACK_FLOOR;

    if(low_mem)
        LG_W(LG_MOD_JOB, "MEM LOW %s: heap %u min %u block %u stack grbl %u httpd %u",
             why, (unsigned)heap, (unsigned)low, (unsigned)block,
             (unsigned)mm_stack_grbl, (unsigned)(mm_stack_httpd == UINT32_MAX ? 0 : mm_stack_httpd));
    else
        LG_W(LG_MOD_JOB, "mem %s: heap %u min %u block %u stack grbl %u httpd %u",
             why, (unsigned)heap, (unsigned)low, (unsigned)block,
             (unsigned)mm_stack_grbl, (unsigned)(mm_stack_httpd == UINT32_MAX ? 0 : mm_stack_httpd));
}

/* Runs on the grblHAL task (foreground task list), once a second. */
static void memmon_tick (void *data)
{
    bool running = stream_is_file();
    uint32_t s = mm_stack_now();

    (void)data;

    if(s < mm_stack_grbl)
        mm_stack_grbl = s;

    if(running && !mm_was_running) {
        memmon_line("job start");
        mm_tick = 0;
    } else if(!running && mm_was_running)
        memmon_line("job end");
    else if(running && ++mm_tick >= MEMMON_PERIOD_MS / 1000u) {
        memmon_line("job");
        mm_tick = 0;
    }

    mm_was_running = running;

    task_add_delayed(memmon_tick, NULL, 1000);
}

void memmon_init (void)
{
    task_add_delayed(memmon_tick, NULL, 1000);
}
