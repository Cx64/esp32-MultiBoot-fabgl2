/*
 * Shared RTC handoff register and magic value between the factory MultiBoot
 * launcher and the custom second-stage bootloader.
 *
 * RTC_CNTL_STORE0_REG is reserved and unused by ESP32 ROM and ESP-IDF v6.1.1,
 * avoiding linker address mismatches and ULP/RTC_SLOW_MEM collisions with FabGL2.
 */
#pragma once

#include <stdint.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#define MULTIBOOT_RTC_REG   RTC_CNTL_STORE0_REG
#define MULTIBOOT_RTC_MAGIC 0xFA8B0071UL
