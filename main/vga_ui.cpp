#include "vga_ui.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/rtc_io.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp32/ulp.h"
#include "fabgl.h"
#include "fonts/font_8x16.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/sens_reg.h"
#include "soc/soc.h"

static const char *TAG = "vga_ui";

// CP437 box-drawing and indicator glyphs (FONT_8x16 codepage 437)
static constexpr uint8_t CP_D_TL     = 0xC9; // ╔
static constexpr uint8_t CP_D_H      = 0xCD; // ═
static constexpr uint8_t CP_D_TR     = 0xBB; // ╗
static constexpr uint8_t CP_D_V      = 0xBA; // ║
static constexpr uint8_t CP_D_BL     = 0xC8; // ╚
static constexpr uint8_t CP_D_BR     = 0xBC; // ╝
static constexpr uint8_t CP_S_TL     = 0xDA; // ┌
static constexpr uint8_t CP_S_H      = 0xC4; // ─
static constexpr uint8_t CP_S_TR     = 0xBF; // ┐
static constexpr uint8_t CP_S_V      = 0xB3; // │
static constexpr uint8_t CP_S_BL     = 0xC0; // └
static constexpr uint8_t CP_S_BR     = 0xD9; // ┘
static constexpr uint8_t CP_S_ML     = 0xC3; // ├
static constexpr uint8_t CP_S_MR     = 0xB4; // ┤
static constexpr uint8_t CP_BLOCK    = 0xDB; // █
static constexpr uint8_t CP_SHADE    = 0xB0; // ░
static constexpr uint8_t CP_PTR      = 0x10; // ►
static constexpr uint8_t CP_ARROW_UP = 0x1E; // ▲
static constexpr uint8_t CP_ARROW_DN = 0x1F; // ▼

static fabgl::VGATextController s_display;
static uint32_t *s_text_map = nullptr;
static bool s_vga_ready = false;
static bool s_ps2_ready = false;

static inline uint32_t make_cell(uint8_t ch, fabgl::Color bg, fabgl::Color fg, bool bold = false)
{
    fabgl::GlyphOptions opts = {};
    opts.bold = bold ? 1 : 0;
    return GLYPHMAP_ITEM_MAKE(ch, bg, fg, opts);
}

static void put_cell(int row, int col, uint8_t ch, fabgl::Color bg, fabgl::Color fg, bool bold = false)
{
    if (!s_text_map || row < 0 || row >= VGA_UI_ROWS || col < 0 || col >= VGA_UI_COLS) {
        return;
    }
    s_text_map[row * VGA_UI_COLS + col] = make_cell(ch, bg, fg, bold);
}

static void fill_row(int row, fabgl::Color bg, fabgl::Color fg)
{
    if (!s_text_map || row < 0 || row >= VGA_UI_ROWS) {
        return;
    }
    uint32_t cell = make_cell(' ', bg, fg);
    uint32_t *dst = s_text_map + row * VGA_UI_COLS;
    for (int c = 0; c < VGA_UI_COLS; c++) {
        dst[c] = cell;
    }
}

static void clear_screen(fabgl::Color bg, fabgl::Color fg)
{
    for (int r = 0; r < VGA_UI_ROWS; r++) {
        fill_row(r, bg, fg);
    }
}

static void draw_hline(int row, int col_start, int col_end, uint8_t ch, fabgl::Color bg, fabgl::Color fg)
{
    for (int c = col_start; c <= col_end; c++) {
        put_cell(row, c, ch, bg, fg);
    }
}

static void draw_text(int row, int col, int max_len, fabgl::Color bg, fabgl::Color fg, const char *text, bool bold = false)
{
    if (!text || max_len <= 0) {
        return;
    }
    for (int i = 0; i < max_len && text[i] != '\0'; i++) {
        unsigned char raw = (unsigned char)text[i];
        uint8_t ch = (raw >= 0x20 && raw <= 0x7E) ? raw : '?';
        put_cell(row, col + i, ch, bg, fg, bold);
    }
}

static void draw_textf(int row, int col, int max_len, fabgl::Color bg, fabgl::Color fg, bool bold, const char *fmt, ...)
{
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    draw_text(row, col, max_len, bg, fg, buf, bold);
}

static void draw_header(const esp_app_desc_t *app_desc)
{
    const fabgl::Color bg = fabgl::Blue;
    const fabgl::Color border_fg = fabgl::BrightCyan;

    fill_row(0, bg, border_fg);
    fill_row(1, bg, fabgl::BrightWhite);
    fill_row(2, bg, border_fg);

    put_cell(0, 0, CP_D_TL, bg, border_fg);
    draw_hline(0, 1, VGA_UI_COLS - 2, CP_D_H, bg, border_fg);
    put_cell(0, VGA_UI_COLS - 1, CP_D_TR, bg, border_fg);

    put_cell(1, 0, CP_D_V, bg, border_fg);
    draw_textf(1, 2, 42, bg, fabgl::BrightWhite, true, "%s v%s", app_desc->project_name, app_desc->version);
    draw_textf(1, 46, 32, bg, fabgl::BrightYellow, false, "TTGO VGA32 | 4MB | %s", app_desc->idf_ver);
    put_cell(1, VGA_UI_COLS - 1, CP_D_V, bg, border_fg);

    put_cell(2, 0, CP_D_BL, bg, border_fg);
    draw_hline(2, 1, VGA_UI_COLS - 2, CP_D_H, bg, border_fg);
    put_cell(2, VGA_UI_COLS - 1, CP_D_BR, bg, border_fg);
}

static void draw_categories(const vga_ui_view_t *view)
{
    fill_row(3, fabgl::Black, fabgl::White);
    draw_text(3, 1, 11, fabgl::Black, fabgl::BrightCyan, "Category:", true);

    int col = 12;
    for (size_t i = 0; i < view->category_count && col < VGA_UI_COLS - 4; i++) {
        char tab[36];
        snprintf(tab, sizeof(tab), " %s ", view->categories[i]);
        int tab_len = (int)strlen(tab);
        if (col + tab_len >= VGA_UI_COLS - 1) {
            draw_text(3, VGA_UI_COLS - 4, 3, fabgl::Black, fabgl::BrightBlack, "...", false);
            break;
        }
        bool active = (i == view->active_category);
        fabgl::Color bg = active ? fabgl::BrightCyan : fabgl::Black;
        fabgl::Color fg = active ? fabgl::Black : fabgl::White;
        draw_text(3, col, tab_len, bg, fg, tab, active);
        col += tab_len + 1;
    }
}

static void draw_list_frame(const vga_ui_view_t *view)
{
    const fabgl::Color bg = fabgl::Black;
    const fabgl::Color border_fg = fabgl::Cyan;

    // Top border (row 4)
    fill_row(4, bg, border_fg);
    put_cell(4, 0, CP_S_TL, bg, border_fg);
    draw_hline(4, 1, VGA_UI_COLS - 2, CP_S_H, bg, border_fg);
    put_cell(4, VGA_UI_COLS - 1, CP_S_TR, bg, border_fg);

    // Column header (row 5)
    fill_row(5, bg, fabgl::BrightWhite);
    put_cell(5, 0, CP_S_V, bg, border_fg);
    draw_text(5, 3, 75, bg, fabgl::BrightYellow,
              "#  Name                           Category     Version       Size    Status", true);
    put_cell(5, VGA_UI_COLS - 1, CP_S_V, bg, border_fg);

    // Header separator (row 6)
    fill_row(6, bg, border_fg);
    put_cell(6, 0, CP_S_ML, bg, border_fg);
    draw_hline(6, 1, VGA_UI_COLS - 2, CP_S_H, bg, border_fg);
    put_cell(6, VGA_UI_COLS - 1, CP_S_MR, bg, border_fg);

    // List rows (7 .. 20)
    for (size_t r = 0; r < VGA_UI_LIST_ROWS; r++) {
        int row = 7 + (int)r;
        fill_row(row, bg, fabgl::White);
        put_cell(row, 0, CP_S_V, bg, border_fg);
        put_cell(row, VGA_UI_COLS - 1, CP_S_V, bg, border_fg);
    }

    if (!view->sd_mounted) {
        draw_text(13, 18, 44, bg, fabgl::BrightRed, "MicroSD not mounted (/sdcard/firmware)", true);
        draw_text(14, 18, 44, bg, fabgl::Yellow, "Insert FAT32 card and press F5 to reload", false);
    } else if (view->filtered_count == 0) {
        draw_text(13, 21, 38, bg, fabgl::BrightYellow, "No firmware .bin images found", true);
        draw_text(14, 19, 42, bg, fabgl::White, "Place app .bin files in /firmware on SD", false);
    } else {
        for (size_t r = 0; r < VGA_UI_LIST_ROWS; r++) {
            size_t list_pos = view->scroll_offset + r;
            if (list_pos >= view->filtered_count) {
                break;
            }
            size_t menu_idx = view->filtered_indices[list_pos];
            const multiboot_entry_t *e = &view->menu->entries[menu_idx];
            bool selected = (list_pos == view->selected_pos);
            bool cached = e->available && view->cache && view->cache->valid &&
                          strcmp(view->cache->file, e->file) == 0 &&
                          view->cache->size == e->file_size;

            int row = 7 + (int)r;
            fabgl::Color row_bg = selected ? fabgl::BrightCyan : fabgl::Black;
            fabgl::Color row_fg = selected ? fabgl::Black : (e->available ? fabgl::White : fabgl::BrightBlack);

            draw_hline(row, 1, VGA_UI_COLS - 2, ' ', row_bg, row_fg);
            if (selected) {
                put_cell(row, 1, CP_PTR, row_bg, fabgl::Black, true);
            }

            const char *st_label = !e->available ? "!MISSNG" : (cached ? "*CACHED" : " READY ");
            fabgl::Color st_fg = row_fg;
            if (!selected) {
                if (!e->available) {
                    st_fg = fabgl::BrightRed;
                } else if (cached) {
                    st_fg = fabgl::BrightGreen;
                } else {
                    st_fg = fabgl::Cyan;
                }
            }

            draw_textf(row, 3, 68, row_bg, row_fg, selected,
                       "%2u %-30.30s %-12.12s %-11.11s %5" PRIu32 " KB ",
                       (unsigned)(list_pos + 1),
                       e->name,
                       e->category[0] ? e->category : "-",
                       e->version[0] ? e->version : "-",
                       e->file_size / 1024);
            draw_text(row, 71, 7, row_bg, st_fg, st_label, selected || cached);
        }

        if (view->scroll_offset > 0) {
            put_cell(7, VGA_UI_COLS - 1, CP_ARROW_UP, bg, fabgl::BrightYellow, true);
        }
        if (view->scroll_offset + VGA_UI_LIST_ROWS < view->filtered_count) {
            put_cell(7 + VGA_UI_LIST_ROWS - 1, VGA_UI_COLS - 1, CP_ARROW_DN, bg, fabgl::BrightYellow, true);
        }
    }

    // Bottom border (row 21)
    fill_row(21, bg, border_fg);
    put_cell(21, 0, CP_S_BL, bg, border_fg);
    draw_hline(21, 1, VGA_UI_COLS - 2, CP_S_H, bg, border_fg);
    put_cell(21, VGA_UI_COLS - 1, CP_S_BR, bg, border_fg);
}

static void draw_details_and_footer(const vga_ui_view_t *view)
{
    const fabgl::Color bg = fabgl::Black;

    fill_row(22, bg, fabgl::White);
    fill_row(23, bg, fabgl::White);
    fill_row(24, bg, fabgl::White);

    if (view->sd_mounted && view->filtered_count > 0 && view->selected_pos < view->filtered_count) {
        const multiboot_entry_t *e = &view->menu->entries[view->filtered_indices[view->selected_pos]];
        bool cached = e->available && view->cache && view->cache->valid &&
                      strcmp(view->cache->file, e->file) == 0 &&
                      view->cache->size == e->file_size;
        const char *state_str = !e->available ? "MISSING" : (cached ? "CACHED (instant boot)" : "READY (flash to ota_0)");
        fabgl::Color state_fg = !e->available ? fabgl::BrightRed : (cached ? fabgl::BrightGreen : fabgl::BrightCyan);

        draw_text(22, 1, 6, bg, fabgl::BrightBlack, "File:", false);
        draw_textf(22, 7, 34, bg, fabgl::BrightWhite, false, "%-34.34s", e->file);
        draw_text(22, 42, 6, bg, fabgl::BrightBlack, "Mode:", false);
        draw_text(22, 48, 31, bg, state_fg, state_str, true);

        draw_text(23, 1, 6, bg, fabgl::BrightBlack, "Desc:", false);
        draw_text(23, 7, 72, bg, fabgl::White,
                  e->description[0] ? e->description : "(No description provided)", false);
    } else {
        draw_text(22, 1, 40, bg, fabgl::BrightBlack, "File: -", false);
        draw_text(23, 1, 40, bg, fabgl::BrightBlack, "Desc: -", false);
    }

    draw_text(24, 1, 7, bg, fabgl::BrightBlack, "ota_0:", false);
    draw_text(24, 8, 40, bg, fabgl::White, view->ota0_summary ? view->ota0_summary : "-", false);
    if (view->sd_mounted && view->menu) {
        draw_textf(24, 50, 29, bg, fabgl::BrightBlack, false, "Src: %-10s (%u/%u)",
                   view->menu->from_json ? "menu.json" : "dir scan",
                   (unsigned)view->filtered_count,
                   (unsigned)view->menu->count);
    }

    // Separator (row 25)
    fill_row(25, bg, fabgl::BrightBlack);
    draw_hline(25, 0, VGA_UI_COLS - 1, CP_S_H, bg, fabgl::BrightBlack);

    // Status / Countdown row (row 26)
    fill_row(26, bg, fabgl::White);
    if (view->countdown_sec > 0 && view->sd_mounted && view->filtered_count > 0) {
        const multiboot_entry_t *e = &view->menu->entries[view->filtered_indices[view->selected_pos]];
        draw_textf(26, 1, VGA_UI_COLS - 2, bg, fabgl::BrightYellow, true,
                   "Auto-booting '%-.30s' in %ds... (press any key to cancel)",
                   e->name, view->countdown_sec);
    } else if (view->status_msg && view->status_msg[0] != '\0') {
        draw_text(26, 1, VGA_UI_COLS - 2, bg,
                  view->status_is_error ? fabgl::BrightRed : fabgl::BrightGreen,
                  view->status_msg, true);
    } else {
        draw_text(26, 1, VGA_UI_COLS - 2, bg, fabgl::BrightWhite,
                  "Select firmware and press Enter to boot.", false);
    }

    // Secondary NVS cache row (row 27)
    fill_row(27, bg, fabgl::BrightBlack);
    if (view->cache && view->cache->valid) {
        draw_textf(27, 1, VGA_UI_COLS - 2, bg, fabgl::BrightBlack, false,
                   "NVS Cache: %s (%" PRIu32 " B, crc 0x%08" PRIx32 ")",
                   view->cache->file, view->cache->size, view->cache->crc32);
    } else {
        draw_text(27, 1, VGA_UI_COLS - 2, bg, fabgl::BrightBlack, "NVS Cache: <empty>", false);
    }

    // Footer separator & legend (rows 28-29)
    fill_row(28, bg, fabgl::BrightBlack);
    draw_hline(28, 0, VGA_UI_COLS - 1, CP_S_H, bg, fabgl::BrightBlack);

    fill_row(29, fabgl::Blue, fabgl::BrightWhite);
    draw_text(29, 1, VGA_UI_COLS - 2, fabgl::Blue, fabgl::BrightWhite,
              "Up/Dn:Select  Lt/Rt,Tab:Category  Enter:Boot  F5:Reload SD  Del:Clear Cache", true);
}

esp_err_t vga_ui_init(void)
{
    if (!s_text_map) {
        s_text_map = (uint32_t *)heap_caps_calloc(
            VGA_UI_COLS * VGA_UI_ROWS, sizeof(uint32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_text_map) {
            ESP_LOGE(TAG, "Failed to allocate internal DRAM text map");
            return ESP_ERR_NO_MEM;
        }
    }

    clear_screen(fabgl::Black, fabgl::White);

    if (!s_vga_ready) {
        s_display.begin();
        s_display.setFont(&fabgl::FONT_8x16);
        s_display.setResolution();
        s_display.enableCursor(false);
        s_display.setTextMap(s_text_map, VGA_UI_ROWS);
        s_vga_ready = true;
    }

    draw_header(esp_app_get_description());
    draw_text(14, 24, 34, fabgl::Black, fabgl::BrightCyan, "Initializing storage and menu...", true);

    if (!s_ps2_ready) {
        fabgl::PS2Controller::begin(fabgl::PS2Preset::KeyboardPort0, fabgl::KbdMode::CreateVirtualKeysQueue);
        s_ps2_ready = true;
    }

    fabgl::Keyboard *kbd = fabgl::PS2Controller::keyboard();
    ESP_LOGI(TAG, "VGA 80x30 text controller ready (PS/2 keyboard: %s)",
             (kbd && kbd->isKeyboardAvailable()) ? "detected" : "not detected");
    return ESP_OK;
}

void vga_ui_shutdown(void)
{
    if (s_ps2_ready) {
        fabgl::PS2Controller::end();
        s_ps2_ready = false;
    }

    // Stop the running ULP FSM cleanly across SW_CPU_RESET: overwrite FabGL2's
    // ULP program area (0x000..0x1FF) with HALT, wait longer than the max
    // ULP delay (~8.2 ms) so the FSM stops in hardware, then release RTC GPIOs.
    CLEAR_PERI_REG_MASK(RTC_CNTL_STATE0_REG, RTC_CNTL_ULP_CP_SLP_TIMER_EN);
    CLEAR_PERI_REG_MASK(RTC_CNTL_INT_ENA_REG, RTC_CNTL_ULP_CP_INT_ENA);

    const uint32_t halt_word = ((uint32_t)OPCODE_HALT << 28);
    for (int i = 0; i < 0x200; i++) {
        RTC_SLOW_MEM[i] = halt_word;
    }
    vTaskDelay(pdMS_TO_TICKS(15));

    CLEAR_PERI_REG_MASK(SENS_SAR_START_FORCE_REG,
                        SENS_ULP_CP_START_TOP | SENS_ULP_CP_FORCE_START_TOP);
    SET_PERI_REG_MASK(RTC_CNTL_INT_CLR_REG, RTC_CNTL_SAR_INT_CLR);

    rtc_gpio_deinit(GPIO_NUM_32);
    rtc_gpio_deinit(GPIO_NUM_33);
}

ui_key_t vga_ui_poll_ps2_key(int timeout_ms)
{
    if (!s_ps2_ready) {
        return UI_KEY_NONE;
    }
    fabgl::Keyboard *kbd = fabgl::PS2Controller::keyboard();
    if (!kbd) {
        return UI_KEY_NONE;
    }

    int wait_ms = timeout_ms;
    fabgl::VirtualKeyItem item;
    while (kbd->getNextVirtualKey(&item, wait_ms)) {
        wait_ms = 0; // Drain any remaining non-keyDown events immediately
        if (!item.down) {
            continue;
        }
        switch (item.vk) {
        case fabgl::VK_UP:       return UI_KEY_UP;
        case fabgl::VK_DOWN:     return UI_KEY_DOWN;
        case fabgl::VK_LEFT:     return UI_KEY_LEFT;
        case fabgl::VK_RIGHT:    return UI_KEY_RIGHT;
        case fabgl::VK_PAGEUP:   return UI_KEY_PAGE_UP;
        case fabgl::VK_PAGEDOWN: return UI_KEY_PAGE_DOWN;
        case fabgl::VK_HOME:     return UI_KEY_HOME;
        case fabgl::VK_END:      return UI_KEY_END;
        case fabgl::VK_TAB:      return UI_KEY_TAB;
        case fabgl::VK_RETURN:
        case fabgl::VK_KP_ENTER: return UI_KEY_ENTER;
        case fabgl::VK_ESCAPE:   return UI_KEY_ESC;
        case fabgl::VK_F5:       return UI_KEY_RELOAD;
        case fabgl::VK_DELETE:   return UI_KEY_CLEAR_CACHE;
        default:                 return UI_KEY_ANY_OTHER;
        }
    }
    return UI_KEY_NONE;
}

void vga_ui_render_menu(const vga_ui_view_t *view)
{
    if (!s_vga_ready || !view) {
        return;
    }
    draw_header(esp_app_get_description());
    draw_categories(view);
    draw_list_frame(view);
    draw_details_and_footer(view);
}

void vga_ui_render_progress(
    const char *fw_name,
    multiboot_progress_phase_t phase,
    uint32_t done_bytes,
    uint32_t total_bytes)
{
    if (!s_vga_ready) {
        return;
    }

    int pct = (total_bytes > 0) ? (int)(((uint64_t)done_bytes * 100ULL) / total_bytes) : 100;
    if (pct > 100) {
        pct = 100;
    }

    const char *label = (phase == MULTIBOOT_PHASE_VERIFY_CRC) ? "Verify CRC" : "Flashing  ";
    fabgl::Color bar_fg = (phase == MULTIBOOT_PHASE_VERIFY_CRC) ? fabgl::BrightCyan : fabgl::BrightGreen;

    fill_row(26, fabgl::Black, fabgl::White);
    draw_textf(26, 1, 12, fabgl::Black, fabgl::BrightYellow, true, "%s:", label);

    const int bar_col = 14;
    const int bar_width = 40;
    int filled = (pct * bar_width) / 100;
    for (int i = 0; i < bar_width; i++) {
        put_cell(26, bar_col + i, (i < filled) ? CP_BLOCK : CP_SHADE,
                 fabgl::Black, (i < filled) ? bar_fg : fabgl::BrightBlack);
    }

    draw_textf(26, bar_col + bar_width + 1, 24, fabgl::Black, fabgl::BrightWhite, true,
               "%3d%% (%4" PRIu32 "/%4" PRIu32 " KB)",
               pct, done_bytes / 1024, total_bytes / 1024);

    fill_row(27, fabgl::Black, fabgl::White);
    draw_textf(27, 1, VGA_UI_COLS - 2, fabgl::Black, fabgl::BrightCyan, false,
               "Target: %s", fw_name ? fw_name : "-");
}

void vga_ui_render_message(const char *msg, bool is_error)
{
    if (!s_vga_ready) {
        return;
    }
    fill_row(26, fabgl::Black, fabgl::White);
    draw_text(26, 1, VGA_UI_COLS - 2, fabgl::Black,
              is_error ? fabgl::BrightRed : fabgl::BrightGreen,
              msg ? msg : "", true);
}
