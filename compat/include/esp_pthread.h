// emu-sdk compat: ESP-IDF's esp_pthread.h: the name, stack, priority and CPU
// of the calling thread's next threads (std::thread, pthread_create,
// espp::Task), on the SDK's task::thread_config() (compat/src/esp_pthread.cpp).
// As ESP-IDF's: it stays for every thread the caller starts until set again.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>
#include "esp_err.h"
#ifndef PTHREAD_STACK_MIN
#define PTHREAD_STACK_MIN 768
#endif
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
  size_t stack_size;         ///< bytes
  size_t prio;               ///< FreeRTOS priority (clamped to the firmware's range)
  bool inherit_cfg;          ///< (ignored: a thread's threads get the firmware's defaults)
  const char *thread_name;   ///< null: "pthread"
  int pin_to_core;           ///< 0 or 1; -1 either
  uint32_t stack_alloc_caps; ///< MALLOC_CAP_SPIRAM: a PSRAM stack; else internal RAM
} esp_pthread_cfg_t;
/// The firmware's: 3 KB of internal RAM, priority 5, either CPU
esp_pthread_cfg_t esp_pthread_get_default_config(void);
esp_err_t esp_pthread_set_cfg(const esp_pthread_cfg_t *cfg);
/// ESP_ERR_NOT_FOUND if the caller never set one
esp_err_t esp_pthread_get_cfg(esp_pthread_cfg_t *cfg);
static inline esp_err_t esp_pthread_init(void) { return ESP_OK; }
#ifdef __cplusplus
}
#endif
