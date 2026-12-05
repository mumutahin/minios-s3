#include "os_liveness.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_events.h"
#include "os_proc.h"
#include "os_wdt.h"

static const char *TAG = "liveness";

typedef struct {
    bool     used;
    char     name[16];
    uint32_t timeout_ms;
    volatile uint32_t last_ms;
    volatile bool stalled;
    volatile bool inject;
    uint32_t stalls, recoveries;
    int      pid;
    uint32_t inject_ms, detect_ms, recover_ms;
    live_cb_t on_stall;
    void    *ctx;
} live_t;

static live_t s_live[LIVE_MAX];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_task;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

int live_find(const char *name)
{
    for (int i = 0; i < LIVE_MAX; i++) {
        if (s_live[i].used && strcmp(s_live[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

int live_register(const char *name, uint32_t timeout_ms, live_cb_t on_stall, void *ctx)
{
    int id = live_find(name);                       /* a restarted task re-uses its old entry */
    portENTER_CRITICAL(&s_mux);
    if (id < 0) {
        for (int i = 0; i < LIVE_MAX; i++) {
            if (!s_live[i].used) {
                memset(&s_live[i], 0, sizeof(s_live[i]));
                snprintf(s_live[i].name, sizeof(s_live[i].name), "%s", name);
                s_live[i].used = true;
                id = i;
                break;
            }
        }
    }
    if (id >= 0) {
        s_live[id].timeout_ms = timeout_ms;
        s_live[id].on_stall = on_stall;
        s_live[id].ctx = ctx;
        s_live[id].last_ms = now_ms();
        s_live[id].inject = false;
    }
    portEXIT_CRITICAL(&s_mux);
    return id;
}

void live_unregister(int id)
{
    if (id >= 0 && id < LIVE_MAX) {
        s_live[id].used = false;
    }
}

void live_beat(int id)
{
    if (id < 0 || id >= LIVE_MAX || !s_live[id].used) {
        return;
    }
    s_live[id].last_ms = now_ms();
    if (s_live[id].stalled) {                       /* heartbeats are back => recovered */
        s_live[id].stalled = false;
        s_live[id].recoveries++;
        s_live[id].recover_ms = now_ms();
        ESP_LOGI(TAG, "'%s' is alive again (recovered)", s_live[id].name);
        os_events_publish(OS_EVT_TASK_RECOVERED, (uint32_t)id, 0);
    }
}

void live_set_pid(int id, int pid)
{
    if (id >= 0 && id < LIVE_MAX) {
        s_live[id].pid = pid;
    }
}

bool live_inject_stall(const char *name)
{
    int id = live_find(name);
    if (id < 0) {
        return false;
    }
    s_live[id].inject_ms = now_ms();
    s_live[id].detect_ms = 0;
    s_live[id].recover_ms = 0;
    s_live[id].inject = true;
    return true;
}

bool live_should_stall(int id)
{
    if (id >= 0 && id < LIVE_MAX && s_live[id].inject) {
        s_live[id].inject = false;
        return true;
    }
    return false;
}

bool live_get(int id, live_info_t *out)
{
    if (id < 0 || id >= LIVE_MAX || !s_live[id].used) {
        return false;
    }
    live_t *l = &s_live[id];
    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "%s", l->name);
    out->timeout_ms = l->timeout_ms;
    { int32_t a = (int32_t)(now_ms() - l->last_ms); out->age_ms = a < 0 ? 0 : (uint32_t)a; }
    out->stalled = l->stalled;
    out->stalls = l->stalls;
    out->recoveries = l->recoveries;
    out->pid = l->pid;
    out->inject_ms = l->inject_ms;
    out->detect_ms = l->detect_ms;
    out->recover_ms = l->recover_ms;
    return true;
}

const char *live_restart_policy(void)
{
    return "stalled task is killed and started again";
}

void live_print(void)
{
    printf("%-3s %-12s %6s %9s %9s %7s %9s %s\n", "ID", "NAME", "PID", "TIMEOUT", "LAST-BEAT", "STALLS",
           "RECOVERED", "STATE");
    int n = 0;
    for (int i = 0; i < LIVE_MAX; i++) {
        live_info_t li;
        if (live_get(i, &li)) {
            printf("%-3d %-12s %6d %7ums %7ums %7u %9u %s\n", i, li.name, li.pid, (unsigned)li.timeout_ms,
                   (unsigned)li.age_ms, (unsigned)li.stalls, (unsigned)li.recoveries,
                   li.stalled ? "STALLED" : "ok");
            n++;
        }
    }
    if (!n) {
        printf("(nothing registered: start monitored workers with `lab watchdog` or `run beater <name>`)\n");
    }
}

static void monitor_task(void *arg)
{
    (void)arg;
    os_wdt_subscribe_self();
    os_proc_t *me = os_proc_adopt_self("os_live", 6, 3072, -1);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        os_wdt_feed();
        if (me) {
            me->progress++;
        }
        uint32_t t = now_ms();
        for (int i = 0; i < LIVE_MAX; i++) {
            live_t *l = &s_live[i];
            if (!l->used || l->stalled) {
                continue;
            }
            /* SIGNED arithmetic on purpose: a heartbeat may arrive just AFTER `t` was read, which would make
             * (t - last) "negative". With unsigned numbers that wraps to a huge value = a false stall. */
            int32_t age = (int32_t)(t - l->last_ms);
            if (age < 0) {
                age = 0;
            }
            if ((uint32_t)age > l->timeout_ms) {
                l->stalled = true;
                l->stalls++;
                l->detect_ms = t;
                ESP_LOGW(TAG, "STALL detected: '%s' silent for %d ms (limit %u ms)", l->name, (int)age,
                         (unsigned)l->timeout_ms);
                os_events_publish(OS_EVT_TASK_STALL, (uint32_t)i, (uint32_t)age);
                if (l->on_stall) {
                    l->on_stall(i, l->ctx);          /* recovery action, e.g. restart the task */
                }
            }
        }
    }
}

esp_err_t os_live_start(void)
{
    if (s_task) {
        return ESP_OK;
    }
    return xTaskCreate(monitor_task, "os_live", 3072, NULL, 6, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
