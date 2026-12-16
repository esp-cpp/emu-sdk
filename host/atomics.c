// The atomic operations a core calls as library functions (abi/libc.abi):
// on the ESP32-S3 every size (cores build with -mdisable-hardware-atomics,
// as the firmware does: its compare-and-swap does not work on PSRAM, where
// a core's memory is), on both chips the 8-byte ones and the generic ones.
//
// The firmware's export table names these for them (emu_sdk_<the name>), not
// ESP-IDF's own: those are always in IRAM (esp_libc.lf: stdatomic noflash),
// and exporting them would cost the firmware ~9 KB of internal RAM on the
// S3 for functions it may never call itself. These run from flash, under one
// spinlock: a core's atomics only ever touch the core's own memory, which
// nothing updates with a hardware atomic, so one lock for all is consistent.
// (Code that runs from flash cannot run while the cache is off; a core's
// code never does either.)
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

#define LOCK() portENTER_CRITICAL_SAFE(&s_lock)
#define UNLOCK() portEXIT_CRITICAL_SAFE(&s_lock)

// one read-modify-write: `expr` computes the new value from `old` and `val`
#define RMW(name, type, expr, result)                                                                                \
  type name(volatile void *ptr, type val, int memorder) {                                                            \
    (void)memorder;                                                                                                  \
    volatile type *p = (volatile type *)ptr;                                                                         \
    LOCK();                                                                                                          \
    const type old = *p;                                                                                             \
    const type now = (type)(expr);                                                                                   \
    *p = now;                                                                                                        \
    UNLOCK();                                                                                                        \
    return result;                                                                                                   \
  }
// the same, as the __sync_ builtins call it (no memory order)
#define SYNC_RMW(name, type, expr, result)                                                                           \
  type name(volatile void *ptr, type val) {                                                                          \
    volatile type *p = (volatile type *)ptr;                                                                         \
    LOCK();                                                                                                          \
    const type old = *p;                                                                                             \
    const type now = (type)(expr);                                                                                   \
    *p = now;                                                                                                        \
    UNLOCK();                                                                                                        \
    return result;                                                                                                   \
  }

#define OPS(n, type, op, expr)                                                                                       \
  RMW(emu_sdk_atomic_fetch_##op##_##n, type, expr, old)                                                              \
  RMW(emu_sdk_atomic_##op##_fetch_##n, type, expr, now)                                                              \
  SYNC_RMW(emu_sdk_sync_fetch_and_##op##_##n, type, expr, old)                                                       \
  SYNC_RMW(emu_sdk_sync_##op##_and_fetch_##n, type, expr, now)

// A load of an aligned object up to 4 bytes is one access, atomic as it is:
// it sees a locked operation's value before or after, never half of it. So
// those need no lock (a core may spin on one: the Genesis sound unit does);
// only a barrier. 8 bytes are two accesses: locked.
#if defined(__XTENSA__)
#define FENCE() __asm__ volatile("memw" ::: "memory")
#else
#define FENCE() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif
#define LOAD(n, type)                                                                                                \
  type emu_sdk_atomic_load_##n(const volatile void *ptr, int memorder) {                                             \
    (void)memorder;                                                                                                  \
    FENCE();                                                                                                         \
    const type v = *(const volatile type *)ptr;                                                                      \
    FENCE();                                                                                                         \
    return v;                                                                                                        \
  }
#define LOCKED_LOAD(n, type)                                                                                         \
  type emu_sdk_atomic_load_##n(const volatile void *ptr, int memorder) {                                             \
    (void)memorder;                                                                                                  \
    LOCK();                                                                                                          \
    const type v = *(const volatile type *)ptr;                                                                      \
    UNLOCK();                                                                                                        \
    return v;                                                                                                        \
  }

#define SIZE(n, type)                                                                                                \
  void emu_sdk_atomic_store_##n(volatile void *ptr, type val, int memorder) {                                        \
    (void)memorder;                                                                                                  \
    LOCK();                                                                                                          \
    *(volatile type *)ptr = val;                                                                                     \
    UNLOCK();                                                                                                        \
  }                                                                                                                  \
  RMW(emu_sdk_atomic_exchange_##n, type, val, old)                                                                   \
  bool emu_sdk_atomic_compare_exchange_##n(volatile void *ptr, void *expected, type desired, bool weak,             \
                                           int success, int failure) {                                               \
    (void)weak;                                                                                                      \
    (void)success;                                                                                                   \
    (void)failure;                                                                                                   \
    volatile type *p = (volatile type *)ptr;                                                                         \
    type *e = (type *)expected;                                                                                      \
    LOCK();                                                                                                          \
    const type old = *p;                                                                                             \
    const bool same = old == *e;                                                                                     \
    if (same) {                                                                                                      \
      *p = desired;                                                                                                  \
    }                                                                                                                \
    UNLOCK();                                                                                                        \
    if (!same) {                                                                                                     \
      *e = old;                                                                                                      \
    }                                                                                                                \
    return same;                                                                                                     \
  }                                                                                                                  \
  OPS(n, type, add, old + val)                                                                                       \
  OPS(n, type, sub, old - val)                                                                                       \
  OPS(n, type, and, old & val)                                                                                       \
  OPS(n, type, or, old | val)                                                                                        \
  OPS(n, type, xor, old ^ val)                                                                                       \
  OPS(n, type, nand, ~(old & val))                                                                                   \
  bool emu_sdk_sync_bool_compare_and_swap_##n(volatile void *ptr, type oldval, type newval) {                        \
    volatile type *p = (volatile type *)ptr;                                                                         \
    LOCK();                                                                                                          \
    const bool same = *p == oldval;                                                                                  \
    if (same) {                                                                                                      \
      *p = newval;                                                                                                   \
    }                                                                                                                \
    UNLOCK();                                                                                                        \
    return same;                                                                                                     \
  }                                                                                                                  \
  type emu_sdk_sync_val_compare_and_swap_##n(volatile void *ptr, type oldval, type newval) {                         \
    volatile type *p = (volatile type *)ptr;                                                                         \
    LOCK();                                                                                                          \
    const type old = *p;                                                                                             \
    if (old == oldval) {                                                                                             \
      *p = newval;                                                                                                   \
    }                                                                                                                \
    UNLOCK();                                                                                                        \
    return old;                                                                                                      \
  }                                                                                                                  \
  SYNC_RMW(emu_sdk_sync_lock_test_and_set_##n, type, val, old)                                                       \
  void emu_sdk_sync_lock_release_##n(volatile void *ptr) {                                                           \
    LOCK();                                                                                                          \
    *(volatile type *)ptr = 0;                                                                                       \
    UNLOCK();                                                                                                        \
  }

LOAD(1, uint8_t)
LOAD(2, uint16_t)
LOAD(4, uint32_t)
LOCKED_LOAD(8, uint64_t)
SIZE(1, uint8_t)
SIZE(2, uint16_t)
SIZE(4, uint32_t)
SIZE(8, uint64_t)

bool emu_sdk_atomic_test_and_set(volatile void *ptr, int memorder) {
  (void)memorder;
  volatile uint8_t *p = (volatile uint8_t *)ptr;
  LOCK();
  const bool was = *p != 0;
  *p = 1;
  UNLOCK();
  return was;
}

// the generic ones (any size: GCC calls them for odd-sized objects)
void emu_sdk_atomic_load(size_t size, const volatile void *src, void *dest, int memorder) {
  (void)memorder;
  LOCK();
  memcpy(dest, (const void *)src, size);
  UNLOCK();
}

void emu_sdk_atomic_store(size_t size, volatile void *dest, void *src, int memorder) {
  (void)memorder;
  LOCK();
  memcpy((void *)dest, src, size);
  UNLOCK();
}

bool emu_sdk_atomic_compare_exchange(size_t size, volatile void *ptr, void *expected, void *desired,
                                     int success, int failure) {
  (void)success;
  (void)failure;
  LOCK();
  const bool same = memcmp((const void *)ptr, expected, size) == 0;
  if (same) {
    memcpy((void *)ptr, desired, size);
  } else {
    memcpy(expected, (const void *)ptr, size);
  }
  UNLOCK();
  return same;
}
