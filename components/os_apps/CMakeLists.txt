idf_component_register(SRCS "app_manager.c" "app_sysmon.c" "app_ticker.c" "os_prog.c" "app_jobs.c" "app_evtd.c"
                       INCLUDE_DIRS "include"
                       REQUIRES os_core os_fs freertos esp_timer log esp_system esp_hw_support)
