idf_component_register(SRCS "board_hal.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_hw_support spi_flash esp_psram heap
                       PRIV_REQUIRES esp_system)
