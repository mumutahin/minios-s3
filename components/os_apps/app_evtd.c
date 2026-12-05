#include "os_evtd.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "os_app.h"
#include "os_ipc.h"
#include "os_proc.h"

static const char *TAG = "evtd";

#define BIT_A (1u << 0)
#define BIT_B (1u << 1)
#define BIT_C (1u << 2)

static EventGroupHandle_t s_eg;
static int                s_eg_ipc = -1;
static volatile int       s_pid = -1;
static volatile uint32_t  s_fire_us[3];
static evtd_stats_t       s_st;
static uint64_t           s_total_us[3];
static uint32_t           s_counter;

esp_err_t evtd_init(void)
{
    s_eg = xEventGroupCreate();
    if (!s_eg) {
        return ESP_ERR_NO_MEM;
    }
    s_eg_ipc = ipc_register("event_group", IPC_EVENTGROUP, s_eg);
    return ESP_OK;
}

esp_err_t evtd_fire(char which)
{
    int i;
    EventBits_t bit;
    switch (which) {
    case 'A': i = 0; bit = BIT_A; break;
    case 'B': i = 1; bit = BIT_B; break;
    case 'C': i = 2; bit = BIT_C; break;
    default:  return ESP_ERR_INVALID_ARG;
    }
    if (!s_eg) {
        return ESP_ERR_INVALID_STATE;
    }
    s_st.fired[i]++;
    if (xEventGroupGetBits(s_eg) & bit) {
        s_st.merged[i]++;                          /* the previous event was not handled yet: they merge */
    } else {
        s_fire_us[i] = (uint32_t)esp_timer_get_time();   /* timestamp of the event we will measure */
    }
    xEventGroupSetBits(s_eg, bit);
    return ESP_OK;
}

static uint32_t small_work(void)
{
    uint32_t acc = 0;
    for (uint32_t i = 1; i < 2000; i++) {
        acc += (i * i) % 7;
    }
    return acc;
}

static void evtd_main(os_proc_t *self, const char *args)
{
    (void)args;
    while (!os_proc_should_exit(self)) {
        /* BLOCK until any of the three bits is set (clear them on exit). 500 ms only so that we
         * can notice SIGTERM; while blocked the task uses no CPU. */
        EventBits_t got = xEventGroupWaitBits(s_eg, BIT_A | BIT_B | BIT_C, pdTRUE, pdFALSE, pdMS_TO_TICKS(500));
        uint32_t now = (uint32_t)esp_timer_get_time();
        for (int i = 0; i < 3; i++) {
            if (!(got & (1u << i))) {
                continue;
            }
            uint32_t resp = now - s_fire_us[i];
            s_st.handled[i]++;
            s_st.last_us[i] = resp;
            s_total_us[i] += resp;
            s_st.avg_us[i] = (uint32_t)(s_total_us[i] / s_st.handled[i]);
            if (resp > s_st.max_us[i]) {
                s_st.max_us[i] = resp;
            }
            switch (i) {
            case 0: s_counter++; break;                                      /* action A */
            case 1: ESP_LOGI(TAG, "event B handled (%u us after firing)", (unsigned)resp); break;  /* action B */
            case 2: s_counter += small_work() & 1; break;                    /* action C */
            }
            self->progress++;
        }
    }
}

static bool evtd_running(void)
{
    os_proc_t *p = s_pid > 0 ? os_proc_by_pid(s_pid) : NULL;
    return p && (p->state == PROC_RUNNING || p->state == PROC_STOPPED);
}

static esp_err_t evtd_start(void)
{
    if (evtd_running()) {
        return ESP_OK;
    }
    s_pid = os_proc_spawn("evtd", evtd_main, "", 5, 3072, -1, false);
    return s_pid > 0 ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t evtd_stop(void)
{
    os_proc_signal(s_pid, OS_SIGTERM);
    for (int i = 0; i < 60 && evtd_running(); i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    return evtd_running() ? ESP_ERR_TIMEOUT : ESP_OK;
}

void evtd_get_stats(evtd_stats_t *o)
{
    *o = s_st;
    o->daemon_alive = evtd_running();
}

void evtd_print_stats(void)
{
    evtd_stats_t s;
    evtd_get_stats(&s);
    printf("evtd daemon: %s\n", s.daemon_alive ? "running (blocked on the event group until an event arrives)"
                                               : "NOT running (events wait; start it with: app start evtd)");
    printf("%-6s %7s %8s %7s %12s %12s %12s\n", "EVENT", "FIRED", "HANDLED", "MERGED", "LAST(us)", "AVG(us)", "MAX(us)");
    const char names[3] = { 'A', 'B', 'C' };
    for (int i = 0; i < 3; i++) {
        printf("%-6c %7u %8u %7u %12u %12u %12u\n", names[i], (unsigned)s.fired[i], (unsigned)s.handled[i],
               (unsigned)s.merged[i], (unsigned)s.last_us[i], (unsigned)s.avg_us[i], (unsigned)s.max_us[i]);
    }
    printf("(response time = from `event fire` to the first line of the handler)\n");
}

os_app_t g_app_evtd = {
    .name = "evtd",
    .desc = "event daemon: waits on an event group, handles events A/B/C",
    .init = evtd_init,
    .start = evtd_start,
    .stop = evtd_stop,
    .running = evtd_running,
    .autostart = true,
};
