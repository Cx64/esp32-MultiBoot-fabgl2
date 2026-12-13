#include "ota_flasher.h"
#include "multiboot_rtc.h"
#include "sd_storage.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "ota_flasher";

#define MB_NVS_NAMESPACE   "multiboot"
#define MB_NVS_KEY_FILE    "last_file"
#define MB_NVS_KEY_SIZE    "last_size"
#define MB_NVS_KEY_CRC     "last_crc"

#define OTA_CHUNK_SIZE     8192U
#define ESP32_IMAGE_MAGIC  0xE9U
#define ESP32_CHIP_ID      0x0000U

static bool is_safe_filename(const char *name)
{
    if (!name || name[0] == '\0' || name[0] == '.') {
        return false;
    }
    if (strlen(name) >= sizeof(((multiboot_cache_t *)0)->file)) {
        return false;
    }
    if (strchr(name, '/') != NULL || strchr(name, '\\') != NULL || strstr(name, "..") != NULL) {
        return false;
    }
    return true;
}

static const esp_partition_t *find_ota0_partition(void)
{
    return esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
}

static bool is_ota0_app_valid(const esp_partition_t *ota0)
{
    if (!ota0) {
        return false;
    }
    esp_app_desc_t desc;
    return (esp_ota_get_partition_description(ota0, &desc) == ESP_OK);
}

static esp_err_t ensure_boot_partition(const esp_partition_t *ota0)
{
    // Update otadata lazily to avoid unnecessary flash wear on repeated boots.
    if (esp_ota_get_boot_partition() != ota0) {
        return esp_ota_set_boot_partition(ota0);
    }
    return ESP_OK;
}

esp_err_t multiboot_cache_load(multiboot_cache_t *cache)
{
    if (!cache) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(cache, 0, sizeof(*cache));

    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open(MB_NVS_NAMESPACE, NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        return err;
    }

    size_t len = sizeof(cache->file);
    err = nvs_get_str(nvs, MB_NVS_KEY_FILE, cache->file, &len);
    if (err == ESP_OK) {
        err = nvs_get_u32(nvs, MB_NVS_KEY_SIZE, &cache->size);
    }
    if (err == ESP_OK) {
        err = nvs_get_u32(nvs, MB_NVS_KEY_CRC, &cache->crc32);
    }
    nvs_close(nvs);

    if (err == ESP_OK && cache->file[0] != '\0' && cache->size > 0) {
        cache->valid = true;
    } else {
        memset(cache, 0, sizeof(*cache));
    }
    return err;
}

esp_err_t multiboot_cache_save(const char *file, uint32_t size, uint32_t crc32)
{
    if (!file || file[0] == '\0' || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open(MB_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_set_str(nvs, MB_NVS_KEY_FILE, file);
    if (err == ESP_OK) {
        err = nvs_set_u32(nvs, MB_NVS_KEY_SIZE, size);
    }
    if (err == ESP_OK) {
        err = nvs_set_u32(nvs, MB_NVS_KEY_CRC, crc32);
    }
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return err;
}

esp_err_t multiboot_cache_clear(void)
{
    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open(MB_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return (err == ESP_ERR_NVS_NOT_FOUND) ? ESP_OK : err;
    }

    nvs_erase_key(nvs, MB_NVS_KEY_FILE);
    nvs_erase_key(nvs, MB_NVS_KEY_SIZE);
    nvs_erase_key(nvs, MB_NVS_KEY_CRC);
    err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

static esp_err_t compute_file_crc32(
    FILE *f,
    uint32_t file_size,
    uint8_t *buf,
    size_t buf_sz,
    multiboot_progress_cb_t cb,
    void *ctx,
    uint32_t *out_crc)
{
    if (fseek(f, 0, SEEK_SET) != 0) {
        return ESP_FAIL;
    }

    uint32_t crc = 0;
    uint32_t done = 0;
    while (done < file_size) {
        size_t n = fread(buf, 1, buf_sz, f);
        if (n == 0) {
            return ESP_FAIL;
        }
        crc = esp_rom_crc32_le(crc, buf, (uint32_t)n);
        done += (uint32_t)n;
        if (cb) {
            cb(MULTIBOOT_PHASE_VERIFY_CRC, done, file_size, ctx);
        }
    }

    *out_crc = crc;
    return ESP_OK;
}

esp_err_t multiboot_ota_flash_from_sd(
    const char *filename,
    multiboot_progress_cb_t progress_cb,
    void *progress_ctx,
    multiboot_flash_result_t *out_result)
{
    if (!is_safe_filename(filename)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!sd_storage_is_mounted()) {
        return ESP_ERR_INVALID_STATE;
    }

    const esp_partition_t *ota0 = find_ota0_partition();
    if (!ota0) {
        ESP_LOGE(TAG, "ota_0 partition not found");
        return ESP_ERR_NOT_FOUND;
    }

    char path[160];
    snprintf(path, sizeof(path), "%s/%s", MULTIBOOT_FW_DIR, filename);

    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        ESP_LOGE(TAG, "Firmware file missing or empty: %s", path);
        return ESP_ERR_NOT_FOUND;
    }

    const uint32_t file_size = (uint32_t)st.st_size;
    if (file_size > ota0->size) {
        ESP_LOGE(TAG, "Firmware %s (%" PRIu32 " B) exceeds ota_0 (%" PRIu32 " B)",
                 filename, file_size, ota0->size);
        return ESP_ERR_INVALID_SIZE;
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGE(TAG, "Failed to open %s", path);
        return ESP_FAIL;
    }

    uint8_t hdr[24];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        ESP_LOGE(TAG, "Failed to read image header of %s", filename);
        return ESP_ERR_INVALID_ARG;
    }

    const uint16_t chip_id = (uint16_t)hdr[12] | ((uint16_t)hdr[13] << 8);
    if (hdr[0] != ESP32_IMAGE_MAGIC || chip_id != ESP32_CHIP_ID) {
        fclose(f);
        ESP_LOGE(TAG, "Invalid ESP32 image %s (magic=0x%02x, chip_id=0x%04x)",
                 filename, hdr[0], chip_id);
        return ESP_ERR_OTA_VALIDATE_FAILED;
    }

    uint8_t *buf = malloc(OTA_CHUNK_SIZE);
    if (!buf) {
        fclose(f);
        return ESP_ERR_NO_MEM;
    }

    const int64_t t0_us = esp_timer_get_time();
    esp_err_t err = ESP_OK;

    multiboot_cache_t cache;
    multiboot_cache_load(&cache);

    if (cache.valid && is_ota0_app_valid(ota0) &&
        strcmp(cache.file, filename) == 0 && cache.size == file_size) {
        uint32_t crc = 0;
        err = compute_file_crc32(f, file_size, buf, OTA_CHUNK_SIZE,
                                   progress_cb, progress_ctx, &crc);
        if (err == ESP_OK && crc == cache.crc32) {
            err = ensure_boot_partition(ota0);
            fclose(f);
            free(buf);
            if (err == ESP_OK && out_result) {
                out_result->cache_hit = true;
                out_result->file_size = file_size;
                out_result->crc32 = crc;
                out_result->elapsed_ms = (uint32_t)((esp_timer_get_time() - t0_us) / 1000LL);
            }
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "Cache HIT for %s (%" PRIu32 " B, crc=0x%08" PRIx32 ")",
                         filename, file_size, crc);
            }
            return err;
        }
        ESP_LOGI(TAG, "CRC mismatch on %s (expected 0x%08" PRIx32 ", got 0x%08" PRIx32 ") -> reflashing",
                 filename, cache.crc32, crc);
    }

    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        free(buf);
        return ESP_FAIL;
    }

    esp_ota_handle_t ota_handle = 0;
    err = esp_ota_begin(ota0, file_size, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        fclose(f);
        free(buf);
        return err;
    }

    uint32_t crc = 0;
    uint32_t written = 0;
    while (written < file_size) {
        size_t n = fread(buf, 1, OTA_CHUNK_SIZE, f);
        if (n == 0) {
            err = ferror(f) ? ESP_FAIL : ESP_ERR_INVALID_SIZE;
            break;
        }
        crc = esp_rom_crc32_le(crc, buf, (uint32_t)n);
        err = esp_ota_write(ota_handle, buf, n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed at %" PRIu32 " B: %s",
                     written, esp_err_to_name(err));
            break;
        }
        written += (uint32_t)n;
        if (progress_cb) {
            progress_cb(MULTIBOOT_PHASE_FLASHING, written, file_size, progress_ctx);
        }
    }

    fclose(f);
    free(buf);

    if (err == ESP_OK && written != file_size) {
        err = ESP_ERR_INVALID_SIZE;
    }

    if (err != ESP_OK) {
        esp_ota_abort(ota_handle);
        multiboot_cache_clear();
        return err;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        multiboot_cache_clear();
        return err;
    }

    err = ensure_boot_partition(ota0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_err_t cache_err = multiboot_cache_save(filename, file_size, crc);
    if (cache_err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to persist NVS cache metadata: %s", esp_err_to_name(cache_err));
    }

    const uint32_t elapsed_ms = (uint32_t)((esp_timer_get_time() - t0_us) / 1000LL);
    if (out_result) {
        out_result->cache_hit = false;
        out_result->file_size = file_size;
        out_result->crc32 = crc;
        out_result->elapsed_ms = elapsed_ms;
    }
    ESP_LOGI(TAG, "Flashed %s (%" PRIu32 " B, crc=0x%08" PRIx32 ") in %" PRIu32 " ms",
             filename, file_size, crc, elapsed_ms);
    return ESP_OK;
}

esp_err_t multiboot_launch_ota0(bool skip_validation)
{
    const esp_partition_t *ota0 = find_ota0_partition();
    if (!ota0) {
        ESP_LOGE(TAG, "ota_0 partition not found");
        return ESP_ERR_NOT_FOUND;
    }

    if (!skip_validation) {
        esp_app_desc_t desc = {0};
        esp_err_t err = esp_ota_get_partition_description(ota0, &desc);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ota_0 does not contain a valid app image (%s)", esp_err_to_name(err));
            return err;
        }
        const char *vpfx = (desc.version[0] == 'v' || desc.version[0] == 'V' || desc.version[0] == '\0')
                           ? ""
                           : "v";
        ESP_LOGI(TAG, "Validated ota_0 image: %s %s%s", desc.project_name, vpfx, desc.version);

        err = ensure_boot_partition(ota0);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_set_boot_partition failed (%s)", esp_err_to_name(err));
            return err;
        }
    } else {
        ESP_LOGW(TAG, "Skipping ota_0 validation; bootloader will attempt ota_0 and fall back if invalid");
    }

    sd_storage_unmount();

    ESP_LOGI(TAG, "Writing RTC magic 0x%08" PRIX32 " and restarting into ota_0...",
             (uint32_t)MULTIBOOT_RTC_MAGIC);
    REG_WRITE(MULTIBOOT_RTC_REG, MULTIBOOT_RTC_MAGIC);
    fflush(stdout);
    uart_wait_tx_idle_polling(CONFIG_ESP_CONSOLE_UART_NUM);
    esp_restart();
    return ESP_OK;
}
