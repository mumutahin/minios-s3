/*
 * os_liveness - the SOFTWARE WATCHDOG ("system monitor") for our processes.
 *
 * Idea: a healthy task regularly says "I am alive" (a heartbeat). A monitor task checks
 * the time of the last heartbeat of every registered task. If a task has been silent for
 * longer than its timeout it is declared STALLED, a warning is logged, an event is
 * published and a recovery action runs (for example: restart that task).
 *
 *    monitored task:   live_beat(id)   <- "I am alive" (call it every loop)
 *    monitor task:     now - last_beat > timeout  ->  STALLED -> warning + recovery callback
 *
 * This is our own code. It is a different layer from the ESP32's HARDWARE task watchdog
 * (TWDT, configured in ESP-IDF), which resets the whole chip. Two layers on purpose:
 * this one recovers a single task gently; the hardware one is the last-resort safety net.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LIVE_MAX 12

typedef void (*live_cb_t)(int id, void *ctx);

typedef struct {
    char     name[16];
    uint32_t timeout_ms;
    uint32_t age_ms;          /* time since the last heartbeat */
    bool     stalled;
    uint32_t stalls;          /* how many stalls were detected so far */
    uint32_t recoveries;
    int      pid;
    uint32_t inject_ms;       /* uptime (ms) when a stall was injected (0 = never) */
    uint32_t detect_ms;       /* uptime (ms) when the monitor detected it */
    uint32_t recover_ms;      /* uptime (ms) when heartbeats resumed */
} live_info_t;

esp_err_t os_live_start(void);                       /* starts the monitor task */
int       live_register(const char *name, uint32_t timeout_ms, live_cb_t on_stall, void *ctx);
void      live_unregister(int id);
void      live_beat(int id);
void      live_set_pid(int id, int pid);
int       live_find(const char *name);
bool      live_get(int id, live_info_t *out);

/* Stall SIMULATION (safe, controlled): ask a cooperating task to stop beating. */
bool      live_inject_stall(const char *name);
bool      live_should_stall(int id);                 /* the monitored task asks this each loop */

void      live_print(void);
const char *live_restart_policy(void);

#ifdef __cplusplus
}
#endif
