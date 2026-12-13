/*
 * Limine/GRUB-style 80x30 VGA text UI + PS/2 keyboard input via FabGL2.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "menu_model.h"
#include "ota_flasher.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VGA_UI_COLS      80
#define VGA_UI_ROWS      30
#define VGA_UI_LIST_ROWS 14

typedef enum {
    UI_KEY_NONE = 0,
    UI_KEY_UP,
    UI_KEY_DOWN,
    UI_KEY_LEFT,
    UI_KEY_RIGHT,
    UI_KEY_PAGE_UP,
    UI_KEY_PAGE_DOWN,
    UI_KEY_HOME,
    UI_KEY_END,
    UI_KEY_TAB,
    UI_KEY_ENTER,
    UI_KEY_ESC,
    UI_KEY_RELOAD,
    UI_KEY_CLEAR_CACHE,
    UI_KEY_BOOT_OTA0,
    UI_KEY_FORCE_OTA0,
    UI_KEY_REBOOT,
    UI_KEY_INFO,
    UI_KEY_ANY_OTHER,
} ui_key_t;

typedef struct {
    const multiboot_menu_t *menu;
    const size_t *filtered_indices;
    size_t filtered_count;
    size_t selected_pos;
    size_t scroll_offset;
    const char * const *categories;
    size_t category_count;
    size_t active_category;
    const multiboot_cache_t *cache;
    bool sd_mounted;
    const char *ota0_summary;
    int countdown_sec;
    const char *status_msg;
    bool status_is_error;
} vga_ui_view_t;

esp_err_t vga_ui_init(void);
void vga_ui_shutdown(void);
ui_key_t vga_ui_poll_ps2_key(int timeout_ms);
void vga_ui_render_menu(const vga_ui_view_t *view);
void vga_ui_render_progress(
    const char *fw_name,
    multiboot_progress_phase_t phase,
    uint32_t done_bytes,
    uint32_t total_bytes);
void vga_ui_render_message(const char *msg, bool is_error);

#ifdef __cplusplus
}
#endif
