/*
 * os_settings - typed, validated, NVS-backed settings.
 *
 * Only keys in the built-in table exist (typos are rejected, ranges are enforced, defaults are
 * returned when a key was never written). NVS keys are limited to 15 characters.
 * Every successful write publishes OS_EVT_SETTINGS_CHANGED.
 *
 * Flash note: each set() commits to flash. That briefly disables the flash cache - never call
 * set() from a latency-sensitive (rendering / ISR-adjacent) path; batch and defer instead.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OS_SETTINGS_SCHEMA_VERSION 1

esp_err_t os_settings_start(void);   /* init NVS (erasing it only if corrupt/incompatible) */
int32_t   os_settings_get_int(const char *key);            /* default if unset/unknown */
esp_err_t os_settings_get_str(const char *key, char *out, size_t out_len);
esp_err_t os_settings_set(const char *key, const char *text_value);  /* validated */
esp_err_t os_settings_reset_key(const char *key);
esp_err_t os_settings_factory_reset(void);  /* user settings only - never touches app/recovery */
void      os_settings_print_all(void);
int       os_settings_count(void);

#ifdef __cplusplus
}
#endif
