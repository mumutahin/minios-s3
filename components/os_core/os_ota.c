#include "os_ota.h"

#include <inttypes.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_ota_ops.h"

static const char *TAG = "ota";
static bool s_pending;

static const char *state_name(esp_ota_img_states_t s)
{
    switch (s) {
    case ESP_OTA_IMG_NEW:            return "NEW";
    case ESP_OTA_IMG_PENDING_VERIFY: return "PENDING_VERIFY";
    case ESP_OTA_IMG_VALID:          return "VALID";
    case ESP_OTA_IMG_INVALID:        return "INVALID";
    case ESP_OTA_IMG_ABORTED:        return "ABORTED";
    case ESP_OTA_IMG_UNDEFINED:      return "UNDEFINED";
    }
    return "?";
}

void os_ota_boot_check(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    s_pending = false;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        s_pending = true;
        ESP_LOGW(TAG, "running an UNCONFIRMED image from '%s' - will confirm only after a healthy run", run->label);
    }
}

bool os_ota_pending(void) { return s_pending; }

esp_err_t os_ota_confirm(void)
{
    if (!s_pending) {
        return ESP_OK;
    }
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        s_pending = false;
        ESP_LOGI(TAG, "image confirmed valid - rollback cancelled");
    } else {
        ESP_LOGE(TAG, "confirm failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t os_ota_rollback(void)
{
    ESP_LOGE(TAG, "rolling back to the previous image");
    return esp_ota_mark_app_invalid_rollback_and_reboot(); /* does not return on success */
}

void os_ota_print_status(void)
{
    const esp_partition_t *run  = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    esp_ota_img_states_t st;
    printf("running        : %s @ 0x%06" PRIx32 "\n", run ? run->label : "?", run ? run->address : 0);
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK) {
        printf("image state    : %s\n", state_name(st));
    } else {
        printf("image state    : n/a (factory image has no OTA state)\n");
    }
    printf("next OTA slot  : %s\n", next ? next->label : "none");
    printf("confirmation   : %s\n", s_pending ? "PENDING - will confirm after a stable run" : "not needed");
}
