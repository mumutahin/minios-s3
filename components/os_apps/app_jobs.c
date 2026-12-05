#include "os_jobs.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "os_ipc.h"
#include "os_procfs.h"
#include "os_proc.h"

static const char *TAG = "jobd";

typedef struct {
    uint32_t id;
    uint8_t  type;
    uint32_t arg;
    char     text[24];
    uint32_t enq_ms;
} job_t;

typedef struct {
    uint32_t id;
    uint8_t  type;
    uint32_t arg;
    uint32_t result;
    uint32_t wait_ms;   /* time spent waiting in the queue */
    uint32_t run_ms;    /* time spent running */
} job_result_t;

#define HIST_LEN 8

static QueueHandle_t   s_q;
static int             s_q_ipc = -1;
static volatile uint32_t s_submitted, s_rejected, s_done, s_max_depth;
static uint32_t        s_next_id = 1;
static job_result_t    s_hist[HIST_LEN];
static volatile uint32_t s_hist_n;
static volatile int    s_pid = -1;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

const char *job_type_name(job_type_t t)
{
    switch (t) {
    case JOB_COMPUTE: return "compute";
    case JOB_SLEEP:   return "sleep";
    case JOB_ECHO:    return "echo";
    }
    return "?";
}

bool jobs_parse_type(const char *s, job_type_t *out)
{
    if (!strcmp(s, "compute")) { *out = JOB_COMPUTE; return true; }
    if (!strcmp(s, "sleep"))   { *out = JOB_SLEEP;   return true; }
    if (!strcmp(s, "echo"))    { *out = JOB_ECHO;    return true; }
    return false;
}

static uint32_t count_primes_below(uint32_t n)
{
    uint32_t count = 0;
    for (uint32_t i = 2; i < n; i++) {
        bool prime = true;
        for (uint32_t d = 2; d * d <= i; d++) {
            if (i % d == 0) {
                prime = false;
                break;
            }
        }
        if (prime) {
            count++;
        }
    }
    return count;
}

esp_err_t jobs_submit(job_type_t type, uint32_t arg, const char *text)
{
    if (!s_q) {
        return ESP_ERR_INVALID_STATE;
    }
    job_t j;
    memset(&j, 0, sizeof(j));
    j.id = __atomic_fetch_add(&s_next_id, 1, __ATOMIC_RELAXED);
    j.type = (uint8_t)type;
    j.arg = arg;
    if (text) {
        snprintf(j.text, sizeof(j.text), "%s", text);
    }
    j.enq_ms = now_ms();
    if (!ipc_queue_send(s_q_ipc, &j, 0)) {             /* non-blocking: full queue => reject */
        __atomic_fetch_add(&s_rejected, 1, __ATOMIC_RELAXED);
        return ESP_ERR_NO_MEM;
    }
    __atomic_fetch_add(&s_submitted, 1, __ATOMIC_RELAXED);
    uint32_t depth = (uint32_t)uxQueueMessagesWaiting(s_q);
    if (depth > s_max_depth) {
        s_max_depth = depth;
    }
    return ESP_OK;
}

static void jobd_main(os_proc_t *self, const char *args)
{
    (void)args;
    job_t j;
    while (!os_proc_should_exit(self)) {
        if (!ipc_queue_recv(s_q_ipc, &j, 300)) {
            continue;                                   /* nothing to do: we were BLOCKED, not spinning */
        }
        uint32_t start = now_ms();
        uint32_t result = 0;
        switch (j.type) {
        case JOB_COMPUTE: result = count_primes_below(j.arg > 60000 ? 60000 : j.arg); break;
        case JOB_SLEEP:   os_proc_sleep(self, j.arg > 5000 ? 5000 : j.arg); result = j.arg; break;
        case JOB_ECHO:    result = (uint32_t)strlen(j.text); break;
        default:          break;
        }
        uint32_t end = now_ms();
        job_result_t *r = &s_hist[s_hist_n % HIST_LEN];
        r->id = j.id;
        r->type = j.type;
        r->arg = j.arg;
        r->result = result;
        r->wait_ms = start - j.enq_ms;
        r->run_ms = end - start;
        s_hist_n++;
        __atomic_fetch_add(&s_done, 1, __ATOMIC_RELAXED);
        self->progress++;
    }
}

static bool jobd_running(void)
{
    os_proc_t *p = s_pid > 0 ? os_proc_by_pid(s_pid) : NULL;
    return p && (p->state == PROC_RUNNING || p->state == PROC_STOPPED);
}

static esp_err_t jobd_start(void)
{
    if (jobd_running()) {
        return ESP_OK;
    }
    s_pid = os_proc_spawn("jobd", jobd_main, "", 5, 3072, -1, false);
    if (s_pid < 0) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "worker started (pid %d)", s_pid);
    return ESP_OK;
}

static esp_err_t jobd_stop(void)
{
    os_proc_signal(s_pid, OS_SIGTERM);
    for (int i = 0; i < 60 && jobd_running(); i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    return jobd_running() ? ESP_ERR_TIMEOUT : ESP_OK;
}

void jobs_get_stats(job_stats_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!s_q) {
        return;
    }
    o->pending = (uint32_t)uxQueueMessagesWaiting(s_q);
    o->capacity = JOBQ_LEN;
    o->submitted = s_submitted;
    o->rejected = s_rejected;
    o->done = s_done;
    o->max_depth = s_max_depth;
    o->worker_alive = jobd_running();
}

void jobs_print_status(void)
{
    job_stats_t s;
    jobs_get_stats(&s);
    printf("job queue : %u/%u pending (deepest seen: %u)\n", (unsigned)s.pending, (unsigned)s.capacity,
           (unsigned)s.max_depth);
    printf("submitted : %u   rejected (queue full): %u   completed: %u\n", (unsigned)s.submitted,
           (unsigned)s.rejected, (unsigned)s.done);
    printf("worker    : %s\n", s.worker_alive ? "jobd is running" : "jobd is NOT running (jobs just wait in the queue)");
}

void jobs_print_history(void)
{
    printf("%5s %-8s %7s %9s %8s %8s\n", "JOB", "TYPE", "ARG", "RESULT", "WAIT-MS", "RUN-MS");
    uint32_t n = s_hist_n;
    uint32_t first = n > HIST_LEN ? n - HIST_LEN : 0;
    for (uint32_t i = first; i < n; i++) {
        job_result_t *r = &s_hist[i % HIST_LEN];
        printf("%5u %-8s %7u %9u %8u %8u\n", (unsigned)r->id, job_type_name((job_type_t)r->type), (unsigned)r->arg,
               (unsigned)r->result, (unsigned)r->wait_ms, (unsigned)r->run_ms);
    }
    if (n == 0) {
        printf("(no job has finished yet)\n");
    }
}

static size_t gen_jobs(char *buf, size_t cap)
{
    job_stats_t s;
    jobs_get_stats(&s);
    int n = snprintf(buf, cap, "pending: %u/%u\nsubmitted: %u\nrejected_full: %u\ncompleted: %u\nmax_depth: %u\nworker: %s\n",
                     (unsigned)s.pending, (unsigned)s.capacity, (unsigned)s.submitted, (unsigned)s.rejected,
                     (unsigned)s.done, (unsigned)s.max_depth, s.worker_alive ? "running" : "stopped");
    return (size_t)n < cap ? (size_t)n : cap - 1;
}

esp_err_t jobs_init(void)
{
    s_q = xQueueCreate(JOBQ_LEN, sizeof(job_t));
    if (!s_q) {
        return ESP_ERR_NO_MEM;
    }
    s_q_ipc = ipc_register("job_queue", IPC_QUEUE, s_q);
    procfs_register("jobs", gen_jobs, "job queue statistics");
    return ESP_OK;
}

os_app_t g_app_jobd = {
    .name = "jobd",
    .desc = "job worker (queue consumer): runs jobs submitted with `jobq add`",
    .start = jobd_start,
    .stop = jobd_stop,
    .running = jobd_running,
    .autostart = true,
};
