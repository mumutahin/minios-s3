idf_component_register(SRCS "os_events.c" "os_log.c" "os_service.c" "os_settings.c"
                            "os_safemode.c" "os_diag.c" "os_ota.c" "os_supervisor.c"
                            "os_report.c" "os_procfs.c" "os_ipc.c" "os_proc.c" "os_liveness.c"
                       INCLUDE_DIRS "include"
                       REQUIRES board_hal esp_system esp_timer freertos heap nvs_flash
                                app_update esp_partition esp_app_format espcoredump
                                esp_hw_support spi_flash log)
