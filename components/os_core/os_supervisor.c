#include "os_supervisor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os_diag.h"
#include "os_events.h"
#include "os_ota.h"
#include "os_proc.h"
#include "os_safemode.h"
#include "os_service.h"
#include "os_settings.h"
#include "os_wdt.h"

static const char *TAG = "supervisor";

static volatile uint32_t s_healthy_s;
static volatile bool     s_stable;
static volatile int64_t  s_last_beat_us;
static TaskHandle_t      s_task;
static volatile int      s_ovr_heap_kb = -1;
static volatile int      s_ovr_stack_b = -1;
static volatile uint32_t s_warnings;

#define WARNED_MAX 16
static char s_warned[WARNED_MAX][16];

bool     os_supervisor_is_stable(void)        { return s_stable; }
uint32_t os_supervisor_healthy_seconds(void)  { return s_healthy_s; }
uint32_t os_supervisor_warning_count(void)    { return s_warnings; }

void os_supervisor_set_override(int heap_kb, int stack_bytes)
{
    s_ovr_heap_kb = heap_kb;
    s_ovr_stack_b = stack_bytes;
}

esp_err_t os_supervisor_health(void)
{
    /* Healthy if our own loop ran within the last 5 seconds. */
    return (esp_timer_get_time() - s_last_beat_us) < 5000000 ? ESP_OK : ESP_FAIL;
}

static bool already_warned(const char *name)
{
    for (int i = 0; i < WARNED_MAX; i++) {
        if (strncmp(s_warned[i], name, 15) == 0 && s_warned[i][0]) {
            return true;
        }
    }
    return false;
}

static void remember_warned(const char *name)
{
    for (int i = 0; i < WARNED_MAX; i++) {
        if (!s_warned[i][0]) {
            snprintf(s_warned[i], sizeof(s_warned[i]), "%s", name);
            return;
        }
    }
}

/* Measure, and (if `announce`) log + publish an event for conditions seen for the first time. */
static os_mem_report_t scan(bool announce)
{
    os_mem_report_t r;
    memset(&r, 0, sizeof(r));
    r.heap_limit_kb = s_ovr_heap_kb >= 0 ? s_ovr_heap_kb : (int)os_settings_get_int("lowmem_kb");
    r.stack_limit_b = s_ovr_stack_b >= 0 ? s_ovr_stack_b : (int)os_settings_get_int("stack_warn_b");
    r.heap_free_kb = os_diag_free_internal_kb();
    r.heap_low = r.heap_free_kb < (uint32_t)r.heap_limit_kb;
    r.worst_free = 0xFFFFFFFFu;

    /* The table is big: keep it on the heap, never on this small task stack. */
    os_cpu_row_t *rows = malloc(48 * sizeof(os_cpu_row_t));
    if (!rows) {
        return r;
    }
    int n = os_diag_cpu_rows(rows, 48, NULL);
    for (int i = 0; i < n; i++) {
        if (rows[i].stack_free < r.worst_free) {
            r.worst_free = rows[i].stack_free;
            snprintf(r.worst_task, sizeof(r.worst_task), "%s", rows[i].name);
        }
        if (rows[i].stack_free < (uint32_t)r.stack_limit_b) {
            r.stack_low++;
            if (announce && !already_warned(rows[i].name)) {
                remember_warned(rows[i].name);
                s_warnings++;
                ESP_LOGW(TAG, "LOW STACK: task '%s' has only %u bytes free (limit %d)", rows[i].name,
                         (unsigned)rows[i].stack_free, r.stack_limit_b);
                os_events_publish(OS_EVT_STACK_WARN, rows[i].stack_free, 0);
            }
        }
    }
    free(rows);
    if (n == 0) {
        r.worst_free = 0;
    }
    return r;
}

os_mem_report_t os_supervisor_check_now(void)
{
    return scan(false);
}

static void supervisor_task(void *arg)
{
    (void)arg;
    os_wdt_subscribe_self();
    os_proc_t *me = os_proc_adopt_self("os_super", 4, 4096, -1);
    uint32_t tick = 0;
    int64_t last_lowmem_warn_us = -60000000;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        tick++;
        s_last_beat_us = esp_timer_get_time();
        os_wdt_feed();
        os_diag_cpu_update();
        if (me) {
            me->progress++;
        }

        if (tick % 2 == 0) {
            int bad = os_service_health_pass();
            if (bad) {
                if (s_healthy_s) {
                    ESP_LOGW(TAG, "%d essential service(s) unhealthy - stability timer reset", bad);
                }
                s_healthy_s = 0;
            } else {
                s_healthy_s += 2;
            }
        }

        if (tick % 5 == 0) {
            os_mem_report_t r = scan(true);
            if (r.heap_low && (esp_timer_get_time() - last_lowmem_warn_us) > 30000000) {
                last_lowmem_warn_us = esp_timer_get_time();
                s_warnings++;
                ESP_LOGW(TAG, "LOW internal memory: %u KB free (limit %d KB)", (unsigned)r.heap_free_kb,
                         r.heap_limit_kb);
                os_events_publish(OS_EVT_LOW_MEMORY, r.heap_free_kb, (uint32_t)r.heap_limit_kb);
            }
        }

        if (!s_stable && s_healthy_s >= CONFIG_OS_STABLE_SECONDS) {
            s_stable = true;
            os_safemode_mark_stable();
            os_ota_confirm();
            ESP_LOGI(TAG, "boot proven stable after %u s of continuous health", (unsigned)s_healthy_s);
            os_events_publish(OS_EVT_SYSTEM_STABLE, s_healthy_s, 0);
        }

        if (!s_stable && os_ota_pending() && os_diag_uptime_s() > 4u * CONFIG_OS_STABLE_SECONDS) {
            ESP_LOGE(TAG, "pending OTA image never became healthy - rolling back");
            os_ota_rollback();
        }
    }
}

esp_err_t os_supervisor_start(void)
{
    s_last_beat_us = esp_timer_get_time();
    return xTaskCreate(supervisor_task, "os_super", 4096, NULL, 4, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
