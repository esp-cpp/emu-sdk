// emu-sdk compat: ESP-IDF's esp_timer calls (1.9) on the SDK: a timer is a
// task of its own (made with it, ended by esp_timer_delete()) that sleeps to
// its deadline on the SDK's clock and runs the callback there, as ESP-IDF's
// timer task would (at its priority, 22).
#include "esp_timer.h"

#include <atomic>
#include <new>

#include "emu/sdk.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace sdk = emu::sdk;

struct esp_timer {
  esp_timer_cb_t callback;
  void *arg;
  sdk::task::Task *task;
  sdk::sync::Semaphore *wake;
  std::atomic<int64_t> next_us{0};
  std::atomic<uint64_t> period_us{0}; // (0: once)
  std::atomic<bool> armed{false};
  std::atomic<bool> quit{false};
};

namespace {
void timer_task(void *p) {
  auto *t = static_cast<esp_timer *>(p);
  while (!t->quit) {
    if (!t->armed) {
      sdk::sync::take(t->wake, sdk::sync::kForever);
      continue;
    }
    const int64_t wait = t->next_us - sdk::timer::now_us();
    if (wait > 0) {
      // (in steps: a stop or a new start is seen meanwhile)
      sdk::sync::take(t->wake, static_cast<uint32_t>(wait > 10000 ? 10000 : wait));
      continue;
    }
    const uint64_t period = t->period_us;
    if (period) {
      t->next_us += period;
      if (t->next_us < sdk::timer::now_us()) {
        t->next_us = sdk::timer::now_us() + period; // (behind: no burst of catch-up calls)
      }
    } else {
      t->armed = false;
    }
    t->callback(t->arg);
  }
}
} // namespace

extern "C" {

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out) {
  if (!args || !args->callback || !out) {
    return ESP_ERR_INVALID_ARG;
  }
  auto *t = new (std::nothrow) esp_timer;
  if (!t) {
    return ESP_ERR_NO_MEM;
  }
  t->callback = args->callback;
  t->arg = args->arg;
  t->wake = sdk::sync::semaphore(1, 0);
  const int32_t rel = 22 - static_cast<int32_t>(uxTaskPriorityGet(nullptr));
  t->task = t->wake ? sdk::task::start(args->name ? args->name : "esp_timer", timer_task, t, 4096, rel, -1,
                                       sdk::memory::Kind::Psram)
                    : nullptr;
  if (!t->task) {
    if (t->wake) {
      sdk::sync::destroy(t->wake);
    }
    delete t;
    return ESP_ERR_NO_MEM;
  }
  *out = t;
  return ESP_OK;
}

static esp_err_t start(esp_timer_handle_t t, uint64_t us, uint64_t period) {
  if (!t) {
    return ESP_ERR_INVALID_ARG;
  }
  if (t->armed) {
    return ESP_ERR_INVALID_STATE;
  }
  t->period_us = period;
  t->next_us = sdk::timer::now_us() + static_cast<int64_t>(us);
  t->armed = true;
  sdk::sync::give(t->wake);
  return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us) { return start(timer, timeout_us, 0); }

esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period_us) {
  return start(timer, period_us, period_us);
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer) {
  if (!timer) {
    return ESP_ERR_INVALID_ARG;
  }
  if (!timer->armed) {
    return ESP_ERR_INVALID_STATE;
  }
  timer->armed = false;
  sdk::sync::give(timer->wake);
  return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t timer) {
  if (!timer) {
    return ESP_ERR_INVALID_ARG;
  }
  timer->armed = false;
  timer->quit = true;
  sdk::sync::give(timer->wake);
  sdk::task::join(timer->task);
  sdk::sync::destroy(timer->wake);
  delete timer;
  return ESP_OK;
}

bool esp_timer_is_active(esp_timer_handle_t timer) { return timer && timer->armed; }

} // extern "C"
