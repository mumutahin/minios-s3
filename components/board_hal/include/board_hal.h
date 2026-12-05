/*
 * board_hal - the ONLY place that knows about pins and module-level hardware facts.
 * Rule for the rest of the OS: never use a raw GPIO number; ask this layer.
 *
 * v0.1 deliberately contains NO display/touch/sensor pins: those are board-specific
 * and must come from your schematic (see docs/NEXT_MILESTONES_PROMPT.md).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BOARD_VERDICT_OK = 0,
    BOARD_VERDICT_WARN,      /* works, but differs from what you configured */
    BOARD_VERDICT_MISMATCH,  /* hardware does not match the configured expectation */
} board_verdict_t;

typedef struct {
    uint32_t flash_bytes;        /* what esp_flash_get_size() reports */
    uint32_t psram_bytes;        /* what esp_psram_get_size() reports (0 = none) */
    uint32_t psram_heap_bytes;   /* total SPIRAM heap the allocator sees */
    uint32_t expect_flash_bytes; /* from Kconfig */
    uint32_t expect_psram_bytes; /* from Kconfig */
    bool     psram_octal_cfg;    /* firmware was built for octal PSRAM */
    board_verdict_t verdict;
    char     summary[96];
} board_probe_t;

/* Fill in the probe. Cheap, no side effects. */
esp_err_t board_probe(board_probe_t *out);

typedef enum {
    PIN_FREE = 0,     /* no known restriction on ESP32-S3-WROOM-1 */
    PIN_CAUTION,      /* usable, but has a boot/USB/JTAG/console role - read the reason */
    PIN_RESERVED,     /* wired to flash/PSRAM inside the module: NEVER use */
    PIN_NONEXISTENT,  /* this GPIO number does not exist on ESP32-S3 */
} board_pin_class_t;

board_pin_class_t board_gpio_class(int gpio, const char **reason);
bool              board_gpio_is_safe(int gpio);   /* true only for PIN_FREE */
const char       *board_pin_class_name(board_pin_class_t c);
void              board_print_pinmap(void);

#ifdef __cplusplus
}
#endif
