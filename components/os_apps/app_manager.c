#include "os_app.h"

#include <string.h>

#include "esp_log.h"
#include "os_jobs.h"
#include "os_prog.h"

static const char *TAG = "apps";
static os_app_t *s_apps[OS_APP_MAX];
static int       s_count;

const char *os_app_state_name(os_app_state_t s)
{
    switch (s) {
    case OS_APP_STOPPED: return "stopped";
    case OS_APP_RUNNING: return "running";
    case OS_APP_FAILED:  return "FAILED";
    }
    return "?";
}

os_app_state_t os_app_current_state(const os_app_t *a)
{
    if (a->running && a->running()) {
        return OS_APP_RUNNING;
    }
    return a->failed ? OS_APP_FAILED : OS_APP_STOPPED;
}

static int index_of(const os_app_t *a)
{
    for (int i = 0; i < s_count; i++) {
        if (s_apps[i] == a) {
            return i;
        }
    }
    return -1;
}

static os_app_t *find(const char *name)
{
    for (int i = 0; i < s_count; i++) {
        if (strcmp(s_apps[i]->name, name) == 0) {
            return s_apps[i];
        }
    }
    return NULL;
}

esp_err_t os_app_register(os_app_t *app)
{
    if (!app || !app->name || !app->start) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_count >= OS_APP_MAX || find(app->name)) {
        return ESP_ERR_INVALID_STATE;
    }
    app->failed = false;
    if (app->init) {
        esp_err_t err = app->init();
        if (err != ESP_OK) {
            app->last_err = err;
            app->failed = true;
            ESP_LOGE(TAG, "%s init failed: %s", app->name, esp_err_to_name(err));
        }
    }
    s_apps[s_count++] = app;
    return ESP_OK;
}

esp_err_t os_app_start(const char *name)
{
    os_app_t *a = find(name);
    if (!a) {
        return ESP_ERR_NOT_FOUND;
    }
    if (os_app_current_state(a) == OS_APP_RUNNING) {
        return ESP_OK;
    }
    esp_err_t err = a->start();
    a->last_err = err;
    a->failed = (err != ESP_OK);
    os_events_publish(OS_EVT_APP_STATE, (uint32_t)index_of(a), err == ESP_OK ? OS_APP_RUNNING : OS_APP_FAILED);
    return err;
}

esp_err_t os_app_stop(const char *name)
{
    os_app_t *a = find(name);
    if (!a) {
        return ESP_ERR_NOT_FOUND;
    }
    if (os_app_current_state(a) != OS_APP_RUNNING) {
        return ESP_OK;
    }
    if (!a->stop) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err = a->stop();
    a->last_err = err;
    if (err == ESP_OK) {
        os_events_publish(OS_EVT_APP_STATE, (uint32_t)index_of(a), OS_APP_STOPPED);
    }
    return err;
}

void os_apps_autostart(void)
{
    for (int i = 0; i < s_count; i++) {
        if (s_apps[i]->autostart && os_app_current_state(s_apps[i]) == OS_APP_STOPPED) {
            esp_err_t err = os_app_start(s_apps[i]->name);
            ESP_LOGI(TAG, "%-8s %s", s_apps[i]->name, err == ESP_OK ? "started" : esp_err_to_name(err));
        }
    }
}

int os_app_count(void)             { return s_count; }
os_app_t *os_app_at(int index)     { return (index >= 0 && index < s_count) ? s_apps[index] : NULL; }

void os_apps_register_builtin(void)
{
    jobs_init();          /* create the job queue before its worker daemon exists */
    os_prog_init();       /* publish /bin */
    os_app_register(&g_app_sysmon);
    os_app_register(&g_app_jobd);
    os_app_register(&g_app_evtd);
    os_app_register(&g_app_ticker);
}
