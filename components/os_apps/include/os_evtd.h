/*
 * os_evtd - EVENT-DRIVEN design  (assigned theme: "Event-Driven Mini OS").
 *
 * The daemon `evtd` sleeps (BLOCKED, using no CPU) on a FreeRTOS EVENT GROUP. `event fire A`
 * (from the shell) sets a bit; the scheduler wakes evtd, which runs a different action for each
 * event type and measures its RESPONSE TIME (time from the fire command to the handler start).
 *
 *   event A: count it            event B: write a log line            event C: small computation
 *
 * Teaching point: event-group bits are FLAGS, not counters. If you fire A twice before evtd runs,
 * the two events MERGE into one; we count this as "merged". Use a queue or counting semaphore when
 * every single event must be handled.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t evtd_init(void);
esp_err_t evtd_fire(char which);        /* 'A', 'B' or 'C' */
void      evtd_print_stats(void);

typedef struct {
    uint32_t fired[3], handled[3], merged[3];
    uint32_t last_us[3], avg_us[3], max_us[3];
    bool     daemon_alive;
} evtd_stats_t;
void      evtd_get_stats(evtd_stats_t *out);

#ifdef __cplusplus
}
#endif
