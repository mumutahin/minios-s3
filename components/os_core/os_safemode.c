#include "os_safemode.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_log.h"

#define MAGIC 0x53334F53u /* "S3OS" */

typedef struct {
    uint32_t magic;
    uint32_t unproven_boots;
    uint32_t crash_total;
    uint32_t force_safe;
    uint32_t planned_reboot;
} rtc_state_t;

static RTC_NOINIT_ATTR rtc_state_t s_rtc;
static bool               s_safe;
static esp_reset_reason_t s_reason;

const char *os_reset_reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_EXT:       return "external pin";
    case ESP_RST_SW:        return "software (esp_restart)";
    case ESP_RST_PANIC:     return "PANIC (crash/abort)";
    case ESP_RST_INT_WDT:   return "interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "task watchdog";
    case ESP_RST_WDT:       return "other watchdog";
    case ESP_RST_DEEPSLEEP: return "deep-sleep wake";
    case ESP_RST_BROWNOUT:  return "BROWNOUT (power dip)";
    case ESP_RST_SDIO:      return "SDIO";
    case ESP_RST_USB:       return "USB";
    case ESP_RST_JTAG:      return "JTAG";
    case ESP_RST_EFUSE:     return "eFuse error";
    case ESP_RST_PWR_GLITCH:return "power glitch";
    case ESP_RST_CPU_LOCKUP:return "CPU lockup";
    default:                return "unknown";
    }
}

static bool is_crash(esp_reset_reason_t r)
{
    return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT ||
           r == ESP_RST_WDT || r == ESP_RST_BROWNOUT || r == ESP_RST_CPU_LOCKUP;
}

void os_safemode_init(void)
{
    s_reason = esp_reset_reason();
    bool fresh = (s_reason == ESP_RST_POWERON) || (s_rtc.magic != MAGIC);
    if (fresh) {
        memset(&s_rtc, 0, sizeof(s_rtc));
        s_rtc.magic = MAGIC;
    }

    if (s_rtc.planned_reboot) {
        s_rtc.planned_reboot = 0;           /* user asked for this reboot: not evidence of trouble */
    } else {
        s_rtc.unproven_boots++;
    }
    if (is_crash(s_reason)) {
        s_rtc.crash_total++;
    }

    s_safe = false;
    if (s_rtc.force_safe) {
        s_rtc.force_safe = 0;
        s_safe = true;
    } else if (s_rtc.unproven_boots >= CONFIG_OS_SAFE_MODE_THRESHOLD) {
        s_safe = true;
    }
}

bool os_safemode_active(void)                { return s_safe; }
uint32_t os_safemode_unproven_boots(void)    { return s_rtc.unproven_boots; }
uint32_t os_safemode_crash_total(void)       { return s_rtc.crash_total; }
esp_reset_reason_t os_safemode_reset_reason(void) { return s_reason; }

void os_safemode_mark_stable(void)           { s_rtc.unproven_boots = 0; }
void os_safemode_request_next_boot(void)     { s_rtc.force_safe = 1; }
void os_safemode_note_planned_reboot(void)   { s_rtc.planned_reboot = 1; }
void os_safemode_clear(void)                 { s_rtc.unproven_boots = 0; s_rtc.force_safe = 0; }

void os_safemode_print_status(void)
{
    printf("mode            : %s\n", s_safe ? "SAFE MODE (core + shell only)" : "normal");
    printf("last reset      : %s\n", os_reset_reason_name(s_reason));
    printf("unproven boots  : %u (safe mode at %d)\n", (unsigned)s_rtc.unproven_boots, CONFIG_OS_SAFE_MODE_THRESHOLD);
    printf("crashes since power-on: %u\n", (unsigned)s_rtc.crash_total);
    printf("next boot forced safe : %s\n", s_rtc.force_safe ? "yes" : "no");
}
