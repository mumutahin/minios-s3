#include "board_hal.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"

esp_err_t board_probe(board_probe_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    uint32_t flash = 0;
    esp_err_t err = esp_flash_get_size(NULL, &flash);
    if (err != ESP_OK) {
        flash = 0;
    }
    out->flash_bytes        = flash;
    out->expect_flash_bytes = (uint32_t)CONFIG_BOARD_EXPECT_FLASH_MB * 1024u * 1024u;
    out->expect_psram_bytes = (uint32_t)CONFIG_BOARD_EXPECT_PSRAM_MB * 1024u * 1024u;

#if CONFIG_SPIRAM
    out->psram_bytes      = esp_psram_is_initialized() ? (uint32_t)esp_psram_get_size() : 0;
    out->psram_heap_bytes = (uint32_t)heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
#endif
#if CONFIG_SPIRAM_MODE_OCT
    out->psram_octal_cfg = true;
#endif

    out->verdict = BOARD_VERDICT_OK;
    const char *why = "flash and PSRAM match the configuration";

    if (out->flash_bytes < out->expect_flash_bytes) {
        out->verdict = BOARD_VERDICT_MISMATCH;
        why = "flash is SMALLER than configured";
    } else if (out->expect_psram_bytes > 0 && out->psram_bytes == 0) {
        out->verdict = BOARD_VERDICT_MISMATCH;
        why = "PSRAM not detected";
    } else if (out->psram_bytes < out->expect_psram_bytes) {
        out->verdict = BOARD_VERDICT_MISMATCH;
        why = "PSRAM is SMALLER than configured";
    } else if (out->flash_bytes > out->expect_flash_bytes ||
               out->psram_bytes > out->expect_psram_bytes) {
        out->verdict = BOARD_VERDICT_WARN;
        why = "more memory than configured (update Kconfig to use it)";
    }

    snprintf(out->summary, sizeof(out->summary), "%s (flash %u MB, PSRAM %u MB)", why,
             (unsigned)(out->flash_bytes >> 20), (unsigned)(out->psram_bytes >> 20));
    return ESP_OK;
}

board_pin_class_t board_gpio_class(int gpio, const char **reason)
{
    const char *r = "";
    board_pin_class_t c = PIN_FREE;

    if (gpio < 0 || gpio > 48 || (gpio >= 22 && gpio <= 25)) {
        c = PIN_NONEXISTENT;
        r = "no such GPIO on ESP32-S3 (valid: 0-21, 26-48)";
    } else if (gpio >= 26 && gpio <= 32) {
        c = PIN_RESERVED;
        r = "SPI flash / PSRAM bus (GPIO26-32)";
    } else if (gpio >= 33 && gpio <= 37) {
#if CONFIG_SPIRAM_MODE_OCT
        c = PIN_RESERVED;
        r = "octal PSRAM lines (GPIO33-36 data, GPIO37 DQS); 33/34 not even broken out on WROOM-1";
#else
        c = PIN_CAUTION;
        r = "used by octal PSRAM/flash on other module variants - check your datasheet";
#endif
    } else if (gpio == 0) {
        c = PIN_CAUTION;
        r = "strapping: boot mode (low at reset = download mode)";
    } else if (gpio == 3) {
        c = PIN_CAUTION;
        r = "strapping: JTAG signal source";
    } else if (gpio == 45) {
        c = PIN_CAUTION;
        r = "strapping: VDD_SPI voltage - wrong level at reset can stop boot";
    } else if (gpio == 46) {
        c = PIN_CAUTION;
        r = "strapping: ROM boot messages / boot mode";
    } else if (gpio == 19 || gpio == 20) {
        c = PIN_CAUTION;
        r = "native USB D-/D+ (using as GPIO kills USB Serial/JTAG)";
    } else if (gpio >= 39 && gpio <= 42) {
        c = PIN_CAUTION;
        r = "external JTAG pins (free if you only use USB Serial/JTAG)";
    } else if (gpio == 43 || gpio == 44) {
        c = PIN_CAUTION;
        r = "UART0 TX/RX (default console + flashing on bridge boards)";
    } else if (gpio >= 1 && gpio <= 18) {
        r = "general purpose (emits a ~60us low glitch at power-up)";
    } else {
        r = "general purpose";
    }

    if (reason) {
        *reason = r;
    }
    return c;
}

bool board_gpio_is_safe(int gpio)
{
    return board_gpio_class(gpio, NULL) == PIN_FREE;
}

const char *board_pin_class_name(board_pin_class_t c)
{
    switch (c) {
    case PIN_FREE:        return "free";
    case PIN_CAUTION:     return "CAUTION";
    case PIN_RESERVED:    return "RESERVED";
    case PIN_NONEXISTENT: return "n/a";
    }
    return "?";
}

void board_print_pinmap(void)
{
    printf("GPIO  class     note\n");
    printf("----  --------  ------------------------------------------------------\n");
    for (int g = 0; g <= 48; g++) {
        const char *why = "";
        board_pin_class_t c = board_gpio_class(g, &why);
        if (c == PIN_NONEXISTENT) {
            continue;
        }
        printf("%4d  %-8s  %s\n", g, board_pin_class_name(c), why);
    }
    printf("\nNote: display/touch/sensor pins are board-specific and are NOT defined in v0.1.\n");
}
