#include "sd_storage.h"

#include <inttypes.h>
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

static const char *TAG = "sd_storage";

static sdmmc_card_t *s_card = NULL;
static bool s_mounted = false;
static bool s_spi_initialized = false;

esp_err_t sd_storage_mount(void)
{
    if (s_mounted) {
        return ESP_OK;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = 16000;

    if (!s_spi_initialized) {
        spi_bus_config_t bus_cfg = {
            .mosi_io_num = SD_PIN_MOSI,
            .miso_io_num = SD_PIN_MISO,
            .sclk_io_num = SD_PIN_CLK,
            .quadwp_io_num = -1,
            .quadhd_io_num = -1,
            .data4_io_num = -1,
            .data5_io_num = -1,
            .data6_io_num = -1,
            .data7_io_num = -1,
            .max_transfer_sz = 16384,
        };

        esp_err_t err = spi_bus_initialize((spi_host_device_t)host.slot, &bus_cfg, SPI_DMA_CH_AUTO);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(err));
            return err;
        }
        s_spi_initialized = true;
    }

    gpio_pullup_en(SD_PIN_MISO);

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = SD_PIN_CS;
    slot_config.host_id = (spi_host_device_t)host.slot;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };

    esp_err_t ret = esp_vfs_fat_sdspi_mount(
        MULTIBOOT_SD_MOUNT_POINT, &host, &slot_config, &mount_config, &s_card);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to mount MicroSD at %s (%s)",
                 MULTIBOOT_SD_MOUNT_POINT, esp_err_to_name(ret));
        s_card = NULL;
        s_mounted = false;
        return ret;
    }

    s_mounted = true;
    uint64_t size_mb = ((uint64_t)s_card->csd.capacity * s_card->csd.sector_size) / (1024ULL * 1024ULL);
    ESP_LOGI(TAG, "MicroSD mounted at %s (card='%s', %" PRIu64 " MB)",
             MULTIBOOT_SD_MOUNT_POINT, s_card->cid.name, size_mb);
    return ESP_OK;
}

void sd_storage_unmount(void)
{
    if (s_mounted && s_card != NULL) {
        esp_vfs_fat_sdcard_unmount(MULTIBOOT_SD_MOUNT_POINT, s_card);
        s_card = NULL;
        s_mounted = false;
    }
    if (s_spi_initialized) {
        spi_bus_free(SPI2_HOST);
        s_spi_initialized = false;
    }
}

bool sd_storage_is_mounted(void)
{
    return s_mounted;
}
