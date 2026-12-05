/*
 * labs_sched.c - SCHEDULING labs: priority scheduler with timeline (Gantt) output, and
 * event-driven versus polling response time.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "os_proc.h"
#include "labs_common.h"

/* =============================================================== lab sched */

#define NT          3
#define SEG_MAX     160
#define SEG_WINDOW_US 1500000        /* the timeline shows the first 1.5 s of each run */

typedef struct {
    char     name[2];
    int      prio;
    uint32_t period_ms, work_ms;
    uint32_t jobs, misses;
    uint64_t lat_sum_us;
    uint32_t lat_max_us, resp_max_us;
} st_t;

typedef struct { uint8_t lane; uint32_t start_us, end_us; } seg_t;

static st_t                 S[NT];
static volatile bool        S_run;
static uint32_t             S_ipms;
static TickType_t           S_start_tick;
static int64_t              S_t0_us;
static seg_t                S_seg[SEG_MAX];
static volatile int         S_nseg;
static EventGroupHandle_t   S_done;

static void sched_main(os_proc_t *self, const char *args)
{
    int idx = atoi(args);
    st_t *t = &S[idx];
    TickType_t last = xTaskGetTickCount();
    TickType_t wait = S_start_tick - last;
    if ((int32_t)wait > 0) {
        vTaskDelay(wait);                                   /* all three start at the same tick: the "critical instant" */
    }
    last = S_start_tick;
    int64_t release = S_t0_us;                              /* IDEAL release time of the first job (tick-aligned) */
    int64_t period_us = (int64_t)t->period_ms * 1000;
    while (S_run) {
        int64_t start = esp_timer_get_time();
        int64_t lat = start - release;                      /* start LATENCY: released -> started running */
        if (lat < 0) {
            lat = 0;
        }
        lab_burn(S_ipms * t->work_ms);                      /* the job: fixed amount of CPU work */
        int64_t end = esp_timer_get_time();
        int64_t resp = end - release;                       /* response TIME: released -> finished */
        if (resp < 0) {
            resp = 0;
        }
        t->jobs++;
        t->lat_sum_us += (uint64_t)lat;
        if ((uint32_t)lat > t->lat_max_us) t->lat_max_us = (uint32_t)lat;
        if ((uint32_t)resp > t->resp_max_us) t->resp_max_us = (uint32_t)resp;
        if (resp > period_us) {
            t->misses++;                                    /* finished after the next release: DEADLINE MISSED */
        }
        if (start - S_t0_us < SEG_WINDOW_US && S_nseg < SEG_MAX) {
            int k = S_nseg++;
            S_seg[k].lane = (uint8_t)idx;
            S_seg[k].start_us = (uint32_t)(start - S_t0_us);
            S_seg[k].end_us = (uint32_t)(end - S_t0_us);
        }
        self->progress = t->jobs;
        release += period_us;
        vTaskDelayUntil(&last, pdMS_TO_TICKS(t->period_ms));   /* sleep until the next period (BLOCKED, no busy wait) */
    }
    xEventGroupSetBits(S_done, 1u << idx);
}

static void sched_emit_gantt(const char *mode)
{
    char *js = heap_caps_malloc(6000, MALLOC_CAP_8BIT);
    if (!js) {
        return;
    }
    int n = snprintf(js, 6000, "{\"lab\":\"sched\",\"mode\":\"%s\",\"span\":%d,\"lanes\":[", mode, SEG_WINDOW_US / 1000);
    for (int i = 0; i < NT; i++) {
        n += snprintf(js + n, 6000 - (size_t)n, "%s{\"n\":\"%s\",\"p\":%d}", i ? "," : "", S[i].name, S[i].prio);
    }
    n += snprintf(js + n, 6000 - (size_t)n, "],\"segs\":[");
    for (int k = 0; k < S_nseg && n < 5700; k++) {
        n += snprintf(js + n, 6000 - (size_t)n, "%s[%d,%.1f,%.1f]", k ? "," : "", S_seg[k].lane,
                      S_seg[k].start_us / 1000.0, S_seg[k].end_us / 1000.0);
    }
    snprintf(js + n, 6000 - (size_t)n, "]}");
    lab_emit_json('G', js);
    heap_caps_free(js);
}

static bool sched_once(bool priority_mode, int seconds, uint32_t *h_avg_us, uint32_t *h_max_us)
{
    const int prio_tab[NT] = { 10, 8, 6 };
    const char *nm[NT] = { "H", "M", "L" };
    const uint32_t period[NT] = { 50, 100, 100 };
    const uint32_t work[NT] = { 15, 30, 50 };               /* CPU demand 30% + 30% + 50% = 110% of one core: OVERLOAD */
    memset(S, 0, sizeof(S));
    S_nseg = 0;
    S_done = xEventGroupCreate();
    for (int i = 0; i < NT; i++) {
        snprintf(S[i].name, sizeof(S[i].name), "%s", nm[i]);
        S[i].prio = priority_mode ? prio_tab[i] : 8;
        S[i].period_ms = period[i];
        S[i].work_ms = work[i];
    }
    S_ipms = lab_calibrate_iters_per_ms();
    vTaskDelay(1);                                          /* wake up right at a tick boundary ... */
    TickType_t anchor_tick = xTaskGetTickCount();
    int64_t anchor_us = esp_timer_get_time();               /* ... and remember tick <-> time, so release times are exact */
    S_start_tick = anchor_tick + 5;
    S_t0_us = anchor_us + 5 * (1000000 / configTICK_RATE_HZ);
    S_run = true;
    for (int i = 0; i < NT; i++) {
        char nmx[16], ar[4];
        snprintf(nmx, sizeof(nmx), "sched-%s", nm[i]);
        snprintf(ar, sizeof(ar), "%d", i);
        lab_spawn(nmx, sched_main, ar, S[i].prio, 3072, 1);   /* all pinned to core 1 so they compete for one CPU */
    }
    vTaskDelay(pdMS_TO_TICKS((uint32_t)seconds * 1000 + 100));
    S_run = false;
    bool ok = lab_wait_bits(S_done, 7, 2000);
    vEventGroupDelete(S_done);

    printf("  %-4s %4s %7s %6s %6s %12s %12s %13s %7s\n", "TASK", "PRIO", "PERIOD", "WORK", "JOBS", "AVG-LATENCY",
           "MAX-LATENCY", "MAX-RESPONSE", "MISSES");
    for (int i = 0; i < NT; i++) {
        uint32_t avg = S[i].jobs ? (uint32_t)(S[i].lat_sum_us / S[i].jobs) : 0;
        printf("  %-4s %4d %5ums %4ums %6u %10uus %10uus %11uus %7u\n", S[i].name, S[i].prio, (unsigned)S[i].period_ms,
               (unsigned)S[i].work_ms, (unsigned)S[i].jobs, (unsigned)avg, (unsigned)S[i].lat_max_us,
               (unsigned)S[i].resp_max_us, (unsigned)S[i].misses);
    }
    *h_avg_us = S[0].jobs ? (uint32_t)(S[0].lat_sum_us / S[0].jobs) : 0;
    *h_max_us = S[0].lat_max_us;
    sched_emit_gantt(priority_mode ? "priority" : "equal");
    return ok;
}

lab_result_t lab_sched(int seconds)
{
    if (!lab_begin()) {
        return lab_finish("sched", LAB_INFO, "busy");
    }
    if (seconds < 2) seconds = 2;
    if (seconds > 20) seconds = 20;
    uint32_t avg_p = 0, max_p = 0, avg_e = 0, max_e = 0;
    printf("LAB PRIORITY SCHEDULER: three periodic tasks on ONE core (core 1). Every PERIOD each releases a job that\n"
           "needs WORK of CPU time. H = important, M = medium, L = unimportant. Together they need 110%% of the CPU:\n"
           "the system is OVERLOADED on purpose, so somebody must lose. Scheduler tick = %d ms.\n\n",
           1000 / configTICK_RATE_HZ);
    printf("  MODE 1 - priorities H=10 > M=8 > L=6   (%d s)\n", seconds);
    bool ok1 = sched_once(true, seconds, &avg_p, &max_p);
    uint32_t h_miss_p = S[0].misses, m_miss_p = S[1].misses, l_miss_p = S[2].misses, h_resp_p = S[0].resp_max_us;
    printf("\n  MODE 2 - all three at the SAME priority 8 (round-robin time slices)   (%d s)\n", seconds);
    bool ok2 = sched_once(false, seconds, &avg_e, &max_e);
    uint32_t h_miss_e = S[0].misses, m_miss_e = S[1].misses, l_miss_e = S[2].misses, h_resp_e = S[0].resp_max_us;
    printf("\nWhy: RESPONSE = time from release until the job FINISHED; a MISS = response longer than the period.\n"
           "With priorities the scheduler always runs H first (it PREEMPTS L and M), so H keeps its deadline and the\n"
           "unimportant L absorbs the overload. With equal priorities the CPU is shared in round-robin time slices:\n"
           "every task is slowed down, including H.  (H max response: %u us with priorities vs %u us equal;\n"
           "H deadline misses %u vs %u; M misses %u vs %u; L misses %u vs %u.)\n"
           "START latency (release -> first run) of H: %u us with priorities vs %u us with equal priority.\n"
           "Timeline charts of both runs are shown in the desktop dashboard.\n",
           (unsigned)h_resp_p, (unsigned)h_resp_e, (unsigned)h_miss_p, (unsigned)h_miss_e, (unsigned)m_miss_p,
           (unsigned)m_miss_e, (unsigned)l_miss_p, (unsigned)l_miss_e, (unsigned)avg_p, (unsigned)avg_e);
    (void)max_p; (void)max_e;
    lab_end();
    if (!ok1 || !ok2) {
        return lab_finish("sched", LAB_FAIL, "tasks did not stop in time");
    }
    if (h_miss_p == 0 && h_resp_p <= h_resp_e) {
        return lab_finish("sched", LAB_PASS, "H deadline misses: %u with priorities vs %u equal; L absorbed the overload (%u misses); H max response %u vs %u us",
                          (unsigned)h_miss_p, (unsigned)h_miss_e, (unsigned)l_miss_p, (unsigned)h_resp_p, (unsigned)h_resp_e);
    }
    return lab_finish("sched", LAB_INFO, "inconclusive: H misses %u (prio) vs %u (equal), response %u vs %u us - run again",
                      (unsigned)h_miss_p, (unsigned)h_miss_e, (unsigned)h_resp_p, (unsigned)h_resp_e);
}

/* =============================================================== lab events */

static struct {
    volatile bool      stop;
    uint32_t           count;
    volatile uint32_t  fire_us, seq;
    TaskHandle_t       rx;
    uint32_t           ev_got, ev_sum, ev_max;
    uint32_t           po_got, po_sum, po_max, polls;
    EventGroupHandle_t done;
} E;

static void ev_generator(os_proc_t *self, const char *args)
{
    (void)args;
    for (uint32_t i = 1; i <= E.count; i++) {
        lab_sleep_ms(lab_rand(25, 45));
        E.fire_us = (uint32_t)esp_timer_get_time();         /* timestamp the event, then announce it */
        E.seq++;
        xTaskNotifyGive(E.rx);                               /* wake the event-driven receiver */
        self->progress = i;
    }
    lab_sleep_ms(80);
    E.stop = true;
    xTaskNotifyGive(E.rx);
    xEventGroupSetBits(E.done, 1);
}

static void ev_receiver(os_proc_t *self, const char *args)
{
    (void)args;
    E.rx = xTaskGetCurrentTaskHandle();
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);             /* BLOCKED: zero CPU until a notification arrives */
        if (E.stop) {
            break;
        }
        uint32_t lat = (uint32_t)esp_timer_get_time() - E.fire_us;
        E.ev_got++;
        E.ev_sum += lat;
        if (lat > E.ev_max) E.ev_max = lat;
        self->progress = E.ev_got;
    }
    xEventGroupSetBits(E.done, 2);
}

static void ev_poller(os_proc_t *self, const char *args)
{
    (void)args;
    uint32_t last_seq = 0;
    while (!E.stop) {
        vTaskDelay(1);                                       /* wake up every tick and LOOK whether something happened */
        E.polls++;
        if (E.seq != last_seq) {
            last_seq = E.seq;
            uint32_t lat = (uint32_t)esp_timer_get_time() - E.fire_us;
            E.po_got++;
            E.po_sum += lat;
            if (lat > E.po_max) E.po_max = lat;
            self->progress = E.po_got;
        }
    }
    xEventGroupSetBits(E.done, 4);
}

lab_result_t lab_events(int count)
{
    if (!lab_begin()) {
        return lab_finish("events", LAB_INFO, "busy");
    }
    if (count < 5) count = 5;
    if (count > 300) count = 300;
    memset((void *)&E, 0, sizeof(E));
    E.count = (uint32_t)count;
    E.done = xEventGroupCreate();
    printf("LAB EVENT-DRIVEN vs POLLING: a generator fires %d events (25-45 ms apart). Two receivers react:\n"
           "  receiver 1 sleeps on a TASK NOTIFICATION (event-driven)\n"
           "  receiver 2 wakes every %d ms tick and checks a flag (polling)\n\n", count, 1000 / configTICK_RATE_HZ);
    lab_spawn("ev-rx", ev_receiver, "", 7, 2560, 1);
    vTaskDelay(2);
    lab_spawn("ev-poll", ev_poller, "", 5, 2560, 1);
    lab_spawn("ev-gen", ev_generator, "", 6, 2560, 1);
    bool ok = lab_wait_bits(E.done, 7, 60000);
    uint32_t ev_avg = E.ev_got ? E.ev_sum / E.ev_got : 0;
    uint32_t po_avg = E.po_got ? E.po_sum / E.po_got : 0;
    printf("  event-driven : %u/%d events handled, avg response %u us, worst %u us, CPU wake-ups: %u\n", (unsigned)E.ev_got,
           count, (unsigned)ev_avg, (unsigned)E.ev_max, (unsigned)E.ev_got);
    printf("  polling      : %u/%d events handled, avg response %u us, worst %u us, CPU wake-ups: %u\n", (unsigned)E.po_got,
           count, (unsigned)po_avg, (unsigned)E.po_max, (unsigned)E.polls);
    printf("\nWhy: the event-driven task is BLOCKED (not in the ready list) until the event arrives, so it uses no CPU\n"
           "and reacts almost immediately. The polling task wakes %u times to find %d events: wasted wake-ups, and\n"
           "its response time depends on where inside the tick the event happened (up to one full tick).\n",
           (unsigned)E.polls, count);
    uint32_t eg = E.ev_got, pg = E.po_got;
    vEventGroupDelete(E.done);
    lab_end();
    if (!ok) {
        return lab_finish("events", LAB_FAIL, "timeout");
    }
    if (eg == (uint32_t)count && pg == (uint32_t)count && ev_avg < po_avg) {
        return lab_finish("events", LAB_PASS, "all %d events seen; event-driven avg %u us vs polling avg %u us", count,
                          (unsigned)ev_avg, (unsigned)po_avg);
    }
    return lab_finish("events", LAB_FAIL, "handled event-driven %u/polling %u of %d; avg %u vs %u us", (unsigned)eg,
                      (unsigned)pg, count, (unsigned)ev_avg, (unsigned)po_avg);
}
