// emu-sdk compat: the C functions the cores' port/ glue calls in a firmware
// (ESP-IDF's heap and timer, the firmwares' shared_memory component, POSIX
// sleeping), on the emulator SDK's services (compat/include has their
// headers).
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <ctime>

#include "emu/sdk.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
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

void *heap_caps_malloc(size_t size, uint32_t caps) { return sdk::memory::alloc(size, kind_of(caps), 0); }

void *heap_caps_calloc(size_t n, size_t size, uint32_t caps) {
  void *p = sdk::memory::alloc(n * size, kind_of(caps), 0);
  if (p) {
    memset(p, 0, n * size);
  }
  return p;
}

void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps) {
  return sdk::memory::alloc(size, kind_of(caps), alignment);
}

void heap_caps_free(void *ptr) { sdk::memory::free(ptr); }


size_t heap_caps_get_free_size(uint32_t caps) { return sdk::memory::free_bytes(kind_of(caps)); }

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

void vTaskDelay(TickType_t ticks) { sdk::timer::sleep_us(ticks * (1000000u / configTICK_RATE_HZ)); }

TickType_t xTaskGetTickCount(void) {
  return static_cast<TickType_t>(sdk::timer::now_us() / (1000000 / configTICK_RATE_HZ));
}

// std::this_thread::sleep_for (libstdc++) sleeps with nanosleep, which the
// firmware does not export: the SDK's sleep_us
int nanosleep(const struct timespec *req, struct timespec *rem) {
  if (!req || req->tv_nsec < 0 || req->tv_nsec >= 1000000000L || req->tv_sec < 0) {
    errno = EINVAL;
    return -1;
  }
  uint64_t us = static_cast<uint64_t>(req->tv_sec) * 1000000u + static_cast<uint64_t>(req->tv_nsec + 999) / 1000;
  while (us) {
    const uint32_t chunk = us > 1000000000u ? 1000000000u : static_cast<uint32_t>(us);
    sdk::timer::sleep_us(chunk);
    us -= chunk;
  }
  if (rem) {
    rem->tv_sec = 0;
    rem->tv_nsec = 0;
  }
  return 0;
}

} // extern "C"
