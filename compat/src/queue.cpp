// emu-sdk compat: FreeRTOS's queues (compat/include/freertos/queue.h, 1.9)
#include "freertos/queue.h"

#include <cstring>
#include <new>

#include "emu/sdk.hpp"

namespace sdk = emu::sdk;

struct emu_compat_queue {
  uint8_t *items;
  UBaseType_t length, item_size, head, count;
  sdk::sync::Semaphore *filled; // items to take
  sdk::sync::Semaphore *room;   // places to put one
  // (a spinlock, held for an item's copy: a task suspended wherever it is,
  // as ports do, must not keep the queue from the others)
  sdk::sync::Spinlock lock;
};

namespace {
uint32_t timeout_us(TickType_t ticks) {
  if (ticks == portMAX_DELAY) {
    return sdk::sync::kForever;
  }
  const uint64_t us = static_cast<uint64_t>(ticks) * (1000000u / configTICK_RATE_HZ);
  return us >= sdk::sync::kForever ? sdk::sync::kForever - 1 : static_cast<uint32_t>(us);
}
} // namespace

extern "C" {

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size) {
  if (!length || !item_size) {
    return nullptr;
  }
  auto *q = new (std::nothrow) emu_compat_queue;
  if (!q) {
    return nullptr;
  }
  q->items = new (std::nothrow) uint8_t[length * item_size];
  q->length = length;
  q->item_size = item_size;
  q->head = q->count = 0;
  q->lock = sdk::sync::kSpinlockFree;
  q->filled = sdk::sync::semaphore(length, 0);
  q->room = sdk::sync::semaphore(length, length);
  if (!q->items || !q->filled || !q->room) {
    vQueueDelete(q);
    return nullptr;
  }
  return q;
}

void vQueueDelete(QueueHandle_t q) {
  if (!q) {
    return;
  }
  if (q->filled) {
    sdk::sync::destroy(q->filled);
  }
  if (q->room) {
    sdk::sync::destroy(q->room);
  }
  delete[] q->items;
  delete q;
}

BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t ticks) {
  if (!q || !sdk::sync::take(q->room, timeout_us(ticks))) {
    return errQUEUE_FULL;
  }
  sdk::sync::critical_enter(&q->lock);
  const UBaseType_t at = (q->head + q->count) % q->length;
  memcpy(q->items + at * q->item_size, item, q->item_size);
  q->count++;
  sdk::sync::critical_exit(&q->lock);
  sdk::sync::give(q->filled);
  return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks) {
  if (!q || !sdk::sync::take(q->filled, timeout_us(ticks))) {
    return pdFALSE;
  }
  sdk::sync::critical_enter(&q->lock);
  memcpy(item, q->items + q->head * q->item_size, q->item_size);
  q->head = (q->head + 1) % q->length;
  q->count--;
  sdk::sync::critical_exit(&q->lock);
  sdk::sync::give(q->room);
  return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) {
  if (!q) {
    return 0;
  }
  sdk::sync::critical_enter(&q->lock);
  const UBaseType_t n = q->count;
  sdk::sync::critical_exit(&q->lock);
  return n;
}

} // extern "C"
