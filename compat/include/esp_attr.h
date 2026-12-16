// emu-sdk compat: ESP-IDF's esp_attr.h. What a firmware puts in IRAM / DRAM,
// a core puts in internal RAM as its fast code and data (include/emu/fast.h;
// the loader places them while there is room).
#pragma once
#include <stdbool.h> // (ESP-IDF's esp_attr.h brings these, and ports rely on it)
#include <stdint.h>

#include "emu/fast.h"

#define IRAM_ATTR EMU_SDK_FAST_CODE
#define DRAM_ATTR EMU_SDK_FAST_DATA
#define EXT_RAM_BSS_ATTR
#define EXT_RAM_ATTR
#define WORD_ALIGNED_ATTR __attribute__((aligned(4)))
#define NOINLINE_ATTR __attribute__((noinline))
#define FORCE_INLINE_ATTR static inline __attribute__((always_inline))
