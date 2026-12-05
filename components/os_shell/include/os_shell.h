/*
 * os_shell - the interactive command interface (serial console REPL).
 * Start it as the LAST service so the prompt appears after the boot report.
 * Type `help` for the command list, `top` for the live dashboard.
 */
#pragma once
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t os_shell_start(void);

#ifdef __cplusplus
}
#endif
