/*
 * os_diag - read-only diagnostics used by the shell and the boot report.
 * Everything prints to stdout (the console).
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char     name[16];
    int      prio;
    int      state;        /* eTaskState: 0 running, 1 ready, 2 blocked, 3 suspended, 4 deleted */
    int      core;         /* -1 = not pinned / unknown */
    uint32_t stack_hwm;    /* bytes ever unused (smaller = closer to overflow) */
    uint32_t runtime;      /* raw run-time counter (low 32 bits) */
} os_task_info_t;

void     os_diag_boot_report(void);
void     os_diag_heap(void);
void     os_diag_tasks(void);
void     os_diag_partitions(void);
void     os_diag_uptime_str(char *buf, size_t len);
uint32_t os_diag_uptime_s(void);
uint32_t os_diag_free_internal_kb(void);
uint32_t os_diag_min_free_internal_kb(void);
const char *os_diag_task_state_name(int state);

/* Snapshot for `top`: fills up to `max` entries, returns count. *total_rt = total run-time counter. */
int      os_diag_snapshot_tasks(os_task_info_t *out, int max, uint32_t *total_rt);

/* ---- CPU usage sampler -------------------------------------------------------------------
 * os_diag_cpu_update() is called once per second by the supervisor. It compares the FreeRTOS
 * run-time counters with the previous sample, so "cpu_pct" means "share of the last second",
 * not "average since boot". `top`, `ps`, /proc and the dashboard all read the same numbers. */
typedef struct {
    char     name[16];
    int      prio;
    int      state;
    int      core;
    uint32_t stack_free;   /* bytes (high-water mark) */
    int      cpu_pct;      /* 0..100, share of the whole chip (all cores) */
} os_cpu_row_t;

void os_diag_cpu_update(void);
int  os_diag_cpu_pct_for(const char *task_name);
int  os_diag_cpu_rows(os_cpu_row_t *out, int max, int *busy_pct);
int  os_diag_busy_pct(void);   /* whole-chip load over the last second, 0..100 */

/* Pattern memory test (address-in-address, inverse, 0xAA/0x55). Returns number of bad words. */
uint32_t os_diag_memtest(int use_psram, size_t kb);

#ifdef __cplusplus
}
#endif
