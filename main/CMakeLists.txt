idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "." "../common"
                       PRIV_REQUIRES app_update esp_partition esp_system nvs_flash soc)
