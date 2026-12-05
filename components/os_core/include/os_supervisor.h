/*
 * os_supervisor - the health authority. Registered as a service by system_init.c.
 *
 * Once per second it (1) feeds its hardware-watchdog subscription, (2) refreshes the CPU usage
 * sampler, and every 2 s it asks all services for health; every 5 s it checks memory limits:
 *   - internal heap below `lowmem_kb`            -> warning + OS_EVT_LOW_MEMORY
 *   - any task with less free stack than `stack_warn_b` -> warning + OS_EVT_STACK_WARN
 * After CONFIG_OS_STABLE_SECONDS of continuous health it declares the boot stable (clears the
 * crash-loop counter and confirms a pending OTA image).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int      heap_low;       /* 1 if internal heap is below the limit right now */
    int      stack_low;      /* number of tasks below the stack limit right now */
    char     worst_task[16]; /* task with the least free stack */
    uint32_t worst_free;     /* ... and how many bytes it has left */
    uint32_t heap_free_kb;
    int      heap_limit_kb;
    int      stack_limit_b;
} os_mem_report_t;

esp_err_t os_supervisor_start(void);
esp_err_t os_supervisor_health(void);
bool      os_supervisor_is_stable(void);
uint32_t  os_supervisor_healthy_seconds(void);

/* Run the memory/stack limit check immediately (used by `memwatch check` and the memory lab). */
os_mem_report_t os_supervisor_check_now(void);
/* Temporarily override the limits without touching flash. Pass -1 to go back to the settings. */
void      os_supervisor_set_override(int heap_kb, int stack_bytes);
uint32_t  os_supervisor_warning_count(void);

#ifdef __cplusplus
}
#endif
