idf_component_register(SRCS "labs_common.c" "labs_sync.c" "labs_sched.c" "labs_sys.c"
                       INCLUDE_DIRS "include"
                       REQUIRES os_core os_fs os_apps freertos esp_timer esp_hw_support log heap)
