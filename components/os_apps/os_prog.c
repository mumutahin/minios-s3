/*
 * os_prog.c - the runnable programs. Each one is written to show ONE operating-system idea.
 * Rules every program follows: sleep with os_proc_sleep() (never a busy-wait loop), leave when
 * os_proc_should_exit() says so (SIGTERM), and bump self->progress so `ps` shows it is alive.
 */
#include "os_prog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "os_fs.h"
#include "os_liveness.h"

static const char *TAG = "prog";

static int arg_int(const char *s, int def, int lo, int hi)
{
    int v = (s && *s) ? atoi(s) : def;
    return v < lo ? lo : (v > hi ? hi : v);
}

/* heartbeat [seconds]  - the classic "I am alive" process (assigned theme: Mini Task Manager). */
static void prog_heartbeat(os_proc_t *self, const char *args)
{
    uint32_t period = (uint32_t)arg_int(args, 5, 1, 60);
    while (!os_proc_sleep(self, period * 1000)) {
        self->progress++;
        ESP_LOGI("heartbeat", "pid %d beat #%u", self->pid, (unsigned)self->progress);
    }
}

/* counter  - increments a number ten times a second; watch it grow in `ps` (independent progress). */
static void prog_counter(os_proc_t *self, const char *args)
{
    (void)args;
    while (!os_proc_sleep(self, 100)) {
        self->progress++;
    }
}

/* spinner [duty%]  - uses CPU for duty% of every 100 ms. Shows up in `top`; try `renice`.
 * It really does a busy loop: that IS the workload being simulated. It always sleeps the rest of
 * each period, and it runs below the kernel daemons, so it can never starve the system. */
static void prog_spinner(os_proc_t *self, const char *args)
{
    int duty = arg_int(args, 50, 1, 80);
    while (!os_proc_should_exit(self)) {
        int64_t t0 = esp_timer_get_time();
        while (esp_timer_get_time() - t0 < (int64_t)duty * 1000) {
            /* burning CPU on purpose */
        }
        self->progress++;
        if (os_proc_sleep(self, (uint32_t)(100 - duty))) {
            break;
        }
    }
}

/* memhog <KB> [psram]  - allocates memory and holds it until killed (assigned theme: Memory Monitor). */
static void prog_memhog(os_proc_t *self, const char *args)
{
    int kb = atoi(args && *args ? args : "64");
    bool psram = args && strstr(args, "psram");
    if (kb < 1) {
        kb = 1;
    }
    uint32_t caps = (psram ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL) | MALLOC_CAP_8BIT;
    size_t bytes = (size_t)kb * 1024;
    size_t free_now = heap_caps_get_free_size(caps);
    size_t keep_free = psram ? 256 * 1024 : 40 * 1024;      /* safety margin: never exhaust the heap */
    if (free_now < bytes + keep_free) {
        ESP_LOGW(TAG, "memhog: refusing %d KB (only %u KB free, margin %u KB)", kb, (unsigned)(free_now / 1024),
                 (unsigned)(keep_free / 1024));
        return;
    }
    uint8_t *blk = heap_caps_malloc(bytes, caps);
    if (!blk) {
        ESP_LOGW(TAG, "memhog: allocation failed");
        return;
    }
    memset(blk, 0xA5, bytes);
    self->progress = (uint32_t)kb;                            /* progress column = KB held */
    while (!os_proc_sleep(self, 500)) {
    }
    heap_caps_free(blk);
}

/* beater <name>  - a worker watched by the software watchdog (assigned theme: Watchdog OS). */
static void beater_on_stall(int id, void *ctx)
{
    (void)ctx;
    live_info_t li;
    if (live_get(id, &li) && li.pid > 0) {
        ESP_LOGW(TAG, "recovery: restarting stalled '%s' (pid %d)", li.name, li.pid);
        os_proc_restart(li.pid);
    }
}

static void prog_beater(os_proc_t *self, const char *args)
{
    const char *name = (args && *args) ? args : "beater";
    int id = live_register(name, 1000, beater_on_stall, NULL);
    if (id < 0) {
        ESP_LOGW(TAG, "beater: watchdog table full");
        return;
    }
    live_set_pid(id, self->pid);
    while (!os_proc_should_exit(self)) {
        if (live_should_stall(id)) {
            /* SIMULATED FAULT: the task hangs forever and stops sending heartbeats. It holds no
             * locks and uses no CPU, so deleting it later is safe. */
            ESP_LOGW(TAG, "'%s' simulating a stall (it will stop sending heartbeats)", name);
            vTaskSuspend(NULL);
        }
        live_beat(id);
        self->progress++;
        if (os_proc_sleep(self, 200)) {
            break;
        }
    }
    live_unregister(id);
}

/* stackuse <bytes>  - uses a controlled amount of stack, for the stack-monitor demos. */
static void burn_stack(int depth)
{
    volatile uint8_t frame[256];
    memset((void *)frame, depth, sizeof(frame));
    if (depth > 0) {
        burn_stack(depth - 1);
    }
    frame[0] = (uint8_t)(frame[1] + 1);          /* work after the call: prevents tail-call optimisation */
}

static void prog_stackuse(os_proc_t *self, const char *args)
{
    int want = arg_int(args, 1000, 256, 8000);
    int room = (int)self->stack_bytes - 1536;     /* always leave a safe margin: NO overflow, ever */
    if (want > room) {
        want = room;
    }
    int depth = want / 272;
    if (depth < 1) {
        depth = 1;
    }
    burn_stack(depth);
    self->progress = (uint32_t)(depth * 272);     /* progress column = bytes of stack we used */
    while (!os_proc_sleep(self, 500)) {
    }
}

static const os_prog_t s_progs[] = {
    { "heartbeat", "logs a heartbeat line every N seconds (default 5)", "run heartbeat [seconds]", prog_heartbeat, 2, 3072, -1 },
    { "counter",   "counts up 10x per second: watch PROGRESS in ps", "run counter", prog_counter, 2, 2560, -1 },
    { "spinner",   "uses CPU for duty% of each 100 ms (1..80, default 50)", "run spinner [duty]", prog_spinner, 2, 2560, -1 },
    { "memhog",    "allocates and holds N KB until killed (add 'psram' for PSRAM)", "run memhog <KB> [psram]", prog_memhog, 2, 3072, -1 },
    { "beater",    "worker with heartbeats watched by the software watchdog", "run beater <name>", prog_beater, 3, 3072, -1 },
    { "stackuse",  "uses a controlled amount of stack (bytes), then idles", "run stackuse <bytes>", prog_stackuse, 2, 4096, -1 },
};
#define NPROGS (int)(sizeof(s_progs) / sizeof(s_progs[0]))

int              os_prog_count(void)       { return NPROGS; }
const os_prog_t *os_prog_at(int i)         { return (i >= 0 && i < NPROGS) ? &s_progs[i] : NULL; }

const os_prog_t *os_prog_find(const char *name)
{
    for (int i = 0; i < NPROGS; i++) {
        if (strcmp(s_progs[i].name, name) == 0) {
            return &s_progs[i];
        }
    }
    return NULL;
}

int os_prog_run(const char *name, const char *args, uint32_t stack_override)
{
    const os_prog_t *p = os_prog_find(name);
    if (!p) {
        return -100;
    }
    return os_proc_spawn(p->name, p->fn, args, p->prio, stack_override ? stack_override : p->stack, p->core, false);
}

static int         bin_count(void)      { return NPROGS; }
static const char *bin_name(int i)      { return s_progs[i].name; }
static const char *bin_desc(int i)      { return s_progs[i].desc; }
static const fs_bin_provider_t s_bin = { bin_count, bin_name, bin_desc };

void os_prog_init(void)
{
    fs_set_bin_provider(&s_bin);
}
