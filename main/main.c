/*
 * Milestone 1 serial verification app for esp32-MultiBoot-fabgl2 (factory partition).
 *
 * Inspects partitions, reset reason, and RTC handoff register state, and lets
 * the developer test validated/forced ota_0 handoff vs plain software reset.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "multiboot_rtc.h"

static const char *TAG = "multiboot";

static const char *reset_reason_str(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:   return "ESP_RST_POWERON";
    case ESP_RST_EXT:       return "ESP_RST_EXT";
    case ESP_RST_SW:        return "ESP_RST_SW";
    case ESP_RST_PANIC:     return "ESP_RST_PANIC";
    case ESP_RST_INT_WDT:   return "ESP_RST_INT_WDT";
    case ESP_RST_TASK_WDT:  return "ESP_RST_TASK_WDT";
    case ESP_RST_WDT:       return "ESP_RST_WDT";
    case ESP_RST_DEEPSLEEP: return "ESP_RST_DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "ESP_RST_BROWNOUT";
    case ESP_RST_SDIO:      return "ESP_RST_SDIO";
    default:                return "ESP_RST_UNKNOWN";
    }
}

static void print_partitions(void)
{
    printf("Partition table:\n");
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it != NULL; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        printf("  %-10s type=0x%02x subtype=0x%02x offset=0x%06" PRIx32 " size=0x%06" PRIx32 " (%" PRIu32 " KB)\n",
               p->label, p->type, p->subtype, p->address, p->size, p->size / 1024);
    }
    esp_partition_iterator_release(it);
}

static void print_menu(void)
{
    printf("\nCommands:\n");
    printf("  [b] Boot ota_0 (validated)\n");
    printf("  [f] Force-try boot ota_0 (skip app validation -> tests bootloader fallback)\n");
    printf("  [r] Software reset without RTC magic (returns to factory)\n");
    printf("  [i] Print status & menu\n");
    printf("> ");
    fflush(stdout);
}

static void print_status(void)
{
    const esp_app_desc_t *app_desc = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_reset_reason_t reason = esp_reset_reason();
    const uint32_t rtc_val = REG_READ(MULTIBOOT_RTC_REG);

    printf("\n============================================================\n");
    printf(" %s v%s (IDF %s)\n", app_desc->project_name, app_desc->version, app_desc->idf_ver);
    printf("============================================================\n");
    if (running) {
        printf("Running partition : %s @ 0x%06" PRIx32 " (%" PRIu32 " KB)\n",
               running->label, running->address, running->size / 1024);
    }
    printf("Reset reason      : %s (%d)\n", reset_reason_str(reason), (int)reason);
    printf("MULTIBOOT_RTC_REG : 0x%08" PRIx32 " (expected 0x00000000 after bootloader clear)\n", rtc_val);

    print_partitions();

    const esp_partition_t *ota0 = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    if (ota0) {
        esp_app_desc_t ota_desc = {0};
        esp_err_t err = esp_ota_get_partition_description(ota0, &ota_desc);
        if (err == ESP_OK) {
            printf("ota_0 image       : %s v%s (IDF %s)\n",
                   ota_desc.project_name, ota_desc.version, ota_desc.idf_ver);
        } else {
            printf("ota_0 image       : <empty / invalid: %s>\n", esp_err_to_name(err));
        }
    } else {
        printf("ota_0 image       : <partition not found>\n");
    }

    print_menu();
}

static esp_err_t multiboot_launch_ota0(bool skip_validation)
{
    const esp_partition_t *ota0 = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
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
        ESP_LOGI(TAG, "Validated ota_0 image: %s v%s", desc.project_name, desc.version);

        // Update otadata lazily to avoid unnecessary flash wear on repeated boots.
        if (esp_ota_get_boot_partition() != ota0) {
            err = esp_ota_set_boot_partition(ota0);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_set_boot_partition failed (%s)", esp_err_to_name(err));
                return err;
            }
        }
    } else {
        ESP_LOGW(TAG, "Skipping ota_0 validation; bootloader will attempt ota_0 and fall back if invalid");
    }

    ESP_LOGI(TAG, "Writing RTC magic 0x%08" PRIX32 " and restarting into ota_0...",
             (uint32_t)MULTIBOOT_RTC_MAGIC);
    REG_WRITE(MULTIBOOT_RTC_REG, MULTIBOOT_RTC_MAGIC);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
    return ESP_OK;
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    print_status();

    while (true) {
        int ch = getchar();
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        if (ch == '\r' || ch == '\n') {
            continue;
        }

        printf("%c\n", ch);
        switch (ch) {
        case 'b':
        case 'B':
            multiboot_launch_ota0(false);
            print_menu();
            break;
        case 'f':
        case 'F':
            multiboot_launch_ota0(true);
            print_menu();
            break;
        case 'r':
        case 'R':
            ESP_LOGI(TAG, "Restarting without RTC magic (expected to return to factory)...");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(50));
            esp_restart();
            break;
        case 'i':
        case 'I':
            print_status();
            break;
        default:
            printf("Unknown command '%c'\n", ch);
            print_menu();
            break;
        }
    }
}
