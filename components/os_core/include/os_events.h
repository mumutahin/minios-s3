/*
 * os_events - the system event bus.
 *
 * Publishers post small fixed-size events into a queue; ONE dispatcher task delivers them to
 * subscribers. Callbacks therefore run in the dispatcher task: keep them short and never block.
 * Event vocabulary is versioned (OS_EVENTS_VERSION) - add new ids, never renumber old ones.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OS_EVENTS_VERSION 1

typedef enum {
    OS_EVT_ANY              = 0,   /* subscribe-only wildcard */
    OS_EVT_BOOT_COMPLETE    = 1,   /* a=services failed, b=safe mode (0/1) */
    OS_EVT_SERVICE_STATE    = 2,   /* a=service index, b=new os_svc_state_t */
    OS_EVT_APP_STATE        = 3,   /* a=app index, b=new os_app_state_t */
    OS_EVT_SETTINGS_CHANGED = 4,   /* a=settings table index */
    OS_EVT_HEALTH_TICK      = 5,   /* a=free internal KB, b=min-ever free internal KB */
    OS_EVT_LOW_MEMORY       = 6,   /* a=free internal KB */
    OS_EVT_SAFE_MODE        = 7,   /* a=unproven boot count */
    OS_EVT_SYSTEM_STABLE    = 8,   /* boot proven healthy */
    OS_EVT_TASK_STALL       = 9,   /* a=liveness id: a monitored task stopped sending heartbeats */
    OS_EVT_TASK_RECOVERED   = 10,  /* a=liveness id: heartbeats resumed after recovery */
    OS_EVT_PROC_STATE       = 11,  /* a=pid, b=new os_proc state */
    OS_EVT_STACK_WARN       = 12,  /* a=free stack bytes of the task that crossed the threshold */
    OS_EVT_USER_BASE        = 100, /* applications: define your own ids from here up */
} os_event_id_t;

typedef struct {
    uint16_t id;
    uint32_t a;
    uint32_t b;
    uint32_t ts_ms; /* ms since boot, filled in by the bus */
} os_event_t;

typedef void (*os_event_cb_t)(const os_event_t *ev, void *ctx);

typedef struct {
    uint32_t published;
    uint32_t dropped;     /* queue full */
    uint32_t dispatched;
    uint32_t subscribers;
} os_events_stats_t;

esp_err_t   os_events_start(void);
esp_err_t   os_events_subscribe(uint16_t id, os_event_cb_t cb, void *ctx);
esp_err_t   os_events_publish(uint16_t id, uint32_t a, uint32_t b);
esp_err_t   os_events_publish_from_isr(uint16_t id, uint32_t a, uint32_t b);
void        os_events_get_stats(os_events_stats_t *out);
const char *os_event_name(uint16_t id);

#ifdef __cplusplus
}
#endif
