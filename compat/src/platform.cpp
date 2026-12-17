// emu-sdk compat: the C functions the cores' port/ glue calls in a firmware
// (ESP-IDF's heap and timer, the firmwares' shared_memory component, POSIX
// sleeping), on the emulator SDK's services (compat/include has their
// headers).
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>

#include "emu/sdk.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_app_desc.h"
#include "freertos/task.h"
#include "make_color.h"
#include "shared_memory.h"

namespace sdk = emu::sdk;

namespace {

sdk::memory::Kind kind_of(uint32_t caps) {
  if (caps & MALLOC_CAP_SPIRAM) {
    return sdk::memory::Kind::Psram;
  }
  if (caps & (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)) {
    return sdk::memory::Kind::Internal; // (the SDK's: the fast internal RAM first)
  }
  return sdk::memory::Kind::Any;
}

// shared_mem: PSRAM from the SDK's scratch pool (zeroed, freed all at once),
// internal blocks from the SDK's allocator, kept here to free them with it
constexpr int kMaxInternal = 64;
void *s_internal[kMaxInternal];
size_t s_internal_bytes;

size_t align_of(shared_mem_region_t region) {
  return region == SHARED_MEM_CACHE_LINE ? 32 : region == SHARED_MEM_VECTOR ? 16 : 4;
}

} // namespace

extern "C" {

int64_t esp_timer_get_time(void) { return sdk::timer::now_us(); }

// (1.9) the core's description: its build is the core file's (host::core_id)
const esp_app_desc_t *esp_app_get_description(void) {
  static esp_app_desc_t desc;
  static bool made = false;
  if (!made) {
    desc.magic_word = 0xABCD5432;
    snprintf(desc.version, sizeof desc.version, "%08lx", static_cast<unsigned long>(sdk::host::core_id()));
    snprintf(desc.project_name, sizeof desc.project_name, "emu-sdk core");
    uint32_t x = sdk::host::core_id();
    for (size_t i = 0; i < sizeof desc.app_elf_sha256; i++) {
      x = x * 1664525u + 1013904223u; // (spread over the 32 bytes)
      desc.app_elf_sha256[i] = static_cast<uint8_t>(x >> 24);
    }
    made = true;
  }
  return &desc;
}

// (1.9) ESP-IDF's ROM printf and delay
int esp_rom_printf(const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  const int n = vprintf(fmt, args);
  va_end(args);
  return n;
}
void esp_rom_delay_us(uint32_t us) { sdk::timer::sleep_us(us); }

// (1.9) the heap is the firmware's, which checks itself
bool heap_caps_check_integrity_all(bool) { return true; }

// (a cache line: the P4's L2, the larger)
static size_t align_of(uint32_t caps) { return caps & MALLOC_CAP_CACHE_ALIGNED ? 128 : 0; }

void *heap_caps_malloc(size_t size, uint32_t caps) { return sdk::memory::alloc(size, kind_of(caps), align_of(caps)); }

void *heap_caps_calloc(size_t n, size_t size, uint32_t caps) {
  void *p = sdk::memory::alloc(n * size, kind_of(caps), align_of(caps));
  if (p) {
    memset(p, 0, n * size);
  }
  return p;
}

void *heap_caps_realloc(void *ptr, size_t size, uint32_t caps) {
  if (!ptr) {
    return heap_caps_malloc(size, caps);
  }
  if (!size) {
    heap_caps_free(ptr);
    return nullptr;
  }
  return realloc(ptr, size); // (the firmware's: it takes any heap block)
}

void *heap_caps_malloc_prefer(size_t size, size_t num, ...) {
  va_list caps;
  va_start(caps, num);
  void *p = nullptr;
  for (size_t i = 0; i < num && !p; i++) {
    p = heap_caps_malloc(size, va_arg(caps, uint32_t));
  }
  va_end(caps);
  return p;
}

void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps) {
  return sdk::memory::alloc(size, kind_of(caps), alignment);
}

void heap_caps_free(void *ptr) { sdk::memory::free(ptr); }


size_t heap_caps_get_free_size(uint32_t caps) { return sdk::memory::free_bytes(kind_of(caps)); }

size_t heap_caps_get_allocated_size(void *ptr) { return sdk::memory::block_size(ptr); }

size_t heap_caps_get_largest_free_block(uint32_t caps) { return sdk::memory::largest_free(kind_of(caps)); }

void *shared_mem_get_instance(void) { return nullptr; }

void *shared_mem_allocate(const shared_mem_request_t *request) {
  if (!request || !request->size) {
    return nullptr;
  }
  const size_t align = align_of(request->region);
  if (request->storage == SHARED_MEM_INTERNAL) {
    int slot = 0;
    while (slot < kMaxInternal && s_internal[slot]) {
      slot++;
    }
    if (slot == kMaxInternal) {
      return nullptr; // (the caller takes PSRAM then)
    }
    void *p = sdk::memory::alloc(request->size, sdk::memory::Kind::Internal, align);
    if (p) {
      memset(p, 0, request->size);
      s_internal[slot] = p;
      s_internal_bytes += request->size;
    }
    return p;
  }
  auto *p = static_cast<uint8_t *>(sdk::memory::pool_alloc(request->size + align - 1));
  if (!p) {
    return nullptr;
  }
  return reinterpret_cast<void *>((reinterpret_cast<uintptr_t>(p) + align - 1) & ~(uintptr_t)(align - 1));
}

void *shared_malloc(size_t size) { return sdk::memory::pool_alloc(size); }

size_t shared_num_bytes_allocated(void) { return sdk::memory::pool_used() + s_internal_bytes; }

void shared_mem_clear(void) {
  sdk::memory::pool_clear();
  for (auto &p : s_internal) {
    if (p) {
      sdk::memory::free(p);
      p = nullptr;
    }
  }
  s_internal_bytes = 0;
}

shared_mem_stats_t shared_mem_get_stats(void) { return {shared_num_bytes_allocated(), 0}; }

uint16_t make_color(uint8_t r, uint8_t g, uint8_t b) { return sdk::rgb565(r, g, b); }

// FreeRTOS's vTaskDelay(n) wakes at the n-th tick from now: n-1 to n tick
// periods. The SDK's sleep_us() sleeps at least what it is asked (ESP-IDF's
// usleep wakes at the first tick at or after it), so a microsecond past n-1
// periods is FreeRTOS's n-th tick; asking for n periods would wake a tick
// late, every time (a game that sleeps out its frame runs a tick slow). One
// tick: a whole period (shorter waits busy-wait; this may wake a tick late).
void vTaskDelay(TickType_t ticks) {
  constexpr uint32_t tick_us = 1000000u / configTICK_RATE_HZ;
  if (ticks == 0) {
    sdk::task::yield();
  } else if (ticks == 1) {
    sdk::timer::sleep_us(tick_us);
  } else {
    sdk::timer::sleep_us((ticks - 1) * tick_us + 1);
  }
}

TickType_t xTaskGetTickCount(void) {
  return static_cast<TickType_t>(sdk::timer::now_us() / (1000000 / configTICK_RATE_HZ));
}

} // extern "C"
