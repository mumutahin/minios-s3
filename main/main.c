/*
 * MiniOS-S3 - entry point.
 * Boot chain before this function: ROM bootloader -> ESP-IDF 2nd-stage bootloader (picks
 * factory/ota_x, handles rollback) -> ESP-IDF startup (clocks, heap, PSRAM, FreeRTOS) -> app_main().
 */
#include "board_hal.h"
#include "esp_log.h"
#include "os_diag.h"
#include "os_log.h"
#include "os_ota.h"
#include "os_safemode.h"
#include "system_init.h"

static const char *TAG = "main";

void app_main(void)
{
    /* 1. Capture logs from the very start. */
    os_log_init();

    /* 2. Crash-loop bookkeeping must happen before anything can crash. */
    os_safemode_init();
    os_ota_boot_check();

    /* 3. Say what we are running on, and shout if the hardware is not what was configured. */
    os_diag_boot_report();
    board_probe_t bp;
    board_probe(&bp);
    if (bp.verdict == BOARD_VERDICT_MISMATCH) {
        ESP_LOGE(TAG, "HARDWARE MISMATCH: %s", bp.summary);
        ESP_LOGE(TAG, "Check docs/01_SETUP_GUIDE.md, Part 11 (flash/PSRAM mode trap) and run: memtest psram");
    }
    if (os_safemode_active()) {
        ESP_LOGW(TAG, "entering SAFE MODE after %u unproven boots (last reset: %s)",
                 (unsigned)os_safemode_unproven_boots(), os_reset_reason_name(os_safemode_reset_reason()));
    }

    /* 4. Start services in dependency order; the shell is last. */
    int failed = system_init();
    if (failed) {
        ESP_LOGE(TAG, "%d service(s) failed to start - see `svc`", failed);
    }
    /* app_main() may return: the OS keeps running in its own tasks. */
}
