idf_component_register(SRCS "main.c" "system_init.c"
                       INCLUDE_DIRS "."
                       REQUIRES board_hal os_core os_fs os_apps os_labs os_shell)
