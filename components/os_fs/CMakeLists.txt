idf_component_register(SRCS "os_fs.c"
                       INCLUDE_DIRS "include"
                       REQUIRES os_core fatfs vfs wear_levelling heap esp_partition esp_timer
                       PRIV_REQUIRES log)
