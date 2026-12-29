// The firmware services of include/emu/sdk.hpp that are the same on every
// ESP-IDF firmware: timer, memory (allocation), console, host (but
// unlocked()), task and sync. A firmware implements the rest (video, audio,
// input, stats, the scratch pool, host::unlocked): its board's. Each of these
// is weak, so a firmware may define its own instead.
//
// Tasks and semaphores a core leaves behind are deleted when it is unloaded
// (release_leftovers(), from the loader): a task still running the core's
// code after the core's pages go would fault.
#include "services.hpp"

#include "emu/loader.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>

#include <unistd.h>

#include "esp_cache.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "multi_heap.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "emu/sdk.hpp"

#define EMU_SDK_WEAK __attribute__((weak))

namespace {
const char *TAG = "emu-sdk";
constexpr int kMaxTasks = 16; // (1.9; 8 before)
constexpr int kMaxSemaphores = 32; // (1.9; 16 before: compat's task notifications)
constexpr int kMaxMutexes = 16;
} // namespace

// the opaque types of sdk.hpp
struct emu::sdk::v1::task::Task {
  TaskHandle_t handle;
  SemaphoreHandle_t done; // given when entry has returned
  task::Entry entry;
  void *arg;
  bool used;
  bool on_core_memory; // (1.9) start_static(): its stack and control block are the core's
  void *own_tcb;       // (1.10) the control block start_static() gave it in place of the core's
};

struct emu::sdk::v1::sync::Semaphore {
  SemaphoreHandle_t handle;
  bool used;
};

struct emu::sdk::v1::sync::Mutex {
  SemaphoreHandle_t handle; // (a recursive mutex)
  bool used;
};

// (1.8) an arena: ESP-IDF's multi_heap over the core's block, with its lock
struct emu::sdk::v1::memory::Arena {
  multi_heap_handle_t heap;
  portMUX_TYPE lock;
  bool used;
};

namespace {
emu::sdk::task::Task s_tasks[kMaxTasks];
emu::sdk::sync::Semaphore s_semaphores[kMaxSemaphores];
emu::sdk::sync::Mutex s_mutexes[kMaxMutexes];
constexpr int kMaxArenas = 8;
emu::sdk::memory::Arena s_arenas[kMaxArenas];
// host::end_game() (1.4): the firmware's cart polls it (loader::game_ended())
std::atomic<bool> s_end_game{false};
portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED; // (the two tables)

void trampoline(void *p) {
  auto *t = static_cast<emu::sdk::task::Task *>(p);
  t->entry(t->arg);
  xSemaphoreGive(t->done);
  // (a task whose stack came with caps cannot delete itself: join() does)
  vTaskSuspend(nullptr);
}

// A semaphore's end: out of its slot first, then freed. Whoever ends it may be a
// task that is stopped in the middle, and what a core left is freed after that:
// then a few bytes are lost, and none is freed twice.
void free_handle(SemaphoreHandle_t &handle) {
  portENTER_CRITICAL(&s_lock);
  const SemaphoreHandle_t h = handle;
  handle = nullptr;
  portEXIT_CRITICAL(&s_lock);
  if (h) {
    vSemaphoreDelete(h);
  }
}

TickType_t ticks(uint32_t us) {
  if (us == emu::sdk::sync::kForever) {
    return portMAX_DELAY;
  }
  constexpr uint32_t tick_us = 1000000 / configTICK_RATE_HZ;
  return static_cast<TickType_t>((us + tick_us - 1) / tick_us);
}

void free_task(emu::sdk::task::Task *t) {
  // (out of its slot first, as a semaphore)
  portENTER_CRITICAL(&s_lock);
  const TaskHandle_t handle = t->handle;
  void *const own_tcb = t->own_tcb;
  t->handle = nullptr;
  t->own_tcb = nullptr;
  portEXIT_CRITICAL(&s_lock);
  if (handle) {
    if (t->on_core_memory) {
      vTaskDelete(handle); // (stopped: its memory is the core's)
      heap_caps_free(own_tcb);
    } else {
      vTaskDeleteWithCaps(handle);
    }
  }
  free_handle(t->done);
  portENTER_CRITICAL(&s_lock);
  t->used = false;
  portEXIT_CRITICAL(&s_lock);
}
} // namespace

namespace emu::sdk {
inline namespace v1 {

namespace timer {
EMU_SDK_WEAK int64_t now_us() noexcept { return esp_timer_get_time(); }
EMU_SDK_WEAK void sleep_us(uint32_t us) noexcept { usleep(us); }
} // namespace timer

namespace memory {
EMU_SDK_WEAK void *alloc(size_t bytes, Kind kind, size_t align) noexcept {
  uint32_t caps = MALLOC_CAP_8BIT;
  switch (kind) {
  case Kind::Psram:
    caps |= MALLOC_CAP_SPIRAM;
    break;
  case Kind::Internal:
    caps |= MALLOC_CAP_INTERNAL;
    break;
  case Kind::Dma:
    caps |= MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    break;
  case Kind::Any:
  default:
    break;
  }
  const auto get = [&](uint32_t c) {
    return align > 4 ? heap_caps_aligned_alloc(align, bytes, c) : heap_caps_malloc(bytes, c);
  };
  if (kind == Kind::Any) { // PSRAM first
    void *p = get(caps | MALLOC_CAP_SPIRAM);
    return p ? p : get(caps);
  }
  if (kind == Kind::Internal) {
    // the fast internal RAM first: the internal heap also hands out the slow
    // RTC / LP SRAM (ESP32-P4: code there runs several times slower), which
    // is not DMA-capable. When the fast one is full PSRAM is better than that:
    // it has the caches before it
    void *p = get(caps | MALLOC_CAP_DMA);
    if (!p) p = get(MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
    return p ? p : get(caps);
  }
  return get(caps);
}
EMU_SDK_WEAK void free(void *p) noexcept { heap_caps_free(p); }

static uint32_t caps_of(Kind kind) {
  switch (kind) {
  case Kind::Psram:
    return MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  case Kind::Internal:
    return MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  case Kind::Dma:
    return MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
  case Kind::Any:
  default:
    return MALLOC_CAP_8BIT;
  }
}
EMU_SDK_WEAK size_t free_bytes(Kind kind) noexcept { return heap_caps_get_free_size(caps_of(kind)); }
EMU_SDK_WEAK size_t largest_free(Kind kind) noexcept { return heap_caps_get_largest_free_block(caps_of(kind)); }
EMU_SDK_WEAK size_t block_size(void *p) noexcept { return p ? heap_caps_get_allocated_size(p) : 0; }
// (1.6) On the ESP32-P4 with memory protection off, PSRAM is executable at
// the address it is written through (as tab5-emu's recompilers run their
// code); elsewhere nothing
#if CONFIG_IDF_TARGET_ESP32P4 && !CONFIG_ESP_SYSTEM_MEMPROT
EMU_SDK_WEAK void *alloc_code(size_t bytes, size_t align) noexcept {
  return heap_caps_aligned_alloc(align < 64 ? 64 : align, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
EMU_SDK_WEAK void sync_code(const void *code, size_t bytes) noexcept {
  if (bytes) {
    // write the new code back from the data cache and drop the range from the
    // caches (the instruction caches included), then this hart's fetches
    esp_cache_msync(const_cast<void *>(code), bytes,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  }
  __asm__ volatile("fence.i" ::: "memory");
}
#else
EMU_SDK_WEAK void *alloc_code(size_t, size_t) noexcept { return nullptr; }
EMU_SDK_WEAK void sync_code(const void *, size_t) noexcept {}
#endif
} // namespace memory

namespace console {
EMU_SDK_WEAK void vprint(Level level, const char *fmt, va_list args) noexcept {
  char line[256];
  vsnprintf(line, sizeof line, fmt, args);
  static constexpr char kLevel[] = "?EWID";
  const auto l = static_cast<uint32_t>(level);
  printf("[core/%c] %s\n", l < sizeof kLevel - 1 ? kLevel[l] : '?', line);
}
EMU_SDK_WEAK void print(Level level, const char *fmt, ...) noexcept {
  va_list args;
  va_start(args, fmt);
  vprint(level, fmt, args);
  va_end(args);
}
} // namespace console

namespace input {
// (a board with haptics defines its own)
EMU_SDK_WEAK void haptic(uint32_t) noexcept {}
// (a board that latches presses defines its own; without: the buttons now)
EMU_SDK_WEAK Buttons buttons_latched() noexcept { return buttons(); }
// (a board with a touch screen defines its own; without: no finger, no touch
// gamepad)
EMU_SDK_WEAK Touch touch(bool) noexcept { return {}; }
EMU_SDK_WEAK Buttons touch_buttons() noexcept { return {0}; }
EMU_SDK_WEAK void touch_pointer_only(bool) noexcept {}
// (1.8: a board with USB host defines its own; without: nothing plugged in)
EMU_SDK_WEAK uint32_t devices() noexcept { return 0; }
EMU_SDK_WEAK Keyboard keyboard() noexcept { return {}; }
EMU_SDK_WEAK Mouse take_mouse() noexcept { return {}; }
EMU_SDK_WEAK Sticks sticks() noexcept { return {}; }
// (1.11) a firmware without its own: no USB gamepad of its own, no touch
// layouts (Custom is the touch gamepad, Pointer touch_pointer_only())
EMU_SDK_WEAK Buttons pad_buttons() noexcept { return {buttons().bits & ~touch_buttons().bits}; }
EMU_SDK_WEAK Pad pad() noexcept { return {}; }
EMU_SDK_WEAK void set_touch_layout(const TouchLayout &) noexcept {}
EMU_SDK_WEAK void set_touch_mode(TouchMode mode) noexcept { touch_pointer_only(mode == TouchMode::Pointer); }
EMU_SDK_WEAK TouchControls touch_controls() noexcept { return {}; }
EMU_SDK_WEAK uint32_t touch_look_percent() noexcept { return 100; }
} // namespace input

namespace host {
EMU_SDK_WEAK void end_game() noexcept { s_end_game = true; }
EMU_SDK_WEAK uint32_t version() noexcept { return kVersion; }
EMU_SDK_WEAK void panic(const char *why) noexcept { esp_system_abort(why); }
EMU_SDK_WEAK void *std_stream(int fd) noexcept {
  return fd == 0 ? stdin : fd == 1 ? stdout : fd == 2 ? stderr : nullptr;
}
} // namespace host

namespace task {
EMU_SDK_WEAK Task *start(const char *name, Entry entry, void *arg, uint32_t stack_bytes, int32_t priority,
                         int32_t cpu) noexcept {
  return start(name, entry, arg, stack_bytes, priority, cpu, memory::Kind::Internal);
}

EMU_SDK_WEAK Task *start(const char *name, Entry entry, void *arg, uint32_t stack_bytes, int32_t priority,
                         int32_t cpu, memory::Kind stack) noexcept {
  if (!entry || cpu >= portNUM_PROCESSORS) {
    return nullptr;
  }
  Task *t = nullptr;
  portENTER_CRITICAL(&s_lock);
  for (auto &slot : s_tasks) {
    if (!slot.used) {
      slot.used = true;
      slot.handle = nullptr; // (as a semaphore's)
      slot.done = nullptr;
      slot.own_tcb = nullptr;
      t = &slot;
      break;
    }
  }
  portEXIT_CRITICAL(&s_lock);
  if (!t) {
    ESP_LOGE(TAG, "no task for %s: a core has at most %d", name ? name : "?", kMaxTasks);
    return nullptr;
  }
  t->entry = entry;
  t->on_core_memory = false;
  t->own_tcb = nullptr;
  t->arg = arg;
  t->done = xSemaphoreCreateBinary();
  // relative to the caller's priority (the game's task), within FreeRTOS's
  const int32_t base = static_cast<int32_t>(uxTaskPriorityGet(nullptr));
  int32_t prio = base + priority;
  prio = prio < 1 ? 1 : prio >= configMAX_PRIORITIES ? configMAX_PRIORITIES - 1 : prio;
  t->handle = nullptr;
  // the stack in the fast internal RAM (not the RTC / LP SRAM: see alloc())
  const auto create = [&](uint32_t caps) {
    return xTaskCreatePinnedToCoreWithCaps(trampoline, name ? name : "core task", stack_bytes, t,
                                           static_cast<UBaseType_t>(prio), &t->handle,
                                           cpu < 0 ? tskNO_AFFINITY : static_cast<BaseType_t>(cpu), caps) == pdPASS;
  };
  // (PSRAM if asked for: a big stack; else the fast internal RAM first, then
  // PSRAM: a slower stack rather than no game. The internal heap's RTC / LP
  // SRAM last: no cache is before it, the SNES's sound ran at a tenth there)
  const bool created = stack == memory::Kind::Psram || stack == memory::Kind::Any
                           ? create(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) ||
                                 (stack == memory::Kind::Any && create(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))
                           : create(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT) ||
                                 create(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) ||
                                 create(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!t->done || !created) {
    free_handle(t->done);
    portENTER_CRITICAL(&s_lock);
    t->used = false;
    portEXIT_CRITICAL(&s_lock);
    return nullptr;
  }
  return t;
}

// (1.9) a task on the core's memory
static_assert(sizeof(StaticTask_t) <= kTaskControlBytes, "kTaskControlBytes: FreeRTOS's StaticTask_t grew");
EMU_SDK_WEAK Task *start_static(const char *name, Entry entry, void *arg, void *stack, uint32_t stack_bytes,
                                void *tcb, int32_t priority, int32_t cpu) noexcept {
  if (!entry || !stack || !stack_bytes || !tcb || !xPortcheckValidStackMem(stack)) {
    ESP_LOGE(TAG, "no task for %s: its stack is in memory FreeRTOS does not take", name ? name : "?");
    return nullptr;
  }
  // (1.10) a control block FreeRTOS does not take (one in the core's own
  // .bss: FreeRTOS wants internal RAM) is replaced by one of the firmware's,
  // freed with the task: what is in it is FreeRTOS's alone
  void *own_tcb = nullptr;
  if (!xPortCheckValidTCBMem(tcb)) {
    own_tcb = heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!own_tcb) {
      ESP_LOGE(TAG, "no task for %s: no internal RAM for its control block", name ? name : "?");
      return nullptr;
    }
    tcb = own_tcb;
  }
  Task *t = nullptr;
  portENTER_CRITICAL(&s_lock);
  for (auto &slot : s_tasks) {
    if (!slot.used) {
      slot.used = true;
      slot.handle = nullptr; // (as a semaphore's)
      slot.done = nullptr;
      slot.own_tcb = nullptr;
      t = &slot;
      break;
    }
  }
  portEXIT_CRITICAL(&s_lock);
  if (!t) {
    ESP_LOGE(TAG, "no task for %s: a core has at most %d", name ? name : "?", kMaxTasks);
    heap_caps_free(own_tcb);
    return nullptr;
  }
  t->entry = entry;
  t->arg = arg;
  t->on_core_memory = true;
  t->own_tcb = own_tcb;
  t->done = xSemaphoreCreateBinary();
  const int32_t base = static_cast<int32_t>(uxTaskPriorityGet(nullptr));
  int32_t prio = base + priority;
  prio = prio < 1 ? 1 : prio >= configMAX_PRIORITIES ? configMAX_PRIORITIES - 1 : prio;
  t->handle = t->done ? xTaskCreateStaticPinnedToCore(trampoline, name ? name : "core task", stack_bytes, t,
                                                      static_cast<UBaseType_t>(prio),
                                                      static_cast<StackType_t *>(stack),
                                                      static_cast<StaticTask_t *>(tcb),
                                                      cpu < 0 ? tskNO_AFFINITY : static_cast<BaseType_t>(cpu))
                      : nullptr;
  if (!t->handle) {
    free_handle(t->done);
    heap_caps_free(own_tcb);
    t->own_tcb = nullptr;
    portENTER_CRITICAL(&s_lock);
    t->used = false;
    portEXIT_CRITICAL(&s_lock);
    return nullptr;
  }
  return t;
}

EMU_SDK_WEAK void join(Task *t) noexcept {
  if (!t || !t->used || !t->handle || !t->done) {
    return;
  }
  xSemaphoreTake(t->done, portMAX_DELAY);
  // (it gave `done` just before suspending itself)
  while (eTaskGetState(t->handle) != eSuspended) {
    vTaskDelay(1);
  }
  free_task(t);
}

EMU_SDK_WEAK void suspend(Task *t) noexcept {
  // (1.9: the caller too; vTaskSuspend(its handle) is then the caller's)
  if (t && t->used && t->handle) {
    vTaskSuspend(t->handle);
  }
}

EMU_SDK_WEAK void resume(Task *t) noexcept {
  // (not one that ended: it suspended itself to be freed by join())
  if (t && t->used && t->handle && t->done && uxSemaphoreGetCount(t->done) == 0) {
    vTaskResume(t->handle);
  }
}

EMU_SDK_WEAK void kill(Task *t) noexcept {
  if (t && t->used && t->handle && t->handle != xTaskGetCurrentTaskHandle()) {
    // (1.9: stopped first, on whichever CPU it runs: then deleted at once,
    // nothing left for the idle task to do with memory the core may free)
    // Told again until it is: a task that runs on the other CPU and is just
    // going to wait for something still does, and that takes it off the list
    // of the suspended again. It is blocked then, and if nothing ends its wait
    // this one had no end either (Metal Gear Solid's rasterizer, done with its
    // last batch: one quit in some twenty hung).
    for (;;) {
      vTaskSuspend(t->handle);
      if (eTaskGetState(t->handle) == eSuspended) {
        break;
      }
      vTaskDelay(1);
    }
    free_task(t);
  }
}

EMU_SDK_WEAK void *native_handle(Task *t) noexcept { return t && t->used ? t->handle : nullptr; }

EMU_SDK_WEAK void yield() noexcept { taskYIELD(); }
EMU_SDK_WEAK int32_t cpu() noexcept { return static_cast<int32_t>(esp_cpu_get_core_id()); }
} // namespace task

namespace video {
// (1.9: a board with a 2D engine defines its own; without: the CPU fills)
EMU_SDK_WEAK bool fill16(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint16_t) noexcept {
  return false;
}
// (1.11) a firmware without its own: no overlays, the frame's own size
EMU_SDK_WEAK Screen screen() noexcept { return {}; }
EMU_SDK_WEAK void display_size(uint32_t, uint32_t) noexcept {}
EMU_SDK_WEAK void overlay_size(uint32_t, uint32_t, int32_t) noexcept {}
EMU_SDK_WEAK void push_frame_overlay(const void *frame, const void *, uint32_t, uint32_t) noexcept {
  push_frame(frame);
}
EMU_SDK_WEAK bool wait_frame(uint32_t timeout_us) noexcept {
  const int64_t until = timer::now_us() + timeout_us;
  while (!frame_slot_free()) {
    if (timer::now_us() >= until) {
      return false;
    }
    timer::sleep_us(500);
  }
  return true;
}
} // namespace video

namespace memory {
// (1.8) arenas
EMU_SDK_WEAK Arena *arena_create(void *block, size_t bytes) noexcept {
  if (!block || bytes < 1024) {
    return nullptr;
  }
  Arena *a = nullptr;
  portENTER_CRITICAL(&s_lock);
  for (auto &slot : s_arenas) {
    if (!slot.used) {
      slot.used = true;
      a = &slot;
      break;
    }
  }
  portEXIT_CRITICAL(&s_lock);
  if (!a) {
    ESP_LOGE(TAG, "no arena: a core has at most %d", kMaxArenas);
    return nullptr;
  }
  a->heap = multi_heap_register(block, bytes);
  if (!a->heap) {
    a->used = false;
    return nullptr;
  }
  a->lock = portMUX_INITIALIZER_UNLOCKED;
  multi_heap_set_lock(a->heap, &a->lock);
  return a;
}
EMU_SDK_WEAK void arena_destroy(Arena *arena) noexcept {
  if (arena && arena->used) {
    arena->heap = nullptr;
    arena->used = false;
  }
}
EMU_SDK_WEAK void *arena_alloc(Arena *arena, size_t bytes, size_t align) noexcept {
  if (!arena || !arena->used) {
    return nullptr;
  }
  return align > 8 ? multi_heap_aligned_alloc(arena->heap, bytes, align) : multi_heap_malloc(arena->heap, bytes);
}
EMU_SDK_WEAK void *arena_realloc(Arena *arena, void *p, size_t bytes) noexcept {
  return arena && arena->used ? multi_heap_realloc(arena->heap, p, bytes) : nullptr;
}
EMU_SDK_WEAK void arena_free(Arena *arena, void *p) noexcept {
  if (arena && arena->used && p) {
    multi_heap_free(arena->heap, p);
  }
}
EMU_SDK_WEAK size_t arena_size(Arena *arena, void *p) noexcept {
  return arena && arena->used && p ? multi_heap_get_allocated_size(arena->heap, p) : 0;
}
EMU_SDK_WEAK ArenaInfo arena_info(Arena *arena) noexcept {
  if (!arena || !arena->used) {
    return {};
  }
  multi_heap_info_t i;
  multi_heap_get_info(arena->heap, &i);
  return {static_cast<uint32_t>(i.total_free_bytes), static_cast<uint32_t>(i.largest_free_block),
          static_cast<uint32_t>(i.minimum_free_bytes), static_cast<uint32_t>(i.total_allocated_bytes),
          static_cast<uint32_t>(i.allocated_blocks)};
}
EMU_SDK_WEAK size_t arena_free_bytes(Arena *arena) noexcept {
  return arena && arena->used ? multi_heap_free_size(arena->heap) : 0;
}
} // namespace memory

namespace sync {
// (1.9) a spinlock is a portMUX_TYPE
static_assert(sizeof(Spinlock) == sizeof(portMUX_TYPE) && offsetof(Spinlock, count) == offsetof(portMUX_TYPE, count));
EMU_SDK_WEAK void critical_enter(Spinlock *lock) noexcept { portENTER_CRITICAL(reinterpret_cast<portMUX_TYPE *>(lock)); }
EMU_SDK_WEAK void critical_exit(Spinlock *lock) noexcept { portEXIT_CRITICAL(reinterpret_cast<portMUX_TYPE *>(lock)); }
EMU_SDK_WEAK Semaphore *semaphore(uint32_t max, uint32_t initial) noexcept {
  if (max == 0 || initial > max) {
    return nullptr;
  }
  Semaphore *s = nullptr;
  portENTER_CRITICAL(&s_lock);
  for (auto &slot : s_semaphores) {
    if (!slot.used) {
      slot.used = true;
      slot.handle = nullptr; // (not the one before's: its maker may be stopped right here, and release_leftovers() frees it)
      s = &slot;
      break;
    }
  }
  portEXIT_CRITICAL(&s_lock);
  if (!s) {
    ESP_LOGE(TAG, "no semaphore: a core has at most %d", kMaxSemaphores);
    return nullptr;
  }
  s->handle = max == 1 ? xSemaphoreCreateBinary() : xSemaphoreCreateCounting(max, initial);
  if (s->handle && max == 1 && initial) {
    xSemaphoreGive(s->handle);
  }
  if (!s->handle) {
    portENTER_CRITICAL(&s_lock);
    s->used = false;
    portEXIT_CRITICAL(&s_lock);
    return nullptr;
  }
  return s;
}
EMU_SDK_WEAK void give(Semaphore *s) noexcept {
  if (s && s->used && s->handle) {
    xSemaphoreGive(s->handle);
  }
}
EMU_SDK_WEAK bool take(Semaphore *s, uint32_t timeout_us) noexcept {
  return s && s->used && s->handle && xSemaphoreTake(s->handle, ticks(timeout_us)) == pdTRUE;
}
EMU_SDK_WEAK uint32_t count(Semaphore *s) noexcept {
  return s && s->used && s->handle ? static_cast<uint32_t>(uxSemaphoreGetCount(s->handle)) : 0;
}
EMU_SDK_WEAK void destroy(Semaphore *s) noexcept {
  if (!s || !s->used) {
    return;
  }
  free_handle(s->handle);
  portENTER_CRITICAL(&s_lock);
  s->used = false;
  portEXIT_CRITICAL(&s_lock);
}

EMU_SDK_WEAK Mutex *mutex() noexcept {
  Mutex *m = nullptr;
  portENTER_CRITICAL(&s_lock);
  for (auto &slot : s_mutexes) {
    if (!slot.used) {
      slot.used = true;
      slot.handle = nullptr; // (as a semaphore's)
      m = &slot;
      break;
    }
  }
  portEXIT_CRITICAL(&s_lock);
  if (!m) {
    ESP_LOGE(TAG, "no mutex: a core has at most %d", kMaxMutexes);
    return nullptr;
  }
  m->handle = xSemaphoreCreateRecursiveMutex();
  if (!m->handle) {
    portENTER_CRITICAL(&s_lock);
    m->used = false;
    portEXIT_CRITICAL(&s_lock);
    return nullptr;
  }
  return m;
}
EMU_SDK_WEAK bool lock(Mutex *m, uint32_t timeout_us) noexcept {
  return m && m->used && m->handle && xSemaphoreTakeRecursive(m->handle, ticks(timeout_us)) == pdTRUE;
}
EMU_SDK_WEAK void unlock(Mutex *m) noexcept {
  if (m && m->used && m->handle) {
    xSemaphoreGiveRecursive(m->handle);
  }
}
EMU_SDK_WEAK void destroy(Mutex *m) noexcept {
  if (!m || !m->used) {
    return;
  }
  free_handle(m->handle);
  portENTER_CRITICAL(&s_lock);
  m->used = false;
  portEXIT_CRITICAL(&s_lock);
}
} // namespace sync

} // namespace v1
} // namespace emu::sdk

namespace emu::sdk::services {

void clear_game_ended() { s_end_game = false; }

bool is_core_task(void *task) {
  for (const auto &t : s_tasks) {
    if (t.used && t.handle == task) {
      return true;
    }
  }
  return false;
}

void release_leftovers(const char *core) {
  // (threads first: one may be waiting on a task's semaphore)
  release_threads(core);
  clear_game_ended();
  int tasks = 0, semaphores = 0;
  for (auto &t : s_tasks) {
    if (t.used) {
      tasks++;
      free_task(&t); // (whatever it runs: the core's code goes next)
    }
  }
  for (auto &s : s_semaphores) {
    if (s.used) {
      semaphores++;
      emu::sdk::sync::destroy(&s);
    }
  }
  for (auto &m : s_mutexes) {
    if (m.used) {
      semaphores++;
      emu::sdk::sync::destroy(&m);
    }
  }
  // (arenas: nothing to free, their blocks were the core's)
  for (auto &a : s_arenas) {
    a.used = false;
  }
  if (tasks || semaphores) {
    ESP_LOGE(TAG, "%s: deleted %d task(s) and %d semaphore(s) it left (a core must end its tasks in stop())", core,
             tasks, semaphores);
  }
}

} // namespace emu::sdk::services

namespace emu::sdk::loader {
bool game_ended() { return s_end_game.exchange(false); }
} // namespace emu::sdk::loader
