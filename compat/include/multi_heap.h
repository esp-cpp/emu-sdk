// emu-sdk compat: ESP-IDF's multi_heap.h, on the SDK's arenas (1.8:
// emu::sdk::memory::arena_*, the firmware's multi_heap): a heap over a block
// of the core's own. A handle is the SDK's Arena (arena_destroy() frees it).
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
namespace emu::sdk::inline v1::memory {
struct Arena;
}
typedef emu::sdk::v1::memory::Arena *multi_heap_handle_t;
extern "C" {
#else
typedef struct Arena *multi_heap_handle_t;
#endif

typedef struct {
  size_t total_free_bytes;
  size_t total_allocated_bytes;
  size_t largest_free_block;
  size_t minimum_free_bytes;
  size_t allocated_blocks;
  size_t free_blocks; ///< (not kept: 0)
  size_t total_blocks; ///< (not kept: allocated_blocks)
} multi_heap_info_t;

multi_heap_handle_t multi_heap_register(void *start, size_t size);
/// (nothing: an arena locks itself)
void multi_heap_set_lock(multi_heap_handle_t heap, void *lock);
void *multi_heap_malloc(multi_heap_handle_t heap, size_t size);
void *multi_heap_aligned_alloc(multi_heap_handle_t heap, size_t size, size_t alignment);
void multi_heap_free(multi_heap_handle_t heap, void *p);
void multi_heap_aligned_free(multi_heap_handle_t heap, void *p);
void *multi_heap_realloc(multi_heap_handle_t heap, void *p, size_t size);
size_t multi_heap_get_allocated_size(multi_heap_handle_t heap, void *p);
void multi_heap_get_info(multi_heap_handle_t heap, multi_heap_info_t *info);
size_t multi_heap_free_size(multi_heap_handle_t heap);
size_t multi_heap_minimum_free_size(multi_heap_handle_t heap);

#ifdef __cplusplus
}
#endif
