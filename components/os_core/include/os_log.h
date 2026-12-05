/*
 * os_log - captures everything that goes through ESP_LOGx into a RAM ring buffer
 * (still forwarding it to the normal console). `logs [n]` prints the tail.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t os_log_init(void);            /* call as early as possible in app_main */
void      os_log_tail(size_t lines);    /* print the last N lines (0 = everything held) */
size_t    os_log_capacity(void);
size_t    os_log_used(void);
void      os_log_clear(void);
void      os_log_mute(bool on);         /* true: log lines are kept for dmesg but not printed (nano, htop) */
void      os_log_set_console_hooks(void (*pre)(void), void (*post)(void));

#ifdef __cplusplus
}
#endif
