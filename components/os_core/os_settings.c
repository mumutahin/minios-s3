#include "os_settings.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "os_events.h"

static const char *TAG = "settings";
#define NS "s3os"

typedef enum { T_INT, T_STR } stype_t;

typedef struct {
    const char *key;      /* <= 15 chars */
    stype_t     type;
    int32_t     def_i, min_i, max_i;
    const char *def_s;
    const char *desc;
} def_t;

static const def_t s_defs[] = {
    { "mon_period_s", T_INT, 5,    1,   3600, NULL,   "sysmon sample period (seconds)" },
    { "lowmem_kb",    T_INT, CONFIG_OS_LOWMEM_KB_DEFAULT, 4, 400, NULL, "low internal-heap warning (KB)" },
    { "tick_ms",      T_INT, 1000, 100, 60000, NULL,  "ticker app period (ms)" },
    { "stack_warn_b", T_INT, 192,  32,  4096, NULL,   "warn when a task has less free stack than this (bytes)" },
    { "hostname",     T_STR, 0,    0,   0,    "minios", "device name (max 31 chars)" },
};
#define NDEFS (sizeof(s_defs) / sizeof(s_defs[0]))

static nvs_handle_t      s_h;
static SemaphoreHandle_t s_lock;
static bool              s_ready;

static int find(const char *key)
{
    for (size_t i = 0; i < NDEFS; i++) {
        if (strcmp(s_defs[i].key, key) == 0) {
            return (int)i;
        }
    }
    return -1;
}

int os_settings_count(void) { return (int)NDEFS; }

esp_err_t os_settings_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition unusable (%s) - erasing it (settings are lost)", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_open(NS, NVS_READWRITE, &s_h);
    if (err != ESP_OK) {
        return err;
    }

    int32_t ver = 0;
    if (nvs_get_i32(s_h, "schema", &ver) != ESP_OK || ver != OS_SETTINGS_SCHEMA_VERSION) {
        /* Migration hook: when the schema changes, convert old keys here before bumping. */
        nvs_set_i32(s_h, "schema", OS_SETTINGS_SCHEMA_VERSION);
        nvs_commit(s_h);
    }
    s_ready = true;
    return ESP_OK;
}

int32_t os_settings_get_int(const char *key)
{
    int i = find(key);
    if (i < 0 || s_defs[i].type != T_INT) {
        return 0;
    }
    int32_t v = s_defs[i].def_i;
    if (s_ready) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        int32_t stored;
        if (nvs_get_i32(s_h, key, &stored) == ESP_OK && stored >= s_defs[i].min_i && stored <= s_defs[i].max_i) {
            v = stored;
        }
        xSemaphoreGive(s_lock);
    }
    return v;
}

esp_err_t os_settings_get_str(const char *key, char *out, size_t out_len)
{
    int i = find(key);
    if (i < 0 || s_defs[i].type != T_STR || !out || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(out, out_len, "%s", s_defs[i].def_s);
    if (!s_ready) {
        return ESP_OK;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t len = out_len;
    if (nvs_get_str(s_h, key, out, &len) != ESP_OK) {
        snprintf(out, out_len, "%s", s_defs[i].def_s);
    }
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

esp_err_t os_settings_set(const char *key, const char *text)
{
    int i = find(key);
    if (i < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!s_ready || !text) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_defs[i].type == T_INT) {
        char *end = NULL;
        long v = strtol(text, &end, 10);
        if (end == text || *end != '\0' || v < s_defs[i].min_i || v > s_defs[i].max_i) {
            err = ESP_ERR_INVALID_ARG;
        } else {
            err = nvs_set_i32(s_h, key, (int32_t)v);
        }
    } else {
        err = (strlen(text) > 31 || text[0] == '\0') ? ESP_ERR_INVALID_ARG : nvs_set_str(s_h, key, text);
    }
    if (err == ESP_OK) {
        err = nvs_commit(s_h);
    }
    xSemaphoreGive(s_lock);
    if (err == ESP_OK) {
        os_events_publish(OS_EVT_SETTINGS_CHANGED, (uint32_t)i, 0);
    }
    return err;
}

esp_err_t os_settings_reset_key(const char *key)
{
    int i = find(key);
    if (i < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = nvs_erase_key(s_h, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        err = nvs_commit(s_h);
    }
    xSemaphoreGive(s_lock);
    if (err == ESP_OK) {
        os_events_publish(OS_EVT_SETTINGS_CHANGED, (uint32_t)i, 0);
    }
    return err;
}

esp_err_t os_settings_factory_reset(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = nvs_erase_all(s_h);
    if (err == ESP_OK) {
        nvs_set_i32(s_h, "schema", OS_SETTINGS_SCHEMA_VERSION);
        err = nvs_commit(s_h);
    }
    xSemaphoreGive(s_lock);
    return err;
}

void os_settings_print_all(void)
{
    printf("%-14s %-14s %-10s %s\n", "key", "value", "default", "description");
    for (size_t i = 0; i < NDEFS; i++) {
        char val[40], def[40];
        if (s_defs[i].type == T_INT) {
            snprintf(val, sizeof(val), "%" PRId32, os_settings_get_int(s_defs[i].key));
            snprintf(def, sizeof(def), "%" PRId32, s_defs[i].def_i);
        } else {
            os_settings_get_str(s_defs[i].key, val, sizeof(val));
            snprintf(def, sizeof(def), "%s", s_defs[i].def_s);
        }
        printf("%-14s %-14s %-10s %s\n", s_defs[i].key, val, def, s_defs[i].desc);
    }
}
