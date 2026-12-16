// The SDK core's stand-in for ESP-IDF's esp_rom_sys.h: the CPU clock the
// cycle counter counts (the firmwares run the chips at their top speed)
#pragma once
#include <stdint.h>
static inline uint32_t esp_rom_get_cpu_ticks_per_us(void) {
#if defined(__XTENSA__)
  return 240; // ESP32-S3
#else
  return 360; // ESP32-P4
#endif
}
