/*
 * os_wdt - thin helpers around the ESP-IDF task watchdog (TWDT).
 *
 * Policy (see docs/ARCHITECTURE.md):
 *  - Every long-running OS task that loops with a bounded wait subscribes and feeds.
 *  - The console REPL task does NOT subscribe: it legitimately blocks forever on input.
 *  - CONFIG_ESP_TASK_WDT_PANIC=y, so a stuck subscribed task => panic => core dump => reboot
 *    => safe-mode counter increments.
 * A subscribed task must call os_wdt_feed() at least every CONFIG_ESP_TASK_WDT_TIMEOUT_S seconds.
 */
#pragma once
#include "esp_err.h"
#include "esp_task_wdt.h"

static inline esp_err_t os_wdt_subscribe_self(void)
{
    esp_err_t e = esp_task_wdt_add(NULL);
    return (e == ESP_ERR_INVALID_ARG) ? ESP_OK : e; /* already subscribed */
}

static inline void os_wdt_feed(void)
{
    (void)esp_task_wdt_reset();
}

static inline void os_wdt_unsubscribe_self(void)
{
    (void)esp_task_wdt_delete(NULL);
}
