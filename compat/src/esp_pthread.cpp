// emu-sdk compat: ESP-IDF's esp_pthread.h (compat/include/esp_pthread.h) on
// the SDK's task::thread_config(), and the calls of FreeRTOS's task.h that
// need no firmware state.
#include "esp_heap_caps.h"
#include "esp_pthread.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "emu/sdk.hpp"

namespace sdk = emu::sdk;

namespace {
// what the core set (esp_pthread_get_cfg() returns it): one for the core,
// as the firmware keeps one per calling task (cores set it from one task)
esp_pthread_cfg_t s_cfg;
bool s_set = false;
} // namespace

extern "C" esp_pthread_cfg_t esp_pthread_get_default_config(void) {
  return esp_pthread_cfg_t{
      .stack_size = CONFIG_PTHREAD_TASK_STACK_SIZE_DEFAULT,
      .prio = CONFIG_PTHREAD_TASK_PRIO_DEFAULT,
      .inherit_cfg = false,
      .thread_name = nullptr,
      .pin_to_core = -1,
      .stack_alloc_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
  };
}

extern "C" esp_err_t esp_pthread_set_cfg(const esp_pthread_cfg_t *cfg) {
  if (!cfg) {
    return ESP_ERR_INVALID_ARG;
  }
  if (cfg->stack_size < PTHREAD_STACK_MIN) {
    return ESP_ERR_INVALID_ARG;
  }
  const sdk::task::ThreadConfig c{
      .size = sizeof(sdk::task::ThreadConfig),
      .name = cfg->thread_name,
      .stack_bytes = static_cast<uint32_t>(cfg->stack_size),
      .priority = static_cast<int32_t>(cfg->prio),
      .cpu = cfg->pin_to_core < 0 || cfg->pin_to_core >= portNUM_PROCESSORS ? -1 : cfg->pin_to_core,
      .stack = (cfg->stack_alloc_caps & MALLOC_CAP_SPIRAM) ? sdk::memory::Kind::Psram : sdk::memory::Kind::Internal,
  };
  if (!sdk::task::thread_config(&c)) {
    return ESP_ERR_INVALID_ARG;
  }
  s_cfg = *cfg;
  s_set = true;
  return ESP_OK;
}

extern "C" esp_err_t esp_pthread_get_cfg(esp_pthread_cfg_t *cfg) {
  if (!s_set) {
    return ESP_ERR_NOT_FOUND;
  }
  *cfg = s_cfg;
  return ESP_OK;
}

extern "C" BaseType_t xPortGetCoreID(void) { return sdk::task::cpu(); }
