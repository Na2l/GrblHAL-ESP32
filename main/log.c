/*
  log.c - persistent log on the SD card.

  The console ring lives in RAM and dies with a reset, which is exactly when it is
  needed: a stop, a hang or a panic leaves nothing behind. Every line the UI prints
  is mirrored into /logs/session.log, flushed by a delayed task so the normal
  output path never blocks on the card.

  Cost: 1 KB of static RAM, no task of its own, one open/append/close per second
  while there is something to write.
*/
#include "driver.h"

#if LOG_ENABLE

#include <stdio.h>
#include <string.h>

#include "esp_system.h"

#include "grbl/task.h"
#include "grbl/vfs.h"

#include "log.h"

#define LOG_PATH     "/logs/session.log"
#define LOG_MAX_SIZE (128u * 1024u)
#define LOG_RING     1024

static char ring[LOG_RING];
static volatile size_t head, tail;
static bool flushing;

/* One spinlock for the push only: the console task, the httpd task and now the diagnostic
   logger all append here, and two producers interleaving a multi-byte line would splice
   their text together. The flush task reads head/tail under the same lock. */
static portMUX_TYPE log_mux = portMUX_INITIALIZER_UNLOCKED;

void log_write (const char *s)
{
    if(s == NULL)
        return;

    taskENTER_CRITICAL(&log_mux);

    while(*s) {
        size_t next = (head + 1) % LOG_RING;
        if(next == tail)
            break;                          // full: drop, never block
        ring[head] = *s++;
        head = next;
    }

    taskEXIT_CRITICAL(&log_mux);
}

static void log_header (void)
{
    char line[96];
    snprintf(line, sizeof(line), "\n=== boot · reset %d ===\n", (int)esp_reset_reason());
    log_write(line);
}

static void log_flush (void *data)
{
    if(head != tail && !flushing) {
        flushing = true;

        vfs_file_t *f = vfs_open(LOG_PATH, "a");
        if(f) {
            // keep the file bounded: start over when it gets too big
            vfs_stat_t st;
            if(vfs_stat(LOG_PATH, &st) == 0 && st.st_size > LOG_MAX_SIZE) {
                vfs_close(f);
                vfs_unlink(LOG_PATH);
                f = vfs_open(LOG_PATH, "w");
                log_header();
            }
            if(f) {
                while(tail != head) {
                    size_t run = (head > tail) ? head - tail : LOG_RING - tail;
                    if(vfs_write(&ring[tail], 1, run, f) != run)
                        break;
                    tail = (tail + run) % LOG_RING;
                }
                vfs_close(f);
            }
        }

        flushing = false;
    }

    task_add_delayed(log_flush, NULL, 1000);
}

void log_init (void)
{
    vfs_mkdir("/logs");
    log_header();
    task_add_delayed(log_flush, NULL, 1500);
}

#endif // LOG_ENABLE
