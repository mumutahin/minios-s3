/*
 * os_jobs - PRODUCER / CONSUMER with a message queue  (assigned theme: "Multitasking Console OS").
 *
 *   shell (producer) --job_t--> [ queue, 8 slots ] --job_t--> jobd worker process (consumer)
 *
 * The shell never does the heavy work itself: it only drops a small "job" message into a FreeRTOS
 * queue and returns to the prompt at once. A separate worker process (jobd) takes jobs out of the
 * queue and runs them. Because the queue is BOUNDED, a flood of jobs shows backpressure: when all
 * 8 slots are full the producer is told "queue full" instead of running out of memory.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "os_app.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JOBQ_LEN 8

typedef enum { JOB_COMPUTE = 0, JOB_SLEEP, JOB_ECHO } job_type_t;

typedef struct {
    uint32_t pending, capacity;
    uint32_t submitted, rejected, done;
    uint32_t max_depth;
    bool     worker_alive;
} job_stats_t;

esp_err_t   jobs_init(void);
esp_err_t   jobs_submit(job_type_t type, uint32_t arg, const char *text);   /* non-blocking */
void        jobs_get_stats(job_stats_t *out);
void        jobs_print_status(void);
void        jobs_print_history(void);
const char *job_type_name(job_type_t t);
bool        jobs_parse_type(const char *s, job_type_t *out);

#ifdef __cplusplus
}
#endif
