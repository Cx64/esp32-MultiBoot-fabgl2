#include "menu_model.h"
#include "sd_storage.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "esp_app_desc.h"
#include "esp_log.h"

static const char *TAG = "menu_parser";

#define MENU_JSON_MAX_BYTES (64U * 1024U)
#define JSON_MAX_DEPTH      16

typedef struct {
    const char *p;
    const char *end;
} json_cursor_t;

static bool is_safe_filename(const char *name)
{
    if (!name || name[0] == '\0' || name[0] == '.') {
        return false;
    }
    if (strlen(name) >= sizeof(((multiboot_entry_t *)0)->file)) {
        return false;
    }
    if (strchr(name, '/') != NULL || strchr(name, '\\') != NULL || strstr(name, "..") != NULL) {
        return false;
    }
    return true;
}

static void safe_str_copy(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strnlen(src, dst_sz - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void copy_stem(char *dst, size_t dst_sz, const char *filename)
{
    if (!dst || dst_sz == 0) {
        return;
    }
    safe_str_copy(dst, dst_sz, filename);
    char *dot = strrchr(dst, '.');
    if (dot != NULL && dot != dst) {
        *dot = '\0';
    }
}

static void build_fw_path(char *out, size_t out_sz, const char *filename)
{
    snprintf(out, out_sz, "%s/%s", MULTIBOOT_FW_DIR, filename);
}

static void json_skip_ws(json_cursor_t *c)
{
    while (c->p < c->end) {
        unsigned char ch = (unsigned char)*c->p;
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            c->p++;
        } else {
            break;
        }
    }
}

static bool json_consume(json_cursor_t *c, char expected)
{
    json_skip_ws(c);
    if (c->p < c->end && *c->p == expected) {
        c->p++;
        return true;
    }
    return false;
}

static int hex_val(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

static bool json_parse_string(json_cursor_t *c, char *out, size_t out_sz)
{
    json_skip_ws(c);
    if (c->p >= c->end || *c->p != '"') {
        return false;
    }
    c->p++;

    size_t pos = 0;
    while (c->p < c->end) {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '"') {
            if (out && out_sz > 0) {
                out[pos] = '\0';
            }
            return true;
        }
        if (ch < 0x20) {
            return false;
        }
        char decoded = (char)ch;
        if (ch == '\\') {
            if (c->p >= c->end) {
                return false;
            }
            char esc = *c->p++;
            switch (esc) {
            case '"':  decoded = '"'; break;
            case '\\': decoded = '\\'; break;
            case '/':  decoded = '/'; break;
            case 'b':  decoded = '\b'; break;
            case 'f':  decoded = '\f'; break;
            case 'n':  decoded = '\n'; break;
            case 'r':  decoded = '\r'; break;
            case 't':  decoded = '\t'; break;
            case 'u': {
                if (c->end - c->p < 4) {
                    return false;
                }
                int h0 = hex_val(c->p[0]);
                int h1 = hex_val(c->p[1]);
                int h2 = hex_val(c->p[2]);
                int h3 = hex_val(c->p[3]);
                if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) {
                    return false;
                }
                uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                c->p += 4;
                decoded = (cp >= 0x20 && cp <= 0x7E) ? (char)cp : '?';
                break;
            }
            default:
                return false;
            }
        }
        if (out && out_sz > 0 && pos + 1 < out_sz) {
            out[pos++] = decoded;
        }
    }
    return false;
}

static bool json_parse_int(json_cursor_t *c, int *out_val)
{
    json_skip_ws(c);
    if (c->p >= c->end) {
        return false;
    }

    const char *start = c->p;
    if (*c->p == '-') {
        c->p++;
    }
    if (c->p >= c->end || !isdigit((unsigned char)*c->p)) {
        c->p = start;
        return false;
    }
    while (c->p < c->end && isdigit((unsigned char)*c->p)) {
        c->p++;
    }

    // Reject fractional/exponent syntax for integer fields, let skip_number handle floats if skipped.
    if (c->p < c->end && (*c->p == '.' || *c->p == 'e' || *c->p == 'E')) {
        c->p = start;
        return false;
    }

    char buf[24];
    size_t len = (size_t)(c->p - start);
    if (len >= sizeof(buf)) {
        len = sizeof(buf) - 1;
    }
    memcpy(buf, start, len);
    buf[len] = '\0';
    if (out_val) {
        *out_val = (int)strtol(buf, NULL, 10);
    }
    return true;
}

static bool json_skip_number(json_cursor_t *c)
{
    json_skip_ws(c);
    if (c->p >= c->end) {
        return false;
    }
    if (*c->p == '-') {
        c->p++;
    }
    if (c->p >= c->end || !isdigit((unsigned char)*c->p)) {
        return false;
    }
    while (c->p < c->end && isdigit((unsigned char)*c->p)) {
        c->p++;
    }
    if (c->p < c->end && *c->p == '.') {
        c->p++;
        if (c->p >= c->end || !isdigit((unsigned char)*c->p)) {
            return false;
        }
        while (c->p < c->end && isdigit((unsigned char)*c->p)) {
            c->p++;
        }
    }
    if (c->p < c->end && (*c->p == 'e' || *c->p == 'E')) {
        c->p++;
        if (c->p < c->end && (*c->p == '+' || *c->p == '-')) {
            c->p++;
        }
        if (c->p >= c->end || !isdigit((unsigned char)*c->p)) {
            return false;
        }
        while (c->p < c->end && isdigit((unsigned char)*c->p)) {
            c->p++;
        }
    }
    return true;
}

static bool json_skip_value(json_cursor_t *c, int depth)
{
    if (depth > JSON_MAX_DEPTH) {
        return false;
    }
    json_skip_ws(c);
    if (c->p >= c->end) {
        return false;
    }

    char ch = *c->p;
    if (ch == '"') {
        return json_parse_string(c, NULL, 0);
    }
    if (ch == '{') {
        c->p++;
        if (json_consume(c, '}')) {
            return true;
        }
        while (true) {
            if (!json_parse_string(c, NULL, 0) || !json_consume(c, ':')) {
                return false;
            }
            if (!json_skip_value(c, depth + 1)) {
                return false;
            }
            if (json_consume(c, '}')) {
                return true;
            }
            if (!json_consume(c, ',')) {
                return false;
            }
        }
    }
    if (ch == '[') {
        c->p++;
        if (json_consume(c, ']')) {
            return true;
        }
        while (true) {
            if (!json_skip_value(c, depth + 1)) {
                return false;
            }
            if (json_consume(c, ']')) {
                return true;
            }
            if (!json_consume(c, ',')) {
                return false;
            }
        }
    }
    if (ch == 't' && (c->end - c->p >= 4) && memcmp(c->p, "true", 4) == 0) {
        c->p += 4;
        return true;
    }
    if (ch == 'f' && (c->end - c->p >= 5) && memcmp(c->p, "false", 5) == 0) {
        c->p += 5;
        return true;
    }
    if (ch == 'n' && (c->end - c->p >= 4) && memcmp(c->p, "null", 4) == 0) {
        c->p += 4;
        return true;
    }
    return json_skip_number(c);
}

static void finalize_json_entry(multiboot_entry_t *entry)
{
    if (!is_safe_filename(entry->file)) {
        entry->available = false;
        entry->file_size = 0;
        return;
    }

    if (entry->name[0] == '\0') {
        safe_str_copy(entry->name, sizeof(entry->name), entry->file);
    }
    if (entry->category[0] == '\0') {
        safe_str_copy(entry->category, sizeof(entry->category), "Other");
    }
    if (entry->id[0] == '\0') {
        copy_stem(entry->id, sizeof(entry->id), entry->file);
    }

    char path[300];
    build_fw_path(path, sizeof(path), entry->file);
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        entry->file_size = (uint32_t)st.st_size;
        entry->available = true;
    } else {
        entry->file_size = 0;
        entry->available = false;
    }
}

static bool json_parse_entry_object(json_cursor_t *c, multiboot_entry_t *entry, int depth)
{
    if (depth > JSON_MAX_DEPTH || !json_consume(c, '{')) {
        return false;
    }
    memset(entry, 0, sizeof(*entry));

    if (json_consume(c, '}')) {
        return true;
    }

    char key[32];
    while (true) {
        if (!json_parse_string(c, key, sizeof(key)) || !json_consume(c, ':')) {
            return false;
        }

        bool ok = false;
        if (strcmp(key, "id") == 0) {
            ok = json_parse_string(c, entry->id, sizeof(entry->id));
        } else if (strcmp(key, "name") == 0) {
            ok = json_parse_string(c, entry->name, sizeof(entry->name));
        } else if (strcmp(key, "category") == 0) {
            ok = json_parse_string(c, entry->category, sizeof(entry->category));
        } else if (strcmp(key, "file") == 0) {
            ok = json_parse_string(c, entry->file, sizeof(entry->file));
        } else if (strcmp(key, "version") == 0) {
            ok = json_parse_string(c, entry->version, sizeof(entry->version));
        } else if (strcmp(key, "description") == 0) {
            ok = json_parse_string(c, entry->description, sizeof(entry->description));
        } else {
            ok = json_skip_value(c, depth + 1);
        }

        if (!ok) {
            return false;
        }
        if (json_consume(c, '}')) {
            return true;
        }
        if (!json_consume(c, ',')) {
            return false;
        }
    }
}

static bool json_parse_entries_array(json_cursor_t *c, multiboot_menu_t *menu, int depth)
{
    if (depth > JSON_MAX_DEPTH || !json_consume(c, '[')) {
        return false;
    }
    if (json_consume(c, ']')) {
        return true;
    }

    while (true) {
        if (menu->count < MULTIBOOT_MAX_ENTRIES) {
            multiboot_entry_t *entry = &menu->entries[menu->count];
            if (!json_parse_entry_object(c, entry, depth + 1)) {
                return false;
            }
            if (is_safe_filename(entry->file)) {
                finalize_json_entry(entry);
                menu->count++;
            } else {
                ESP_LOGW(TAG, "Skipping menu.json entry with invalid file '%s'", entry->file);
            }
        } else {
            if (!json_skip_value(c, depth + 1)) {
                return false;
            }
        }

        if (json_consume(c, ']')) {
            return true;
        }
        if (!json_consume(c, ',')) {
            return false;
        }
    }
}

static bool parse_menu_json_buffer(const char *buf, size_t len, multiboot_menu_t *menu)
{
    json_cursor_t c = {
        .p = buf,
        .end = buf + len,
    };

    if (!json_consume(&c, '{')) {
        return false;
    }
    if (json_consume(&c, '}')) {
        return true;
    }

    char key[32];
    while (true) {
        if (!json_parse_string(&c, key, sizeof(key)) || !json_consume(&c, ':')) {
            return false;
        }

        bool ok = false;
        if (strcmp(key, "default_timeout_sec") == 0) {
            int timeout = MULTIBOOT_DEFAULT_TIMEOUT_SEC;
            ok = json_parse_int(&c, &timeout);
            if (ok) {
                if (timeout < 0) timeout = 0;
                if (timeout > 60) timeout = 60;
                menu->default_timeout_sec = timeout;
            }
        } else if (strcmp(key, "entries") == 0) {
            ok = json_parse_entries_array(&c, menu, 1);
        } else {
            ok = json_skip_value(&c, 1);
        }

        if (!ok) {
            return false;
        }
        if (json_consume(&c, '}')) {
            break;
        }
        if (!json_consume(&c, ',')) {
            return false;
        }
    }

    json_skip_ws(&c);
    return (c.p == c.end);
}

static bool load_from_menu_json(multiboot_menu_t *menu)
{
    struct stat st;
    if (stat(MULTIBOOT_MENU_JSON_PATH, &st) != 0 || !S_ISREG(st.st_mode)) {
        ESP_LOGI(TAG, "menu.json not found at %s; using directory scan fallback", MULTIBOOT_MENU_JSON_PATH);
        return false;
    }
    if (st.st_size <= 0 || (size_t)st.st_size > MENU_JSON_MAX_BYTES) {
        ESP_LOGW(TAG, "menu.json size (%ld B) invalid; using directory scan fallback", (long)st.st_size);
        return false;
    }

    FILE *f = fopen(MULTIBOOT_MENU_JSON_PATH, "rb");
    if (!f) {
        ESP_LOGW(TAG, "Failed to open %s", MULTIBOOT_MENU_JSON_PATH);
        return false;
    }

    size_t size = (size_t)st.st_size;
    char *buf = malloc(size + 1);
    if (!buf) {
        fclose(f);
        ESP_LOGE(TAG, "Out of memory allocating %u B for menu.json", (unsigned)size);
        return false;
    }

    size_t nread = fread(buf, 1, size, f);
    fclose(f);
    buf[nread] = '\0';

    if (nread != size) {
        free(buf);
        ESP_LOGW(TAG, "Short read on menu.json; using fallback");
        return false;
    }

    bool parsed = parse_menu_json_buffer(buf, nread, menu);
    free(buf);

    if (!parsed || menu->count == 0) {
        ESP_LOGW(TAG, "menu.json %s; using directory scan fallback",
                 parsed ? "contained 0 entries" : "is malformed");
        memset(menu, 0, sizeof(*menu));
        menu->default_timeout_sec = MULTIBOOT_DEFAULT_TIMEOUT_SEC;
        return false;
    }

    menu->from_json = true;
    ESP_LOGI(TAG, "Loaded %u entries from %s (timeout=%ds)",
             (unsigned)menu->count, MULTIBOOT_MENU_JSON_PATH, menu->default_timeout_sec);
    return true;
}

static void peek_app_metadata(const char *path, multiboot_entry_t *entry)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return;
    }

    uint8_t hdr[0x20 + sizeof(esp_app_desc_t)];
    size_t n = fread(hdr, 1, sizeof(hdr), f);
    fclose(f);

    if (n < sizeof(hdr) || hdr[0] != 0xE9) {
        return;
    }

    esp_app_desc_t desc;
    memcpy(&desc, hdr + 0x20, sizeof(desc));
    if (desc.magic_word != ESP_APP_DESC_MAGIC_WORD) {
        return;
    }

    desc.project_name[sizeof(desc.project_name) - 1] = '\0';
    desc.version[sizeof(desc.version) - 1] = '\0';

    if (desc.project_name[0] != '\0') {
        safe_str_copy(entry->name, sizeof(entry->name), desc.project_name);
    }
    if (desc.version[0] != '\0') {
        safe_str_copy(entry->version, sizeof(entry->version), desc.version);
    }
}

static int compare_entries(const void *pa, const void *pb)
{
    const multiboot_entry_t *a = (const multiboot_entry_t *)pa;
    const multiboot_entry_t *b = (const multiboot_entry_t *)pb;
    int cmp = strcasecmp(a->name, b->name);
    return (cmp != 0) ? cmp : strcasecmp(a->file, b->file);
}

static esp_err_t scan_firmware_dir(multiboot_menu_t *menu)
{
    DIR *dir = opendir(MULTIBOOT_FW_DIR);
    if (!dir) {
        ESP_LOGW(TAG, "Cannot open firmware directory %s", MULTIBOOT_FW_DIR);
        return ESP_ERR_NOT_FOUND;
    }

    struct dirent *de;
    while ((de = readdir(dir)) != NULL && menu->count < MULTIBOOT_MAX_ENTRIES) {
        const char *fname = de->d_name;
        if (!is_safe_filename(fname)) {
            continue;
        }
        size_t len = strlen(fname);
        if (len <= 4 || strcasecmp(fname + len - 4, ".bin") != 0) {
            continue;
        }

        char path[300];
        build_fw_path(path, sizeof(path), fname);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
            continue;
        }

        multiboot_entry_t *entry = &menu->entries[menu->count];
        memset(entry, 0, sizeof(*entry));
        safe_str_copy(entry->file, sizeof(entry->file), fname);
        copy_stem(entry->id, sizeof(entry->id), fname);
        copy_stem(entry->name, sizeof(entry->name), fname);
        safe_str_copy(entry->category, sizeof(entry->category), "Firmware");
        entry->file_size = (uint32_t)st.st_size;
        entry->available = true;

        peek_app_metadata(path, entry);
        menu->count++;
    }
    closedir(dir);

    if (menu->count > 1) {
        qsort(menu->entries, menu->count, sizeof(menu->entries[0]), compare_entries);
    }

    menu->from_json = false;
    ESP_LOGI(TAG, "Directory scan found %u .bin images in %s",
             (unsigned)menu->count, MULTIBOOT_FW_DIR);
    return ESP_OK;
}

esp_err_t multiboot_menu_load(multiboot_menu_t *menu)
{
    if (!menu) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(menu, 0, sizeof(*menu));
    menu->default_timeout_sec = MULTIBOOT_DEFAULT_TIMEOUT_SEC;

    if (!sd_storage_is_mounted()) {
        return ESP_ERR_INVALID_STATE;
    }

    if (load_from_menu_json(menu)) {
        return ESP_OK;
    }

    return scan_firmware_dir(menu);
}
