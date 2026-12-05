/*
 * os_labs - the OS EXPERIMENTS. Each lab is a small, SAFE, controlled demonstration of one
 * operating-system idea. They create temporary processes, measure what happens, print a result
 * table with an explanation, and report PASS / FAIL / INFO.
 *
 *   lab race        data race: lost updates without a mutex, exact result with one
 *   lab sched       priority scheduling vs equal priorities: latency + deadline misses
 *   lab inversion   priority inversion: binary semaphore vs mutex (priority inheritance)
 *   lab phil        dining philosophers: deadlock detected & recovered vs avoided by ordering
 *   lab prodcons    bounded buffer with counting semaphores (producer/consumer)
 *   lab events      event-driven (task notification) vs polling: response time
 *   lab watchdog    software watchdog: injected stall detected and recovered
 *   lab mem         heap and stack limit warnings
 *
 * None of them corrupts memory or crashes the system (the lab rules forbid that).
 */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LAB_PASS = 0,   /* the invariant that MUST hold held */
    LAB_FAIL,       /* an invariant was violated: a bug */
    LAB_INFO,       /* measurement shown; the result depends on timing and is not a pass/fail test */
} lab_status_t;

typedef struct {
    const char  *name;
    lab_status_t status;
    char         detail[170];
} lab_result_t;

lab_result_t lab_race(int iterations, const char *mode);   /* mode: "both" | "unsafe" | "safe" */
lab_result_t lab_sched(int seconds);
lab_result_t lab_inversion(void);
lab_result_t lab_phil(int seconds);
lab_result_t lab_prodcons(int items_per_producer, int buffer_size);
lab_result_t lab_events(int count);
lab_result_t lab_watchdog(void);
lab_result_t lab_mem(void);
void         lab_all(void);

esp_err_t    lab_init(void);                 /* registers /proc/labs */
bool         lab_is_running(void);
int          lab_last_results(lab_result_t *out, int max);
const char  *lab_status_name(lab_status_t s);

#ifdef __cplusplus
}
#endif
