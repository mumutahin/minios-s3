/*
 * ticker - the minimal TEMPLATE daemon: reads a setting, publishes a user event, reacts to
 * settings changes. Copy this file to start your own daemon.
 *
 *   OS_EVT_USER_BASE + 0  =  TICKER_EVT_TICK   (a = tick counter)
 */
#include "os_app.h"

#include "esp_log.h"
#include "os_proc.h"
#include "os_settings.h"

#define TICKER_EVT_TICK (OS_EVT_USER_BASE + 0)

static const char *TAG = "ticker";
static volatile int s_pid = -1;

static void on_settings(const os_event_t *ev, void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "a setting changed (table index %u)", (unsigned)ev->a);
}

static esp_err_t ticker_init(void)
{
    return os_events_subscribe(OS_EVT_SETTINGS_CHANGED, on_settings, NULL);
}

static void ticker_main(os_proc_t *self, const char *args)
{
    (void)args;
    uint32_t waited = 0;
    while (!os_proc_sleep(self, 100)) {
        waited += 100;
        if (waited >= (uint32_t)os_settings_get_int("tick_ms")) {
            waited = 0;
            self->progress++;
            os_events_publish(TICKER_EVT_TICK, self->progress, 0);
        }
    }
}

static bool ticker_running(void)
{
    os_proc_t *p = s_pid > 0 ? os_proc_by_pid(s_pid) : NULL;
    return p && (p->state == PROC_RUNNING || p->state == PROC_STOPPED);
}

static esp_err_t ticker_start(void)
{
    s_pid = os_proc_spawn("ticker", ticker_main, "", 2, 2560, -1, false);
    return s_pid > 0 ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t ticker_stop(void)
{
    os_proc_signal(s_pid, OS_SIGTERM);
    for (int i = 0; i < 40 && ticker_running(); i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    return ticker_running() ? ESP_ERR_TIMEOUT : ESP_OK;
}

os_app_t g_app_ticker = {
    .name = "ticker",
    .desc = "template daemon: publishes a USER event every tick_ms",
    .init = ticker_init,
    .start = ticker_start,
    .stop = ticker_stop,
    .running = ticker_running,
    .autostart = true,
};
