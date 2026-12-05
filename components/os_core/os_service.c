#include "os_service.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "os_events.h"

static const char *TAG = "svc";

static os_service_t *s_svcs[OS_SERVICE_MAX];
static int           s_count;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void set_state(os_service_t *s, os_svc_state_t st)
{
    s->state = st;
    os_events_publish(OS_EVT_SERVICE_STATE, (uint32_t)os_service_index(s), (uint32_t)st);
}

const char *os_svc_state_name(os_svc_state_t s)
{
    switch (s) {
    case OS_SVC_STOPPED:  return "stopped";
    case OS_SVC_STARTING: return "starting";
    case OS_SVC_RUNNING:  return "running";
    case OS_SVC_FAILED:   return "FAILED";
    }
    return "?";
}

esp_err_t os_service_register(os_service_t *svc)
{
    if (!svc || !svc->name || !svc->start) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_count >= OS_SERVICE_MAX) {
        return ESP_ERR_NO_MEM;
    }
    if (os_service_find(svc->name)) {
        return ESP_ERR_INVALID_STATE; /* duplicate name */
    }
    svc->state = OS_SVC_STOPPED;
    s_svcs[s_count++] = svc;
    return ESP_OK;
}

os_service_t *os_service_find(const char *name)
{
    for (int i = 0; i < s_count; i++) {
        if (strcmp(s_svcs[i]->name, name) == 0) {
            return s_svcs[i];
        }
    }
    return NULL;
}

int os_service_count(void)              { return s_count; }
os_service_t *os_service_at(int index)  { return (index >= 0 && index < s_count) ? s_svcs[index] : NULL; }

int os_service_index(const os_service_t *svc)
{
    for (int i = 0; i < s_count; i++) {
        if (s_svcs[i] == svc) {
            return i;
        }
    }
    return -1;
}

int os_service_start_all(void)
{
    int failed = 0;
    for (int i = 0; i < s_count; i++) {
        os_service_t *s = s_svcs[i];
        s->state = OS_SVC_STARTING;

        /* dependency gate */
        bool deps_ok = true;
        for (int d = 0; d < 4 && s->deps[d]; d++) {
            os_service_t *dep = os_service_find(s->deps[d]);
            if (!dep || dep->state != OS_SVC_RUNNING) {
                ESP_LOGE(TAG, "%s: dependency '%s' is not running", s->name, s->deps[d]);
                deps_ok = false;
                break;
            }
        }
        if (!deps_ok) {
            s->last_err = ESP_ERR_INVALID_STATE;
            set_state(s, OS_SVC_FAILED);
            failed++;
            continue;
        }

        uint32_t t0 = now_ms();
        esp_err_t err = s->start();
        s->start_ms = now_ms() - t0;
        s->started_at_ms = now_ms();
        s->last_err = err;
        if (err == ESP_OK) {
            set_state(s, OS_SVC_RUNNING);
            ESP_LOGI(TAG, "%-10s running (%u ms)", s->name, (unsigned)s->start_ms);
        } else {
            set_state(s, OS_SVC_FAILED);
            ESP_LOGE(TAG, "%-10s FAILED: %s", s->name, esp_err_to_name(err));
            failed++;
        }
    }
    return failed;
}

esp_err_t os_service_stop(const char *name)
{
    os_service_t *s = os_service_find(name);
    if (!s) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!s->stop) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err = s->stop();
    if (err == ESP_OK) {
        set_state(s, OS_SVC_STOPPED);
    }
    return err;
}

int os_service_health_pass(void)
{
    int bad_essential = 0;
    for (int i = 0; i < s_count; i++) {
        os_service_t *s = s_svcs[i];
        bool healthy;
        if (s->state == OS_SVC_FAILED) {
            healthy = false;
        } else if (s->state != OS_SVC_RUNNING) {
            continue;
        } else {
            healthy = !s->health || s->health() == ESP_OK;
        }
        if (!healthy) {
            s->health_fails++;
            if (s->essential) {
                bad_essential++;
            }
        }
    }
    return bad_essential;
}
