/*
 * sysmon - periodic health sampler daemon.
 * Publishes OS_EVT_HEALTH_TICK (free / min-ever-free internal KB) every `mon_period_s` seconds.
 * Reference for how to write a daemon: it is a process that sleeps with os_proc_sleep() (so it
 * wakes at once when it receives SIGTERM) and increments `progress` every loop.
 */
#include "os_app.h"

#include "esp_log.h"
#include "os_diag.h"
#include "os_proc.h"
#include "os_settings.h"

static const char *TAG = "sysmon";
static volatile int s_pid = -1;

static void sysmon_main(os_proc_t *self, const char *args)
{
    (void)args;
    uint32_t elapsed_ms = 0;
    while (!os_proc_sleep(self, 250)) {
        elapsed_ms += 250;
        self->progress++;
        uint32_t period_ms = (uint32_t)os_settings_get_int("mon_period_s") * 1000u;
        if (elapsed_ms >= period_ms) {
            elapsed_ms = 0;
            os_events_publish(OS_EVT_HEALTH_TICK, os_diag_free_internal_kb(), os_diag_min_free_internal_kb());
        }
    }
}

static bool sysmon_running(void)
{
    os_proc_t *p = s_pid > 0 ? os_proc_by_pid(s_pid) : NULL;
    return p && (p->state == PROC_RUNNING || p->state == PROC_STOPPED);
}

static esp_err_t sysmon_start(void)
{
    s_pid = os_proc_spawn("sysmon", sysmon_main, "", 3, 3072, -1, false);
    if (s_pid < 0) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "started (pid %d)", s_pid);
    return ESP_OK;
}

static esp_err_t sysmon_stop(void)
{
    os_proc_signal(s_pid, OS_SIGTERM);
    for (int i = 0; i < 40 && sysmon_running(); i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    return sysmon_running() ? ESP_ERR_TIMEOUT : ESP_OK;
}

os_app_t g_app_sysmon = {
    .name = "sysmon",
    .desc = "publishes HEALTH_TICK (free/min-free internal RAM)",
    .start = sysmon_start,
    .stop = sysmon_stop,
    .running = sysmon_running,
    .autostart = true,
};
