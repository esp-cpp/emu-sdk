// emu-sdk compat: ESP-IDF's esp_memory_utils.h (1.9): where a pointer is,
// from the chip's memory map (a core's own .bss is in the core window: PSRAM)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#if defined(__riscv) // ESP32-P4
static inline bool esp_ptr_in_dram(const void *p) {
  return (intptr_t)p >= 0x4FF00000 && (intptr_t)p < 0x4FFC0000;
}
static inline bool esp_ptr_external_ram(const void *p) {
  return (intptr_t)p >= 0x48000000 && (intptr_t)p < 0x4C000000;
}
static inline bool esp_ptr_in_spm(const void *p) {
  return (intptr_t)p >= 0x30100000 && (intptr_t)p < 0x30102000;
}
#else // ESP32-S3
static inline bool esp_ptr_in_dram(const void *p) {
  return (intptr_t)p >= 0x3FC88000 && (intptr_t)p < 0x3FD00000;
}
static inline bool esp_ptr_external_ram(const void *p) {
  return (intptr_t)p >= 0x3C000000 && (intptr_t)p < 0x3E000000;
}
static inline bool esp_ptr_in_spm(const void *p) {
  (void)p;
  return false;
}
#endif
static inline bool esp_ptr_internal(const void *p) { return esp_ptr_in_dram(p); }
#ifdef __cplusplus
}
#endif
