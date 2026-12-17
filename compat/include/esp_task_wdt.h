// emu-sdk compat: ESP-IDF's esp_task_wdt.h. The firmware owns the task
// watchdog: CONFIG_ESP_TASK_WDT_EN stays unset (sdkconfig.h), so espp's Task
// reports its watchdog calls as not enabled; these are for code that calls
// them anyway (nothing done).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
  uint32_t timeout_ms;
  uint32_t idle_core_mask;
  bool trigger_panic;
} esp_task_wdt_config_t;
static inline esp_err_t esp_task_wdt_init(const esp_task_wdt_config_t *c) { (void)c; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t esp_task_wdt_reconfigure(const esp_task_wdt_config_t *c) { (void)c; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t esp_task_wdt_add(TaskHandle_t t) { (void)t; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t esp_task_wdt_delete(TaskHandle_t t) { (void)t; return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t esp_task_wdt_reset(void) { return ESP_OK; }
static inline esp_err_t esp_task_wdt_status(TaskHandle_t t) { (void)t; return ESP_ERR_INVALID_STATE; }
#ifdef __cplusplus
}
#endif
