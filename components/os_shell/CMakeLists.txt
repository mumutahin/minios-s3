idf_component_register(SRCS "os_shell.c" "sh_core.c" "sh_diag.c" "sh_files.c" "sh_proc.c" "sh_labs.c" "os_telemetry.c"
                            "sh_term.c" "sh_cat.c" "sh_nano.c" "sh_htop.c" "sh_line.c"
                       INCLUDE_DIRS "include"
                       REQUIRES os_core os_fs os_apps os_labs board_hal console freertos esp_system esp_timer
                                heap espcoredump vfs log)
