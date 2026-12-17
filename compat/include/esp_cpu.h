// The SDK core's stand-in for ESP-IDF's esp_cpu.h: the CPU's cycle counter
// (an instruction: no firmware service needed)
#pragma once
#include <stdint.h>
#include "esp_attr.h" // (as ESP-IDF's)
static inline uint32_t esp_cpu_get_cycle_count(void) {
  uint32_t c;
#if defined(__XTENSA__)
  __asm__ volatile("rsr %0, ccount" : "=a"(c));
#else
  __asm__ volatile("rdcycle %0" : "=r"(c));
#endif
  return c;
}
/// (1.9) the CPU the caller runs on (0 or 1)
static inline int esp_cpu_get_core_id(void) {
#if defined(__XTENSA__)
  uint32_t prid;
  __asm__ volatile("rsr.prid %0" : "=a"(prid));
  return (prid >> 13) & 1;
#else
  uint32_t hart;
  __asm__ volatile("csrr %0, mhartid" : "=r"(hart));
  return (int)hart;
#endif
}
