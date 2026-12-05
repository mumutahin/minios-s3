/*
 * os_telemetry.c - feeds the desktop dashboard (the "window").
 *
 * `telemetry on [ms]` starts a small process that, every N milliseconds, prints one line
 *     @T{ ...one JSON object describing the whole system... }
 * and forwards OS events as   @E{...}.  The dashboard (tools/minios-desktop.html) reads these lines
 * over the same USB serial cable and draws charts and tables. Nothing here is needed by the OS
 * itself: it only READS state that other modules already keep (process table, IPC registry, ...).
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_diag.h"
#include "os_events.h"
#include "os_evtd.h"
#include "os_fs.h"
#include "os_ipc.h"
#include "os_jobs.h"
#include "os_labs.h"
#include "os_liveness.h"
#include "os_proc.h"
#include "os_report.h"
#include "os_safemode.h"
#include "os_supervisor.h"
#include "sh_internal.h"

#define BUF_SIZE 9216
#define RING_LEN 16

typedef struct { uint32_t ts; uint16_t id; uint32_t a, b; } evrec_t;

static evrec_t       s_ring[RING_LEN];
static volatile int  s_head, s_tail;
static portMUX_TYPE  s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile int  s_pid = -1;
static bool          s_subscribed;

typedef struct { char *b; size_t cap, n; } jb_t;

static void jf(jb_t *j, const char *fmt, ...)
{
    if (j->n >= j->cap - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(j->b + j->n, j->cap - j->n, fmt, ap);
    va_end(ap);
    if (w > 0) {
        j->n += (size_t)w;
    }
    if (j->n >= j->cap) {
        j->n = j->cap - 1;
    }
}

static void on_event(const os_event_t *ev, void *ctx)
{
    (void)ctx;
    if (!os_report_enabled() || ev->id == OS_EVT_HEALTH_TICK) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    int next = (s_head + 1) % RING_LEN;
    if (next != s_tail) {                           /* drop the event if the ring is full */
        s_ring[s_head] = (evrec_t){ ev->ts_ms, ev->id, ev->a, ev->b };
        s_head = next;
    }
    portEXIT_CRITICAL(&s_mux);
}

static void drain_events(void)
{
    for (;;) {
        evrec_t e;
        bool have = false;
        portENTER_CRITICAL(&s_mux);
        if (s_tail != s_head) {
            e = s_ring[s_tail];
            s_tail = (s_tail + 1) % RING_LEN;
            have = true;
        }
        portEXIT_CRITICAL(&s_mux);
        if (!have) {
            return;
        }
        char js[120];
        snprintf(js, sizeof(js), "{\"ts\":%u,\"id\":\"%s\",\"a\":%u,\"b\":%u}", (unsigned)e.ts, os_event_name(e.id),
                 (unsigned)e.a, (unsigned)e.b);
        os_report_emit('E', js);
    }
}

static int cmp_cpu(const void *a, const void *b)
{
    const os_cpu_row_t *x = a, *y = b;
    if (y->cpu_pct != x->cpu_pct) return y->cpu_pct - x->cpu_pct;
    return y->prio - x->prio;
}

static void build_sample(jb_t *j)
{
    uint32_t i_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    size_t ru = 0, rc = 0;
    uint64_t ft = 0, ff = 0;
    fs_usage(&ru, &rc, &ft, &ff);

    jf(j, "{\"t\":%u,\"mode\":\"%s\",\"stable\":%d,\"busy\":%d,", (unsigned)os_diag_uptime_s(),
       os_safemode_active() ? "safe" : "normal", os_supervisor_is_stable() ? 1 : 0, os_diag_busy_pct());
    jf(j, "\"heap\":[%u,%u,%u,%u,%u],", (unsigned)(heap_caps_get_free_size(i_caps) / 1024),
       (unsigned)(heap_caps_get_total_size(i_caps) / 1024), (unsigned)(heap_caps_get_minimum_free_size(i_caps) / 1024),
       (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), (unsigned)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024));
    jf(j, "\"fs\":[%u,%u,%u,%u],", (unsigned)(ru / 1024), (unsigned)(rc / 1024), (unsigned)((ft - ff) / 1024),
       (unsigned)(ft / 1024));

    os_cpu_row_t *rows = malloc(48 * sizeof(os_cpu_row_t));
    jf(j, "\"tasks\":[");
    if (rows) {
        int n = os_diag_cpu_rows(rows, 48, NULL);
        qsort(rows, (size_t)n, sizeof(os_cpu_row_t), cmp_cpu);
        for (int i = 0; i < n && i < 14; i++) {
            jf(j, "%s[\"%s\",\"%s\",%d,%d,%u,%d]", i ? "," : "", rows[i].name, os_diag_task_state_name(rows[i].state),
               rows[i].prio, rows[i].core, (unsigned)rows[i].stack_free, rows[i].cpu_pct);
        }
        free(rows);
    }
    jf(j, "],\"procs\":[");
    os_proc_info_t *pi = malloc(PROC_MAX * sizeof(os_proc_info_t));
    if (pi) {
        int n = os_proc_snapshot(pi, PROC_MAX, false);
        bool first = true;
        for (int i = 0; i < n; i++) {
            jf(j, "%s[%d,\"%s\",\"%c\",%d,%d,%u,%u,%u,%d]", first ? "" : ",", pi[i].pid, pi[i].name, pi[i].state,
               pi[i].prio, pi[i].cpu_pct, (unsigned)pi[i].stack_free, (unsigned)pi[i].progress, (unsigned)pi[i].age_s,
               pi[i].kernel ? 1 : 0);
            first = false;
        }
        free(pi);
    }
    jf(j, "],\"ipc\":[");
    bool first = true;
    for (int i = 0; i < IPC_MAX; i++) {
        ipc_obj_t o;
        char st[24];
        if (ipc_get(i, &o, st, sizeof(st))) {
            jf(j, "%s[\"%s\",\"%s\",\"%s\",%u,%u,%u]", first ? "" : ",", o.name, ipc_type_name(o.type), st,
               (unsigned)o.ops_a, (unsigned)o.ops_b, (unsigned)o.ops_c);
            first = false;
        }
    }
    job_stats_t js;
    jobs_get_stats(&js);
    jf(j, "],\"jobs\":[%u,%u,%u,%u,%u,%d],\"live\":[", (unsigned)js.pending, (unsigned)js.capacity, (unsigned)js.submitted,
       (unsigned)js.rejected, (unsigned)js.done, js.worker_alive ? 1 : 0);
    first = true;
    for (int i = 0; i < LIVE_MAX; i++) {
        live_info_t li;
        if (live_get(i, &li)) {
            jf(j, "%s[\"%s\",%u,%u,%d,%u,%u]", first ? "" : ",", li.name, (unsigned)li.age_ms, (unsigned)li.timeout_ms,
               li.stalled ? 1 : 0, (unsigned)li.stalls, (unsigned)li.recoveries);
            first = false;
        }
    }
    evtd_stats_t es;
    evtd_get_stats(&es);
    os_events_stats_t bus;
    os_events_get_stats(&bus);
    jf(j, "],\"evd\":[[%u,%u,%u],[%u,%u,%u],[%u,%u,%u]],\"ev\":[%u,%u],\"warn\":%u,\"lab\":%d}",
       (unsigned)es.fired[0], (unsigned)es.handled[0], (unsigned)es.avg_us[0], (unsigned)es.fired[1], (unsigned)es.handled[1],
       (unsigned)es.avg_us[1], (unsigned)es.fired[2], (unsigned)es.handled[2], (unsigned)es.avg_us[2],
       (unsigned)bus.published, (unsigned)bus.dropped, (unsigned)os_supervisor_warning_count(), lab_is_running() ? 1 : 0);
}

static void telemetry_main(os_proc_t *self, const char *args)
{
    uint32_t period = (uint32_t)atoi(args && *args ? args : "1500");
    if (period < 500) period = 500;
    if (period > 10000) period = 10000;
    char *buf = heap_caps_malloc(BUF_SIZE, MALLOC_CAP_8BIT);
    if (!buf) {
        return;
    }
    while (!os_proc_should_exit(self)) {
        jb_t j = { .b = buf, .cap = BUF_SIZE, .n = 0 };
        buf[0] = '\0';
        build_sample(&j);
        os_report_emit('T', buf);
        drain_events();
        self->progress++;
        if (os_proc_sleep(self, period)) {
            break;
        }
    }
    heap_caps_free(buf);
}

static int cmd_telemetry(int argc, char **argv)
{
    os_proc_t *p = s_pid > 0 ? os_proc_by_pid(s_pid) : NULL;
    if (argc >= 2 && strcmp(argv[1], "on") == 0) {
        /* An earlier "telemetry off" only ASKS the process to exit. If "on" arrives before it is gone, the old
         * code saw a running process, said "already on" and left the output switched off. Wait for it to finish. */
        for (int i = 0; i < 50 && p && p->state == PROC_RUNNING && p->term_req; i++) {
            vTaskDelay(pdMS_TO_TICKS(10));
            p = os_proc_by_pid(s_pid);
        }
        if (p && p->state == PROC_STOPPED) {                 /* somebody stopped it with SIGSTOP: wake it, do not start a second one */
            os_proc_signal(s_pid, OS_SIGCONT);
            os_report_enable(true);
            printf("telemetry resumed (pid %d)\n", s_pid);
            return 0;
        }
        if (p && p->state == PROC_RUNNING && !p->term_req) {
            os_report_enable(true);                          /* make sure the output really is on */
            printf("telemetry already on (pid %d)\n", s_pid);
            return 0;
        }
        os_report_enable(true);
        s_pid = os_proc_spawn("telemetryd", telemetry_main, argc > 2 ? argv[2] : "1500", 3, 6144, -1, false);
        if (s_pid < 0) {
            os_report_enable(false);
            printf("telemetry: could not start (out of memory / process table full)\n");
            return 1;
        }
        printf("telemetry on (pid %d): machine-readable @T/@E lines are now printed for the dashboard\n", s_pid);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "off") == 0) {
        if (p && p->state == PROC_STOPPED) {
            os_proc_signal(s_pid, OS_SIGCONT);               /* a stopped process cannot see SIGTERM */
        }
        if (p && (p->state == PROC_RUNNING || p->state == PROC_STOPPED)) {
            os_proc_signal(s_pid, OS_SIGTERM);
        }
        os_report_enable(false);
        printf("telemetry off\n");
        return 0;
    }
    printf("telemetry is %s.  usage: telemetry on [period_ms 500..10000] | off\n", os_report_enabled() ? "ON" : "off");
    return 0;
}

void os_telemetry_register(void)
{
    if (!s_subscribed) {
        os_events_subscribe(OS_EVT_ANY, on_event, NULL);
        s_subscribed = true;
    }
    sh_register("telemetry", "data feed for the desktop dashboard", "on [ms] | off", cmd_telemetry,
                MAN("telemetry [on [period_ms] | off]",
                    "a monitoring agent: periodically publishes the OS state as JSON lines that a GUI turns into charts",
                    "telemetry on   (then open tools/minios-desktop.html)   |   telemetry off"));
}
