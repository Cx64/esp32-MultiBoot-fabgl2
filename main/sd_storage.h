/*
 * MicroSD FAT32 storage driver for LilyGO TTGO VGA32 (SPI2_HOST).
 */
#pragma once

#include <stdbool.h>
#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MULTIBOOT_SD_MOUNT_POINT  "/sdcard"
#define MULTIBOOT_FW_DIR          "/sdcard/firmware"
#define MULTIBOOT_MENU_JSON_PATH  "/sdcard/firmware/menu.json"

#define SD_PIN_MISO GPIO_NUM_2
#define SD_PIN_MOSI GPIO_NUM_12
#define SD_PIN_CLK  GPIO_NUM_14
#define SD_PIN_CS   GPIO_NUM_13

esp_err_t sd_storage_mount(void);
void sd_storage_unmount(void);
bool sd_storage_is_mounted(void);

#ifdef __cplusplus
}
#endif
