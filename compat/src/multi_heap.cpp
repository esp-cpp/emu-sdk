// emu-sdk compat: ESP-IDF's multi_heap API on the SDK's arenas (1.8)
#include "multi_heap.h"

#include "emu/sdk.hpp"

namespace memory = emu::sdk::memory;

extern "C" {
multi_heap_handle_t multi_heap_register(void *start, size_t size) { return memory::arena_create(start, size); }
void multi_heap_set_lock(multi_heap_handle_t, void *) {}
void *multi_heap_malloc(multi_heap_handle_t heap, size_t size) { return memory::arena_alloc(heap, size, 0); }
void *multi_heap_aligned_alloc(multi_heap_handle_t heap, size_t size, size_t alignment) {
  return memory::arena_alloc(heap, size, alignment);
}
void multi_heap_free(multi_heap_handle_t heap, void *p) { memory::arena_free(heap, p); }
void multi_heap_aligned_free(multi_heap_handle_t heap, void *p) { memory::arena_free(heap, p); }
void *multi_heap_realloc(multi_heap_handle_t heap, void *p, size_t size) {
  return memory::arena_realloc(heap, p, size);
}
size_t multi_heap_get_allocated_size(multi_heap_handle_t heap, void *p) { return memory::arena_size(heap, p); }
void multi_heap_get_info(multi_heap_handle_t heap, multi_heap_info_t *info) {
  if (!info) {
    return;
  }
  const auto i = memory::arena_info(heap);
  *info = {i.free_bytes, i.allocated_bytes, i.largest_free, i.minimum_free, i.allocated_blocks, 0, i.allocated_blocks};
}
size_t multi_heap_free_size(multi_heap_handle_t heap) { return memory::arena_info(heap).free_bytes; }
size_t multi_heap_minimum_free_size(multi_heap_handle_t heap) { return memory::arena_info(heap).minimum_free; }
}
