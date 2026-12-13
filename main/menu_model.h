/*
 * Runtime firmware menu model and loader (/firmware/menu.json + directory fallback).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MULTIBOOT_MAX_ENTRIES         64
#define MULTIBOOT_DEFAULT_TIMEOUT_SEC 20

typedef struct {
    char id[32];
    char name[64];
    char category[32];
    char file[64];
    char version[32];
    char description[128];
    uint32_t file_size;
    bool available;
} multiboot_entry_t;

typedef struct {
    int default_timeout_sec;
    bool from_json;
    size_t count;
    multiboot_entry_t entries[MULTIBOOT_MAX_ENTRIES];
} multiboot_menu_t;

esp_err_t multiboot_menu_load(multiboot_menu_t *menu);

#ifdef __cplusplus
}
#endif
