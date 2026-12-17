// emu-sdk compat: FreeRTOS's queues (1.9; compat/src/queue.cpp): a ring of
// fixed-size items between the core's tasks, on the SDK's semaphores
#pragma once
#include "freertos/FreeRTOS.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct emu_compat_queue *QueueHandle_t;
QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size);
void vQueueDelete(QueueHandle_t queue);
/// (to the back; waits up to `ticks` for room)
BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t ticks);
#define xQueueSendToBack(q, item, ticks) xQueueSend(q, item, ticks)
BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks);
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t queue);
#define errQUEUE_FULL ((BaseType_t)0)
#ifdef __cplusplus
}
#endif
