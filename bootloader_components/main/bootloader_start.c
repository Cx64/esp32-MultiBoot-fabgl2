/*
 * Custom second-stage bootloader for esp32-MultiBoot-fabgl2.
 *
 * Always boots the factory partition (MultiBoot menu) unless both:
 *  1) the reset reason is a software reset (RESET_REASON_CPU0_SW / CORE_SW), and
 *  2) MULTIBOOT_RTC_REG holds the one-shot MULTIBOOT_RTC_MAGIC value.
 */
#include <stdbool.h>
#include <inttypes.h>
#if CONFIG_LIBC_NEWLIB
#include <sys/reent.h>
#endif
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_rom_caps.h"
#include "soc/reset_reasons.h"
#include "bootloader_init.h"
#include "bootloader_utility.h"
#include "bootloader_common.h"
#include "multiboot_rtc.h"

ESP_LOG_ATTR_TAG(TAG, "boot");

static int select_partition_number(bootloader_state_t *bs);
static int selected_boot_partition(const bootloader_state_t *bs);

/*
 * We arrive here after the ROM bootloader finished loading this second stage bootloader from flash.
 * The hardware is mostly uninitialized, flash cache is down and the app CPU is in reset.
 * We do have a stack, so we can do the initialization in C.
 */
void __attribute__((noreturn)) call_start_cpu0(void)
{
    // 1. Hardware initialization
    if (bootloader_init() != ESP_OK) {
        bootloader_reset();
    }

#ifdef CONFIG_BOOTLOADER_SKIP_VALIDATE_IN_DEEP_SLEEP
    // If this boot is a wake up from the deep sleep then go to the short way,
    // try to load the application which worked before deep sleep.
    // It skips a lot of checks due to it was done before (while first boot).
    bootloader_utility_load_boot_image_from_deep_sleep();
    // If it is not successful try to load an application as usual.
#endif

    // 2. Select the number of boot partition
    bootloader_state_t bs = {0};
    int boot_index = select_partition_number(&bs);
    if (boot_index == INVALID_INDEX) {
        bootloader_reset();
    }

    // 2.1 Load the TEE image
#if CONFIG_SECURE_ENABLE_TEE
    bootloader_utility_load_tee_image(&bs);
#endif

    // 3. Load the app image for booting
    bootloader_utility_load_boot_image(&bs, boot_index);
}

// Select the number of boot partition
static int select_partition_number(bootloader_state_t *bs)
{
    // 1. Load partition table
    if (!bootloader_utility_load_partition_table(bs)) {
        ESP_LOGE(TAG, "load partition table error!");
        return INVALID_INDEX;
    }

    // 2. Select the number of boot partition
    return selected_boot_partition(bs);
}

/*
 * Selects a boot partition using one-shot RTC handoff + reset reason validation.
 */
static int selected_boot_partition(const bootloader_state_t *bs)
{
    const uint32_t magic = REG_READ(MULTIBOOT_RTC_REG);
    // Unconditionally clear immediately so no stale magic survives crashes or HW resets.
    REG_WRITE(MULTIBOOT_RTC_REG, 0);

    const soc_reset_reason_t reason = esp_rom_get_reset_reason(0);
    // esp_restart() triggers esp_rom_software_reset_cpu(0) -> RESET_REASON_CPU0_SW.
    const bool is_sw_reset = (reason == RESET_REASON_CPU0_SW || reason == RESET_REASON_CORE_SW);

    if (is_sw_reset && (magic == MULTIBOOT_RTC_MAGIC)) {
        if (bs->app_count > 0 && bs->ota[0].size != 0) {
            ESP_LOGI(TAG, "MultiBoot: SW reset (reason=%d) + RTC magic -> booting ota_0", (int)reason);
            return 0;
        }
        ESP_LOGW(TAG, "MultiBoot: ota_0 partition missing or zero-sized, falling back to factory");
    }

    ESP_LOGI(TAG, "MultiBoot: booting factory (reason=%d, magic=0x%08" PRIx32 ")", (int)reason, magic);
    return (bs->factory.size != 0) ? FACTORY_INDEX : INVALID_INDEX;
}

#if CONFIG_LIBC_NEWLIB
// Return global reent struct if any newlib functions are linked to bootloader
struct _reent *__getreent(void)
{
    return _GLOBAL_REENT;
}
#endif
