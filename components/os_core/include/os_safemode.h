/*
 * os_safemode - crash-loop protection.
 *
 * State lives in RTC_NOINIT RAM: it survives panics, watchdog resets, software resets and
 * brownouts, but is cleared by a real power-on reset.
 *
 * A boot is "unproven" until the supervisor has seen CONFIG_OS_STABLE_SECONDS of continuous
 * health. CONFIG_OS_SAFE_MODE_THRESHOLD unproven boots in a row => safe mode (core services +
 * shell only, no apps). Pressing reset that many times quickly does the same - by design.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_system.h"

#ifdef __cplusplus
extern "C" {
#endif

void        os_safemode_init(void);          /* call once, first thing, before any service */
bool        os_safemode_active(void);
void        os_safemode_mark_stable(void);   /* supervisor calls this */
void        os_safemode_request_next_boot(void);  /* `safemode enter` */
void        os_safemode_note_planned_reboot(void);/* user-requested reboot: do not count it */
void        os_safemode_clear(void);
uint32_t    os_safemode_unproven_boots(void);
uint32_t    os_safemode_crash_total(void);
esp_reset_reason_t os_safemode_reset_reason(void);
const char *os_reset_reason_name(esp_reset_reason_t r);
void        os_safemode_print_status(void);

#ifdef __cplusplus
}
#endif
