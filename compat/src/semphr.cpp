// emu-sdk compat: FreeRTOS's semphr.h (compat/include/freertos/semphr.h) on
// the SDK's sync service.
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <new>

#include "emu/sdk.hpp"

namespace sync = emu::sdk::sync;

struct emu_compat_semaphore {
  sync::Semaphore *semaphore; // binary / counting
  sync::Mutex *mutex;         // mutex / recursive mutex
  TaskHandle_t holder;        // (1.9) the mutex's, while held
  uint32_t depth;             //   how many times
};

namespace {
uint32_t timeout_us(TickType_t ticks) {
  if (ticks == portMAX_DELAY) {
    return sync::kForever;
  }
  const uint64_t us = static_cast<uint64_t>(ticks) * (1000000u / configTICK_RATE_HZ);
  return us >= sync::kForever ? sync::kForever - 1 : static_cast<uint32_t>(us);
}

SemaphoreHandle_t wrap(sync::Semaphore *s, sync::Mutex *m) {
  if (!s && !m) {
    return nullptr;
  }
  auto *h = new (std::nothrow) emu_compat_semaphore{s, m, nullptr, 0};
  if (!h) {
    if (s) {
      sync::destroy(s);
    }
    if (m) {
      sync::destroy(m);
    }
  }
  return h;
}
} // namespace

extern "C" {

SemaphoreHandle_t xSemaphoreCreateBinary(void) { return wrap(sync::semaphore(1, 0), nullptr); }

SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t initial) {
  return wrap(sync::semaphore(max, initial), nullptr);
}

SemaphoreHandle_t xSemaphoreCreateMutex(void) { return wrap(nullptr, sync::mutex()); }

SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) { return wrap(nullptr, sync::mutex()); }

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks) {
  if (!s) {
    return pdFALSE;
  }
  const bool ok = s->mutex ? sync::lock(s->mutex, timeout_us(ticks)) : sync::take(s->semaphore, timeout_us(ticks));
  if (ok && s->mutex) {
    s->holder = xTaskGetCurrentTaskHandle();
    s->depth++;
  }
  return ok ? pdTRUE : pdFALSE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s) {
  if (!s) {
    return pdFALSE;
  }
  if (s->mutex) {
    if (s->depth && --s->depth == 0) {
      s->holder = nullptr;
    }
    sync::unlock(s->mutex);
  } else {
    sync::give(s->semaphore);
  }
  return pdTRUE;
}

BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t s, TickType_t ticks) { return xSemaphoreTake(s, ticks); }

BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t s) { return xSemaphoreGive(s); }

TaskHandle_t xSemaphoreGetMutexHolder(SemaphoreHandle_t s) { return s && s->mutex ? s->holder : nullptr; }

UBaseType_t uxSemaphoreGetCount(SemaphoreHandle_t s) {
  if (!s) {
    return 0;
  }
  return s->mutex ? (s->depth ? 0 : 1) : sync::count(s->semaphore);
}

void vSemaphoreDelete(SemaphoreHandle_t s) {
  if (!s) {
    return;
  }
  if (s->mutex) {
    sync::destroy(s->mutex);
  } else {
    sync::destroy(s->semaphore);
  }
  delete s;
}

} // extern "C"
