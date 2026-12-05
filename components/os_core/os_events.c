#include "os_events.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "os_proc.h"
#include "os_wdt.h"

#define QUEUE_LEN 16
#define MAX_SUBS  16

static const char *TAG = "events";

typedef struct {
    uint16_t      id;
    os_event_cb_t cb;
    void         *ctx;
} sub_t;

static QueueHandle_t     s_queue;
static SemaphoreHandle_t s_lock;
static TaskHandle_t      s_task;
static sub_t             s_subs[MAX_SUBS];
static size_t            s_nsubs;
static volatile uint32_t s_published, s_dropped, s_dispatched;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void dispatch(const os_event_t *ev)
{
    sub_t local[MAX_SUBS];
    size_t n;

    /* Copy the table so callbacks may subscribe without deadlocking. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    n = s_nsubs;
    memcpy(local, s_subs, n * sizeof(sub_t));
    xSemaphoreGive(s_lock);

    for (size_t i = 0; i < n; i++) {
        if (local[i].id == OS_EVT_ANY || local[i].id == ev->id) {
            local[i].cb(ev, local[i].ctx);
        }
    }
    s_dispatched++;
}

static void events_task(void *arg)
{
    (void)arg;
    os_wdt_subscribe_self();
    os_proc_t *me = os_proc_adopt_self("os_evt", 5, 3072, -1);
    os_event_t ev;
    for (;;) {
        if (xQueueReceive(s_queue, &ev, pdMS_TO_TICKS(1000)) == pdTRUE) {
            dispatch(&ev);
            if (me) {
                me->progress++;       /* progress = number of events dispatched */
            }
        }
        os_wdt_feed(); /* bounded wait above guarantees we get here at least once a second */
    }
}

esp_err_t os_events_start(void)
{
    if (s_task) {
        return ESP_OK;
    }
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(os_event_t));
    s_lock  = xSemaphoreCreateMutex();
    if (!s_queue || !s_lock) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(events_task, "os_evt", 3072, NULL, 5, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "event bus v%d up (queue=%d, max subscribers=%d)", OS_EVENTS_VERSION, QUEUE_LEN, MAX_SUBS);
    return ESP_OK;
}

esp_err_t os_events_subscribe(uint16_t id, os_event_cb_t cb, void *ctx)
{
    if (!cb || !s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_OK;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_nsubs >= MAX_SUBS) {
        err = ESP_ERR_NO_MEM;
    } else {
        s_subs[s_nsubs++] = (sub_t){ .id = id, .cb = cb, .ctx = ctx };
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t os_events_publish(uint16_t id, uint32_t a, uint32_t b)
{
    if (!s_queue) {
        return ESP_ERR_INVALID_STATE;
    }
    os_event_t ev = { .id = id, .a = a, .b = b, .ts_ms = now_ms() };
    if (xQueueSend(s_queue, &ev, 0) != pdTRUE) {
        s_dropped++;
        return ESP_ERR_NO_MEM;
    }
    s_published++;
    return ESP_OK;
}

esp_err_t os_events_publish_from_isr(uint16_t id, uint32_t a, uint32_t b)
{
    if (!s_queue) {
        return ESP_ERR_INVALID_STATE;
    }
    os_event_t ev = { .id = id, .a = a, .b = b, .ts_ms = now_ms() };
    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(s_queue, &ev, &woken) != pdTRUE) {
        s_dropped++;
        return ESP_ERR_NO_MEM;
    }
    s_published++;
    if (woken) {
        portYIELD_FROM_ISR();
    }
    return ESP_OK;
}

void os_events_get_stats(os_events_stats_t *out)
{
    if (!out) {
        return;
    }
    out->published   = s_published;
    out->dropped     = s_dropped;
    out->dispatched  = s_dispatched;
    out->subscribers = (uint32_t)s_nsubs;
}

const char *os_event_name(uint16_t id)
{
    switch (id) {
    case OS_EVT_ANY:              return "ANY";
    case OS_EVT_BOOT_COMPLETE:    return "BOOT_COMPLETE";
    case OS_EVT_SERVICE_STATE:    return "SERVICE_STATE";
    case OS_EVT_APP_STATE:        return "APP_STATE";
    case OS_EVT_SETTINGS_CHANGED: return "SETTINGS_CHANGED";
    case OS_EVT_HEALTH_TICK:      return "HEALTH_TICK";
    case OS_EVT_LOW_MEMORY:       return "LOW_MEMORY";
    case OS_EVT_SAFE_MODE:        return "SAFE_MODE";
    case OS_EVT_SYSTEM_STABLE:    return "SYSTEM_STABLE";
    case OS_EVT_TASK_STALL:       return "TASK_STALL";
    case OS_EVT_TASK_RECOVERED:   return "TASK_RECOVERED";
    case OS_EVT_PROC_STATE:       return "PROC_STATE";
    case OS_EVT_STACK_WARN:       return "STACK_WARN";
    default:                      return id >= OS_EVT_USER_BASE ? "USER" : "?";
    }
}
