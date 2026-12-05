/*
 * os_ota - OTA rollback policy (the update DOWNLOAD path arrives in a later milestone).
 *
 * With CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE, a freshly written OTA image boots in state
 * PENDING_VERIFY. If it resets before being confirmed, the bootloader rolls back automatically.
 * The supervisor confirms the image only after the system proved itself healthy.
 */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

void      os_ota_boot_check(void);       /* records whether we are running a pending image */
bool      os_ota_pending(void);
esp_err_t os_ota_confirm(void);          /* esp_ota_mark_app_valid_cancel_rollback() */
esp_err_t os_ota_rollback(void);         /* esp_ota_mark_app_invalid_rollback_and_reboot() */
void      os_ota_print_status(void);

#ifdef __cplusplus
}
#endif
