idf_component_register(SRCS "main.c"
                            "sd_storage.c"
                            "menu_parser.c"
                            "ota_flasher.c"
                            "vga_ui.cpp"
                       INCLUDE_DIRS "." "../common"
                       PRIV_REQUIRES app_update
                                     esp_app_format
                                     esp_driver_gpio
                                     esp_driver_sdspi
                                     esp_driver_spi
                                     esp_driver_uart
                                     esp_partition
                                     esp_rom
                                     esp_system
                                     esp_timer
                                     fabgl
                                     fatfs
                                     nvs_flash
                                     sdmmc
                                     soc
                                     spiffs
                                     ulp
                                     vfs)
