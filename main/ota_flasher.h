/*
 * OTA flasher with NVS cache check (filename + size + CRC32) and one-shot RTC launch.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool valid;
    char file[64];
    uint32_t size;
    uint32_t crc32;
} multiboot_cache_t;

typedef enum {
    MULTIBOOT_PHASE_VERIFY_CRC = 0,
    MULTIBOOT_PHASE_FLASHING,
} multiboot_progress_phase_t;

typedef void (*multiboot_progress_cb_t)(
    multiboot_progress_phase_t phase,
    uint32_t done_bytes,
    uint32_t total_bytes,
    void *ctx);

typedef struct {
    bool cache_hit;
    uint32_t file_size;
    uint32_t crc32;
    uint32_t elapsed_ms;
} multiboot_flash_result_t;

esp_err_t multiboot_cache_load(multiboot_cache_t *cache);
esp_err_t multiboot_cache_save(const char *file, uint32_t size, uint32_t crc32);
esp_err_t multiboot_cache_clear(void);

esp_err_t multiboot_ota_flash_from_sd(
    const char *filename,
    multiboot_progress_cb_t progress_cb,
    void *progress_ctx,
    multiboot_flash_result_t *out_result);

esp_err_t multiboot_launch_ota0(bool skip_validation);

#ifdef __cplusplus
}
#endif
