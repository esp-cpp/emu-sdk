// emu-sdk compat: ESP-IDF's esp_heap_caps.h, on the SDK's memory service
// (compat/src/platform.cpp). Internal or DMA requests get the fast internal
// RAM (the SDK's Kind::Internal), SPIRAM requests PSRAM, anything else the
// SDK's Kind::Any (PSRAM first); heap_caps_free() frees either.
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#define MALLOC_CAP_EXEC (1 << 0)
#define MALLOC_CAP_32BIT (1 << 1)
#define MALLOC_CAP_8BIT (1 << 2)
#define MALLOC_CAP_DMA (1 << 3)
#define MALLOC_CAP_SPIRAM (1 << 10)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_DEFAULT (1 << 12)
#define MALLOC_CAP_CACHE_ALIGNED (1 << 19) ///< (1.11) aligned to a cache line (128 bytes here)
#ifdef __cplusplus
extern "C" {
#endif
void *heap_caps_malloc(size_t size, uint32_t caps);
/// The first of `num` caps (variadic uint32_t) that has the memory
void *heap_caps_malloc_prefer(size_t size, size_t num, ...);
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps);
void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps);
void heap_caps_free(void *ptr);
/// (1.9: the firmware's heap checks itself: true)
bool heap_caps_check_integrity_all(bool print_errors);
/// (the firmware's realloc: `caps` only for a new block)
void *heap_caps_realloc(void *ptr, size_t size, uint32_t caps);
size_t heap_caps_get_free_size(uint32_t caps);
/// (1.11) the bytes a block can hold
size_t heap_caps_get_allocated_size(void *ptr);
size_t heap_caps_get_largest_free_block(uint32_t caps);
#ifdef __cplusplus
}
#endif
