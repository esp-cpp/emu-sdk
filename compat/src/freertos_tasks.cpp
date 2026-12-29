// emu-sdk compat: FreeRTOS's task calls (compat/include/freertos/task.h,
// 1.9) on the SDK's tasks, for ports written with them. A task made here is
// an SDK task (emu::sdk::task) whose FreeRTOS handle the port gets; a task's
// notifications are a counting SDK semaphore (made on first use, also for a
// task this did not make: the game's). A task that deletes itself stops and
// is freed by the next call here that can (another task's).
//
// The records are guarded by a spinlock, held for a few instructions only:
// ports suspend their tasks wherever they are (a game's threads, stopped by
// its tick), and a blocking lock held by a suspended task would stop every
// other task's next call here. What waits or allocates (a task's start or
// end, a semaphore's making, give, take) happens outside it.
#include <atomic>
#include <cstdio>
#include <cstring>

#include "emu/sdk.hpp"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace sdk = emu::sdk;

namespace {

struct Rec {
  bool used;
  bool reaping;                  // (being freed: not to be found)
  TaskHandle_t handle;           // FreeRTOS's
  sdk::task::Task *task;         // null: one this did not make
  sdk::sync::Semaphore *notify;  // (made on first use)
  TaskFunction_t fn;
  void *arg;
  std::atomic<bool> ended;       // its function returned, or it deleted itself
};

constexpr int kRecs = 24;
Rec s_recs[kRecs];
sdk::sync::Spinlock s_spin = sdk::sync::kSpinlockFree;

struct Guard {
  Guard() { sdk::sync::critical_enter(&s_spin); }
  ~Guard() { sdk::sync::critical_exit(&s_spin); }
};

uint32_t timeout_us(TickType_t ticks) {
  if (ticks == portMAX_DELAY) {
    return sdk::sync::kForever;
  }
  const uint64_t us = static_cast<uint64_t>(ticks) * (1000000u / configTICK_RATE_HZ);
  return us >= sdk::sync::kForever ? sdk::sync::kForever - 1 : static_cast<uint32_t>(us);
}

// (under the spinlock)
Rec *find(TaskHandle_t h, bool reaping = false) {
  for (auto &r : s_recs) {
    if (r.used && r.reaping == reaping && r.handle == h) {
      return &r;
    }
  }
  return nullptr;
}

// (under the spinlock)
Rec *alloc_rec() {
  for (auto &r : s_recs) {
    if (!r.used) {
      r.used = true;
      r.reaping = false;
      r.handle = nullptr;
      r.task = nullptr;
      r.notify = nullptr;
      r.fn = nullptr;
      r.arg = nullptr;
      r.ended = false;
      return &r;
    }
  }
  return nullptr;
}

// A record taken out of the table (reaping): its task (if this made it) and
// semaphore go, then the record is free again
void release(Rec *r, bool kill) {
  if (r->task) {
    if (kill) {
      sdk::task::kill(r->task);
    } else {
      sdk::task::join(r->task); // (its function returned: join() is quick)
    }
  }
  if (r->notify) {
    sdk::sync::destroy(r->notify);
  }
  Guard g;
  r->used = false;
  r->reaping = false;
}

// the tasks that ended, but not the caller
void reap() {
  const TaskHandle_t self = xTaskGetCurrentTaskHandle();
  Rec *gone[kRecs];
  int n = 0;
  {
    Guard g;
    for (auto &r : s_recs) {
      if (r.used && !r.reaping && r.task && r.ended && r.handle != self) {
        r.reaping = true;
        gone[n++] = &r;
      }
    }
  }
  for (int i = 0; i < n; i++) {
    release(gone[i], true);
  }
}

// a task's notification semaphore, made for it on first use (also for a task
// this did not make)
sdk::sync::Semaphore *notify_of(TaskHandle_t h) {
  {
    Guard g;
    // (also one that is on its way out: vTaskDelete() takes its record out of
    // the table before it has stopped it, and until then it may go to its next
    // wait. It must not make itself a new one, in the middle of which it ends)
    Rec *r = find(h);
    if (!r) {
      r = find(h, true);
    }
    if (r && r->notify) {
      return r->notify;
    }
  }
  sdk::sync::Semaphore *made = sdk::sync::semaphore(0x7FFFFFFF, 0);
  if (!made) {
    return nullptr;
  }
  sdk::sync::Semaphore *use = made;
  bool spare = false;
  {
    Guard g;
    Rec *r = find(h);
    if (!r && (r = alloc_rec())) {
      r->handle = h;
    }
    if (!r) {
      use = nullptr;
      spare = true;
    } else if (r->notify) {
      use = r->notify; // (another call made one meanwhile)
      spare = true;
    } else {
      r->notify = made;
    }
  }
  if (spare) {
    sdk::sync::destroy(made);
  }
  if (!use) {
    printf("[compat] no room for another task (%d)\n", kRecs);
  }
  return use;
}

void trampoline(void *p) {
  auto *r = static_cast<Rec *>(p);
  {
    Guard g;
    r->handle = xTaskGetCurrentTaskHandle(); // (found from its first call on)
  }
  r->fn(r->arg);
  r->ended = true;
}

TaskHandle_t create(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t priority,
                    BaseType_t core, sdk::memory::Kind kind, StackType_t *static_stack = nullptr,
                    StaticTask_t *static_tcb = nullptr) {
  reap();
  sdk::sync::Semaphore *notify = sdk::sync::semaphore(0x7FFFFFFF, 0);
  Rec *r = nullptr;
  {
    Guard g;
    r = alloc_rec();
    if (r) {
      r->fn = fn;
      r->arg = arg;
      r->notify = notify;
    }
  }
  if (!r) {
    printf("[compat] no room for another task (%d)\n", kRecs);
    if (notify) {
      sdk::sync::destroy(notify);
    }
    return nullptr;
  }
  // (the SDK's priorities are relative to the caller's)
  const int32_t rel = static_cast<int32_t>(priority) - static_cast<int32_t>(uxTaskPriorityGet(nullptr));
  const int32_t cpu = core == tskNO_AFFINITY ? -1 : static_cast<int32_t>(core);
  sdk::task::Task *t = static_stack
                           ? sdk::task::start_static(name, trampoline, r, static_stack, stack, static_tcb, rel, cpu)
                           : sdk::task::start(name, trampoline, r, stack, rel, cpu, kind);
  if (!t) {
    if (notify) {
      sdk::sync::destroy(notify);
    }
    Guard g;
    r->used = false;
    return nullptr;
  }
  const auto h = static_cast<TaskHandle_t>(sdk::task::native_handle(t));
  {
    Guard g;
    r->task = t;
    r->handle = h; // (the task may have set it already: the same)
  }
  return h;
}

// the SDK task of a handle this made (null: none)
sdk::task::Task *task_of(TaskHandle_t h) {
  Guard g;
  Rec *r = find(h);
  return r ? r->task : nullptr;
}

} // namespace

extern "C" {

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg,
                                   UBaseType_t priority, TaskHandle_t *created, BaseType_t core) {
  const TaskHandle_t h = create(fn, name, stack_depth, arg, priority, core, sdk::memory::Kind::Internal);
  if (created) {
    *created = h;
  }
  return h ? pdPASS : pdFALSE;
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg, UBaseType_t priority,
                       TaskHandle_t *created) {
  return xTaskCreatePinnedToCore(fn, name, stack_depth, arg, priority, created, tskNO_AFFINITY);
}

BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg,
                                           UBaseType_t priority, TaskHandle_t *created, BaseType_t core,
                                           uint32_t caps) {
  const auto kind = (caps & MALLOC_CAP_SPIRAM) ? sdk::memory::Kind::Psram : sdk::memory::Kind::Internal;
  const TaskHandle_t h = create(fn, name, stack_depth, arg, priority, core, kind);
  if (created) {
    *created = h;
  }
  return h ? pdPASS : pdFALSE;
}

TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg,
                                           UBaseType_t priority, StackType_t *stack, StaticTask_t *tcb,
                                           BaseType_t core) {
  // (on the port's memory: a port may save and restore its tasks' stacks)
  static_assert(sizeof(StaticTask_t) == sdk::task::kTaskControlBytes);
  return create(fn, name, stack_depth, arg, priority, core, sdk::memory::Kind::Psram, stack, tcb);
}

TaskHandle_t xTaskCreateStatic(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg,
                               UBaseType_t priority, StackType_t *stack, StaticTask_t *tcb) {
  return xTaskCreateStaticPinnedToCore(fn, name, stack_depth, arg, priority, stack, tcb, tskNO_AFFINITY);
}

void vTaskDelete(TaskHandle_t task) {
  const TaskHandle_t self = xTaskGetCurrentTaskHandle();
  if (!task || task == self) {
    sdk::task::Task *mine = nullptr;
    {
      Guard g;
      Rec *r = find(self);
      if (r && r->task) {
        r->ended = true;
        mine = r->task;
      }
    }
    if (!mine) {
      printf("[compat] vTaskDelete(NULL) from a task the core did not make: it waits for ever\n");
    }
    // (stopped here: the next task call of another task frees it)
    for (;;) {
      if (mine) {
        sdk::task::suspend(mine);
      } else {
        sdk::timer::sleep_us(1000000);
      }
    }
  }
  Rec *r = nullptr;
  {
    Guard g;
    if ((r = find(task))) {
      r->reaping = true;
    }
  }
  if (r) {
    release(r, !r->ended); // (a task this did not make: its notifications only)
  }
  reap();
}

void vTaskDeleteWithCaps(TaskHandle_t task) { vTaskDelete(task); }

void vTaskSuspend(TaskHandle_t task) {
  sdk::task::Task *t = task_of(task ? task : xTaskGetCurrentTaskHandle());
  if (t) {
    sdk::task::suspend(t);
  } else {
    printf("[compat] vTaskSuspend: not a task of the core's\n");
  }
}

void vTaskResume(TaskHandle_t task) {
  if (sdk::task::Task *t = task_of(task)) {
    sdk::task::resume(t);
  }
}

BaseType_t xTaskDelayUntil(TickType_t *previous_wake, TickType_t increment) {
  const TickType_t target = *previous_wake + increment;
  const TickType_t now = xTaskGetTickCount();
  const int32_t wait = static_cast<int32_t>(target - now);
  *previous_wake = target;
  if (wait > 0) {
    vTaskDelay(static_cast<TickType_t>(wait));
    return pdTRUE;
  }
  return pdFALSE;
}

BaseType_t xTaskNotifyGive(TaskHandle_t task) {
  sdk::sync::Semaphore *s = notify_of(task);
  if (!s) {
    return pdFALSE;
  }
  sdk::sync::give(s);
  return pdPASS;
}

void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *higher_priority_woken) {
  xTaskNotifyGive(task);
  if (higher_priority_woken) {
    *higher_priority_woken = pdFALSE;
  }
}

uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks) {
  sdk::sync::Semaphore *s = notify_of(xTaskGetCurrentTaskHandle());
  if (!s || !sdk::sync::take(s, timeout_us(ticks))) {
    return 0;
  }
  // the count before: the one taken and the ones still there
  uint32_t count = 1;
  while (sdk::sync::take(s, 0)) {
    count++;
  }
  if (!clear_on_exit) {
    for (uint32_t i = 1; i < count; i++) {
      sdk::sync::give(s); // (one taken: the rest stay)
    }
  }
  return count;
}

uint32_t ulTaskNotifyValueClear(TaskHandle_t task, uint32_t) {
  sdk::sync::Semaphore *s = notify_of(task ? task : xTaskGetCurrentTaskHandle());
  uint32_t count = 0;
  while (s && sdk::sync::take(s, 0)) {
    count++;
  }
  return count;
}

UBaseType_t uxTaskGetNumberOfTasks(void) { return 0; }
TaskHandle_t xTaskGetIdleTaskHandleForCore(BaseType_t) { return nullptr; }
void vTaskGetRunTimeStats(char *buffer) {
  if (buffer) {
    buffer[0] = '\0';
  }
}
UBaseType_t uxTaskGetSystemState(TaskStatus_t *, UBaseType_t, uint32_t *total_run_time) {
  if (total_run_time) {
    *total_run_time = 0;
  }
  return 0;
}

void emu_compat_critical_enter(portMUX_TYPE *lock) {
  sdk::sync::critical_enter(reinterpret_cast<sdk::sync::Spinlock *>(lock));
}
void emu_compat_critical_exit(portMUX_TYPE *lock) {
  sdk::sync::critical_exit(reinterpret_cast<sdk::sync::Spinlock *>(lock));
}

} // extern "C"
