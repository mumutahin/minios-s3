#pragma once
/* Internal helpers shared by the lab files (not part of the public API). */
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "os_labs.h"
#include "os_proc.h"

bool         lab_begin(void);                 /* false if another lab is already running */
void         lab_end(void);
lab_result_t lab_finish(const char *name, lab_status_t st, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void         lab_sleep_ms(uint32_t ms);       /* sleeps at least one scheduler tick */
uint32_t     lab_rand(uint32_t lo, uint32_t hi);
uint32_t     lab_calibrate_iters_per_ms(void);

/* CPU-bound work measured in LOOP ITERATIONS (not wall-clock time), so that being preempted makes
 * the job take longer in real time - exactly what the scheduling labs need to show. */
static inline void lab_burn(uint32_t iterations)
{
    for (volatile uint32_t i = 0; i < iterations; i++) {
    }
}

int          lab_spawn(const char *name, os_proc_fn_t fn, const char *arg, int prio, uint32_t stack, int core);
bool         lab_wait_bits(EventGroupHandle_t eg, uint32_t bits, uint32_t timeout_ms);
void         lab_emit_json(char tag, const char *json);
