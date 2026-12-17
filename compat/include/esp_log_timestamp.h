// emu-sdk compat: ESP-IDF's esp_log_timestamp.h (espp's Logger): milliseconds
// since boot, from the SDK's timer
#pragma once
#include <stdint.h>
#include "esp_timer.h"
#ifdef __cplusplus
extern "C" {
#endif
static inline uint32_t esp_log_timestamp(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static inline uint32_t esp_log_early_timestamp(void) { return esp_log_timestamp(); }
#ifdef __cplusplus
}
#endif
