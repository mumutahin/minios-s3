/*
 * os_shell.c - starts the interactive console (serial REPL = Read-Eval-Print Loop).
 *
 * The REPL itself (line editing, history, "help") is ESP-IDF's `console` component. Every command
 * you can type is OUR code, registered here from the sh_*.c files, grouped like Linux tools:
 *   sh_files.c  files and directories     ls cat mkdir ...
 *   sh_proc.c   processes and scheduling  ps kill top ...
 *   sh_labs.c   experiments               lab jobq event ...
 *   sh_diag.c   diagnostics               heap tasks settings ...
 *   sh_core.c   status, man, uname ...
 */
#include "os_shell.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_console.h"
#include "esp_log.h"
#include "os_safemode.h"
#include "sh_internal.h"

static const char *TAG = "shell";

esp_err_t os_shell_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    cfg.prompt = os_safemode_active() ? "minios[SAFE]> " : "minios> ";
    cfg.task_stack_size = 10240;
    cfg.max_cmdline_length = 256;

    ESP_RETURN_ON_ERROR(esp_console_new_repl_stdio(&cfg, &repl), TAG, "console init failed");

    sh_register_core();
    sh_register_files();
    sh_register_proc();
    sh_register_labs();
    sh_register_diag();
    os_telemetry_register();
    sh_register_nano();
    sh_register_htop();

    printf("\nType 'help' for the command list, 'man <command>' for a manual page, 'status' for a summary.\n\n");
#if 1   /* 1 = MiniOS line editor;  0 = ESP-IDF's own editor (old behaviour) */
    (void)repl;
    return sh_line_start(cfg.prompt);
#else
    return esp_console_start_repl(repl);
#endif
}
