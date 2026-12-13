/*
 * Milestone 3 Limine-style VGA + PS/2 launcher for esp32-MultiBoot-fabgl2 (factory partition).
 *
 * Initializes 80x30 VGA text mode (VGATextController) and PS/2 keyboard (PS2Controller)
 * alongside UART serial diagnostics, mounts MicroSD (/sdcard), loads /firmware/menu.json
 * (with .bin scan fallback), flashes selected firmware into ota_0 with NVS caching,
 * and performs one-shot RTC handoff to ota_0.
 */
#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_spiffs.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "menu_model.h"
#include "multiboot_rtc.h"
#include "ota_flasher.h"
#include "sd_storage.h"
#include "vga_ui.h"

static const char *TAG = "multiboot";

#define MAX_CATEGORIES 16

typedef struct {
    int last_pct;
    multiboot_progress_phase_t last_phase;
    const char *fw_name;
} dual_progress_ctx_t;

typedef struct {
    multiboot_menu_t *menu;
    multiboot_cache_t cache;
    char ota0_summary[72];
    char category_storage[MAX_CATEGORIES][32];
    const char *categories[MAX_CATEGORIES];
    size_t category_count;
    size_t active_category;
    size_t filtered_indices[MULTIBOOT_MAX_ENTRIES];
    size_t filtered_count;
    size_t selected_pos;
    size_t scroll_offset;
    int countdown_sec;
    int64_t next_tick_us;
    char status_msg[96];
    bool status_is_error;
} ui_state_t;

static void init_console_uart(void)
{
    fflush(stdout);
    fsync(fileno(stdout));
    setvbuf(stdin, NULL, _IONBF, 0);

    uart_vfs_dev_port_set_rx_line_endings(CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_CR);
    uart_vfs_dev_port_set_tx_line_endings(CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_CRLF);

    const uart_config_t uart_config = {
        .baud_rate = CONFIG_ESP_CONSOLE_UART_BAUDRATE,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 256, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(CONFIG_ESP_CONSOLE_UART_NUM, &uart_config));
    uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
}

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

static void refresh_ota0_summary(ui_state_t *st)
{
    const esp_partition_t *ota0 = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    if (!ota0) {
        snprintf(st->ota0_summary, sizeof(st->ota0_summary), "<partition missing>");
        return;
    }
    esp_app_desc_t ota_desc = {0};
    esp_err_t err = esp_ota_get_partition_description(ota0, &ota_desc);
    if (err == ESP_OK) {
        ota_desc.project_name[sizeof(ota_desc.project_name) - 1] = '\0';
        ota_desc.version[sizeof(ota_desc.version) - 1] = '\0';
        const char *vpfx = (ota_desc.version[0] == 'v' || ota_desc.version[0] == 'V' || ota_desc.version[0] == '\0')
                           ? ""
                           : "v";
        snprintf(st->ota0_summary, sizeof(st->ota0_summary), "%s %s%s",
                 ota_desc.project_name, vpfx, ota_desc.version);
    } else {
        snprintf(st->ota0_summary, sizeof(st->ota0_summary), "<empty / invalid>");
    }
}

static void sync_scroll(ui_state_t *st)
{
    if (st->filtered_count == 0) {
        st->selected_pos = 0;
        st->scroll_offset = 0;
        return;
    }
    if (st->selected_pos >= st->filtered_count) {
        st->selected_pos = st->filtered_count - 1;
    }
    if (st->selected_pos < st->scroll_offset) {
        st->scroll_offset = st->selected_pos;
    } else if (st->selected_pos >= st->scroll_offset + VGA_UI_LIST_ROWS) {
        st->scroll_offset = st->selected_pos - VGA_UI_LIST_ROWS + 1;
    }
}

static void apply_category_filter(ui_state_t *st, const char *prefer_file)
{
    const char *cat = st->categories[st->active_category];
    bool all = (st->active_category == 0);

    st->filtered_count = 0;
    size_t preferred_pos = 0;
    bool found_preferred = false;

    for (size_t i = 0; i < st->menu->count; i++) {
        const multiboot_entry_t *e = &st->menu->entries[i];
        const char *ecat = e->category[0] ? e->category : "Other";
        if (!all && strcasecmp(ecat, cat) != 0) {
            continue;
        }
        if (prefer_file && strcmp(e->file, prefer_file) == 0) {
            preferred_pos = st->filtered_count;
            found_preferred = true;
        }
        st->filtered_indices[st->filtered_count++] = i;
    }

    st->selected_pos = found_preferred ? preferred_pos : 0;
    st->scroll_offset = 0;
    sync_scroll(st);
}

static void rebuild_categories(ui_state_t *st)
{
    st->category_count = 1;
    snprintf(st->category_storage[0], sizeof(st->category_storage[0]), "All");
    st->categories[0] = st->category_storage[0];

    for (size_t i = 0; i < st->menu->count && st->category_count < MAX_CATEGORIES; i++) {
        const char *cat = st->menu->entries[i].category[0] ? st->menu->entries[i].category : "Other";
        bool exists = false;
        for (size_t c = 1; c < st->category_count; c++) {
            if (strcasecmp(st->category_storage[c], cat) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            size_t idx = st->category_count++;
            size_t n = strnlen(cat, sizeof(st->category_storage[idx]) - 1);
            memcpy(st->category_storage[idx], cat, n);
            st->category_storage[idx][n] = '\0';
            st->categories[idx] = st->category_storage[idx];
        }
    }
    st->active_category = 0;
}

static void reload_all(ui_state_t *st, bool remount, bool allow_autoboot)
{
    if (remount) {
        sd_storage_unmount();
    }
    if (!sd_storage_is_mounted()) {
        sd_storage_mount();
    }

    if (sd_storage_is_mounted()) {
        multiboot_menu_load(st->menu);
    } else {
        memset(st->menu, 0, sizeof(*st->menu));
        st->menu->default_timeout_sec = MULTIBOOT_DEFAULT_TIMEOUT_SEC;
    }

    multiboot_cache_load(&st->cache);
    refresh_ota0_summary(st);
    rebuild_categories(st);

    const char *prefer = st->cache.valid ? st->cache.file : NULL;
    apply_category_filter(st, prefer);

    st->countdown_sec = 0;
    st->status_is_error = false;

    if (!sd_storage_is_mounted()) {
        snprintf(st->status_msg, sizeof(st->status_msg),
                 "MicroSD not detected. Insert FAT32 card and press F5 (or 'm').");
        st->status_is_error = true;
        return;
    }

    if (st->filtered_count == 0) {
        snprintf(st->status_msg, sizeof(st->status_msg),
                 "No .bin files found in %s.", MULTIBOOT_FW_DIR);
        st->status_is_error = true;
        return;
    }

    if (allow_autoboot && st->cache.valid && st->menu->default_timeout_sec > 0) {
        const multiboot_entry_t *sel = &st->menu->entries[st->filtered_indices[st->selected_pos]];
        if (sel->available && strcmp(sel->file, st->cache.file) == 0 && sel->file_size == st->cache.size) {
            st->countdown_sec = st->menu->default_timeout_sec;
            st->next_tick_us = esp_timer_get_time() + 1000000LL;
        }
    }

    snprintf(st->status_msg, sizeof(st->status_msg),
             "Loaded %u firmware entries (%s).",
             (unsigned)st->menu->count,
             st->menu->from_json ? "menu.json" : "directory scan");
}

static void print_serial_status(const ui_state_t *st)
{
    const esp_app_desc_t *app_desc = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_reset_reason_t reason = esp_reset_reason();

    printf("\n====================================================================\n");
    printf(" %s v%s (IDF %s) [Milestone 3 VGA + PS/2 + Serial]\n",
           app_desc->project_name, app_desc->version, app_desc->idf_ver);
    printf("====================================================================\n");
    if (running) {
        printf("Running partition : %s @ 0x%06" PRIx32 " (%" PRIu32 " KB)\n",
               running->label, running->address, running->size / 1024);
    }
    printf("Reset reason      : %s (%d)\n", reset_reason_str(reason), (int)reason);
    printf("MULTIBOOT_RTC_REG : 0x%08" PRIx32 "\n", (uint32_t)REG_READ(MULTIBOOT_RTC_REG));
    printf("ota_0 image       : %s\n", st->ota0_summary);
    if (st->cache.valid) {
        printf("NVS OTA cache     : %s (%" PRIu32 " B, crc=0x%08" PRIx32 ")\n",
               st->cache.file, st->cache.size, st->cache.crc32);
    } else {
        printf("NVS OTA cache     : <empty>\n");
    }
    printf("MicroSD           : %s (%u entries, source=%s)\n",
           sd_storage_is_mounted() ? "Mounted" : "Not mounted",
           (unsigned)st->menu->count,
           st->menu->from_json ? "menu.json" : "dir scan");
    printf("Serial keys       : Arrows/wsad=Nav, Enter=Boot, Tab=Cat, m=Reload, c=ClearCache, b/f/r/i\n");
    fflush(stdout);
}

static void render_vga(const ui_state_t *st)
{
    vga_ui_view_t view = {
        .menu = st->menu,
        .filtered_indices = st->filtered_indices,
        .filtered_count = st->filtered_count,
        .selected_pos = st->selected_pos,
        .scroll_offset = st->scroll_offset,
        .categories = st->categories,
        .category_count = st->category_count,
        .active_category = st->active_category,
        .cache = &st->cache,
        .sd_mounted = sd_storage_is_mounted(),
        .ota0_summary = st->ota0_summary,
        .countdown_sec = st->countdown_sec,
        .status_msg = st->status_msg,
        .status_is_error = st->status_is_error,
    };
    vga_ui_render_menu(&view);
}

static void dual_progress_cb(
    multiboot_progress_phase_t phase,
    uint32_t done_bytes,
    uint32_t total_bytes,
    void *ctx)
{
    dual_progress_ctx_t *pctx = (dual_progress_ctx_t *)ctx;
    int pct = (total_bytes > 0) ? (int)(((uint64_t)done_bytes * 100ULL) / total_bytes) : 100;
    if (pct > 100) {
        pct = 100;
    }

    if (pctx->last_phase == phase && pct != 100 && (pct - pctx->last_pct) < 2) {
        return;
    }
    pctx->last_phase = phase;
    pctx->last_pct = pct;

    vga_ui_render_progress(pctx->fw_name, phase, done_bytes, total_bytes);

    const char *label = (phase == MULTIBOOT_PHASE_VERIFY_CRC) ? "Verify CRC" : "Flashing  ";
    printf("\r  %s: %3d%% (%" PRIu32 "/%" PRIu32 " KB)",
           label, pct, done_bytes / 1024, total_bytes / 1024);
    if (done_bytes >= total_bytes) {
        printf("\n");
    }
    fflush(stdout);
}

static ui_key_t poll_uart_key(void)
{
    uint8_t ch = 0;
    if (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &ch, 1, 0) <= 0) {
        return UI_KEY_NONE;
    }

    if (ch == 0x1B) {
        uint8_t ch2 = 0;
        if (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &ch2, 1, pdMS_TO_TICKS(15)) <= 0) {
            return UI_KEY_ESC;
        }
        if (ch2 == '[') {
            uint8_t ch3 = 0;
            if (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &ch3, 1, pdMS_TO_TICKS(15)) <= 0) {
                return UI_KEY_ESC;
            }
            switch (ch3) {
            case 'A': return UI_KEY_UP;
            case 'B': return UI_KEY_DOWN;
            case 'C': return UI_KEY_RIGHT;
            case 'D': return UI_KEY_LEFT;
            case 'H': return UI_KEY_HOME;
            case 'F': return UI_KEY_END;
            case '3':
            case '5':
            case '6': {
                uint8_t tilde = 0;
                uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &tilde, 1, pdMS_TO_TICKS(15));
                if (ch3 == '3') return UI_KEY_CLEAR_CACHE;
                if (ch3 == '5') return UI_KEY_PAGE_UP;
                return UI_KEY_PAGE_DOWN;
            }
            default:
                return UI_KEY_ANY_OTHER;
            }
        }
        return UI_KEY_ANY_OTHER;
    }

    switch (ch) {
    case '\r':
    case '\n': return UI_KEY_ENTER;
    case '\t': return UI_KEY_TAB;
    case 0x7F: return UI_KEY_CLEAR_CACHE;
    case 'w':
    case 'W':  return UI_KEY_UP;
    case 's':
    case 'S':  return UI_KEY_DOWN;
    case 'a':
    case 'A':  return UI_KEY_LEFT;
    case 'd':
    case 'D':  return UI_KEY_RIGHT;
    case 'm':
    case 'M':  return UI_KEY_RELOAD;
    case 'c':
    case 'C':  return UI_KEY_CLEAR_CACHE;
    case 'b':
    case 'B':  return UI_KEY_BOOT_OTA0;
    case 'f':
    case 'F':  return UI_KEY_FORCE_OTA0;
    case 'r':
    case 'R':  return UI_KEY_REBOOT;
    case 'i':
    case 'I':  return UI_KEY_INFO;
    default:   return UI_KEY_ANY_OTHER;
    }
}

static void boot_selected_entry(ui_state_t *st)
{
    if (!sd_storage_is_mounted() || st->filtered_count == 0) {
        snprintf(st->status_msg, sizeof(st->status_msg), "No firmware selected.");
        st->status_is_error = true;
        return;
    }

    const multiboot_entry_t *e = &st->menu->entries[st->filtered_indices[st->selected_pos]];
    if (!e->available) {
        snprintf(st->status_msg, sizeof(st->status_msg),
                 "File missing on SD: %s", e->file);
        st->status_is_error = true;
        return;
    }

    ESP_LOGI(TAG, "Launching '%s' (%s, %" PRIu32 " B)", e->name, e->file, e->file_size);
    dual_progress_ctx_t pctx = {
        .last_pct = -1,
        .last_phase = MULTIBOOT_PHASE_VERIFY_CRC,
        .fw_name = e->name,
    };

    multiboot_flash_result_t res = {0};
    esp_err_t err = multiboot_ota_flash_from_sd(e->file, dual_progress_cb, &pctx, &res);
    if (err != ESP_OK) {
        multiboot_cache_load(&st->cache);
        refresh_ota0_summary(st);
        snprintf(st->status_msg, sizeof(st->status_msg),
                 "Flash failed (%s)!", esp_err_to_name(err));
        st->status_is_error = true;
        return;
    }

    char msg[96];
    snprintf(msg, sizeof(msg), "%s (%" PRIu32 " ms) - Rebooting into %s...",
             res.cache_hit ? "Cache HIT" : "Flashed",
             res.elapsed_ms,
             e->name);
    vga_ui_render_message(msg, false);
    printf("%s\n", msg);
    fflush(stdout);

    vga_ui_shutdown();
    err = multiboot_launch_ota0(false);
    vga_ui_init();
    snprintf(st->status_msg, sizeof(st->status_msg), "Launch failed (%s)", esp_err_to_name(err));
    st->status_is_error = true;
}

static void switch_category(ui_state_t *st, int delta)
{
    if (st->category_count <= 1) {
        return;
    }
    const char *cur_file = NULL;
    if (st->filtered_count > 0 && st->selected_pos < st->filtered_count) {
        cur_file = st->menu->entries[st->filtered_indices[st->selected_pos]].file;
    }
    int next = ((int)st->active_category + delta + (int)st->category_count) % (int)st->category_count;
    st->active_category = (size_t)next;
    apply_category_filter(st, cur_file);
}

static void ensure_spiffs_ready(void)
{
    const esp_partition_t *spiffs_part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, NULL);
    if (!spiffs_part) {
        return;
    }

    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/spiffs",
        .partition_label = NULL,
        .max_files = 1,
        .format_if_mount_failed = false,
    };

    if (esp_vfs_spiffs_register(&conf) == ESP_OK) {
        esp_vfs_spiffs_unregister(NULL);
        return;
    }

    ESP_LOGW(TAG, "Shared SPIFFS partition (%" PRIu32 " KB) unformatted; formatting once...",
             spiffs_part->size / 1024);
    vga_ui_render_message("Formatting shared SPIFFS (first boot, ~20s)...", false);

    conf.format_if_mount_failed = true;
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err == ESP_OK) {
        size_t total = 0, used = 0;
        if (esp_spiffs_info(NULL, &total, &used) == ESP_OK) {
            ESP_LOGI(TAG, "Shared SPIFFS formatted: %u bytes total, %u bytes used",
                     (unsigned)total, (unsigned)used);
        }
        esp_vfs_spiffs_unregister(NULL);
    } else {
        ESP_LOGW(TAG, "Shared SPIFFS format failed (%s)", esp_err_to_name(err));
    }
}

void app_main(void)
{
    init_console_uart();

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(vga_ui_init());
    ensure_spiffs_ready();

    ui_state_t *st = calloc(1, sizeof(ui_state_t));
    st->menu = calloc(1, sizeof(multiboot_menu_t));
    if (!st || !st->menu) {
        ESP_LOGE(TAG, "Failed to allocate UI state");
        abort();
    }

    reload_all(st, false, true);
    print_serial_status(st);
    render_vga(st);

    while (true) {
        ui_key_t key = vga_ui_poll_ps2_key(20);
        if (key == UI_KEY_NONE) {
            key = poll_uart_key();
        }

        bool dirty = false;

        if (key != UI_KEY_NONE) {
            if (st->countdown_sec > 0) {
                st->countdown_sec = 0;
                snprintf(st->status_msg, sizeof(st->status_msg), "Auto-boot cancelled.");
                st->status_is_error = false;
                dirty = true;
                if (key == UI_KEY_ESC) {
                    render_vga(st);
                    continue;
                }
            }

            switch (key) {
            case UI_KEY_UP:
                if (st->filtered_count > 0) {
                    st->selected_pos = (st->selected_pos > 0) ? (st->selected_pos - 1) : (st->filtered_count - 1);
                    sync_scroll(st);
                    dirty = true;
                }
                break;
            case UI_KEY_DOWN:
                if (st->filtered_count > 0) {
                    st->selected_pos = (st->selected_pos + 1 < st->filtered_count) ? (st->selected_pos + 1) : 0;
                    sync_scroll(st);
                    dirty = true;
                }
                break;
            case UI_KEY_PAGE_UP:
                if (st->filtered_count > 0) {
                    st->selected_pos = (st->selected_pos >= VGA_UI_LIST_ROWS) ? (st->selected_pos - VGA_UI_LIST_ROWS) : 0;
                    sync_scroll(st);
                    dirty = true;
                }
                break;
            case UI_KEY_PAGE_DOWN:
                if (st->filtered_count > 0) {
                    st->selected_pos += VGA_UI_LIST_ROWS;
                    if (st->selected_pos >= st->filtered_count) {
                        st->selected_pos = st->filtered_count - 1;
                    }
                    sync_scroll(st);
                    dirty = true;
                }
                break;
            case UI_KEY_HOME:
                if (st->filtered_count > 0) {
                    st->selected_pos = 0;
                    sync_scroll(st);
                    dirty = true;
                }
                break;
            case UI_KEY_END:
                if (st->filtered_count > 0) {
                    st->selected_pos = st->filtered_count - 1;
                    sync_scroll(st);
                    dirty = true;
                }
                break;
            case UI_KEY_LEFT:
                switch_category(st, -1);
                dirty = true;
                break;
            case UI_KEY_RIGHT:
            case UI_KEY_TAB:
                switch_category(st, +1);
                dirty = true;
                break;
            case UI_KEY_ENTER:
                boot_selected_entry(st);
                dirty = true;
                break;
            case UI_KEY_RELOAD:
                reload_all(st, true, false);
                print_serial_status(st);
                dirty = true;
                break;
            case UI_KEY_CLEAR_CACHE:
                err = multiboot_cache_clear();
                multiboot_cache_load(&st->cache);
                snprintf(st->status_msg, sizeof(st->status_msg),
                         "NVS cache cleared (%s).", esp_err_to_name(err));
                st->status_is_error = (err != ESP_OK);
                dirty = true;
                break;
            case UI_KEY_BOOT_OTA0:
            case UI_KEY_FORCE_OTA0: {
                bool force = (key == UI_KEY_FORCE_OTA0);
                if (!force) {
                    const esp_partition_t *ota0 = esp_partition_find_first(
                        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
                    esp_app_desc_t desc = {0};
                    esp_err_t v_err = ota0
                                      ? esp_ota_get_partition_description(ota0, &desc)
                                      : ESP_ERR_NOT_FOUND;
                    if (v_err != ESP_OK) {
                        snprintf(st->status_msg, sizeof(st->status_msg),
                                 "ota_0 is empty or invalid (%s).", esp_err_to_name(v_err));
                        st->status_is_error = true;
                        dirty = true;
                        break;
                    }
                }
                vga_ui_shutdown();
                err = multiboot_launch_ota0(force);
                vga_ui_init();
                snprintf(st->status_msg, sizeof(st->status_msg),
                         "ota_0 launch failed (%s).", esp_err_to_name(err));
                st->status_is_error = true;
                dirty = true;
                break;
            }
            case UI_KEY_REBOOT:
                vga_ui_shutdown();
                sd_storage_unmount();
                fflush(stdout);
                uart_wait_tx_idle_polling(CONFIG_ESP_CONSOLE_UART_NUM);
                esp_restart();
                break;
            case UI_KEY_INFO:
                print_serial_status(st);
                break;
            default:
                break;
            }
        }

        if (st->countdown_sec > 0) {
            int64_t now = esp_timer_get_time();
            if (now >= st->next_tick_us) {
                st->countdown_sec--;
                st->next_tick_us += 1000000LL;
                dirty = true;
                if (st->countdown_sec == 0) {
                    boot_selected_entry(st);
                    dirty = true;
                }
            }
        }

        if (dirty) {
            render_vga(st);
        }
    }
}
