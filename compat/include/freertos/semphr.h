// emu-sdk compat: FreeRTOS's semphr.h on the SDK's sync (compat/src/semphr.cpp):
// binary and counting semaphores (sync::semaphore), mutexes and recursive
// mutexes (sync::mutex: recursive, with priority inheritance). Waits are in
// ticks (1 ms); portMAX_DELAY waits as long as it takes. The firmware frees
// any a core leaves when the game ends.
#pragma once
#include "freertos/FreeRTOS.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct emu_compat_semaphore *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateBinary(void);
SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t initial);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t s, TickType_t ticks);
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t s);
void vSemaphoreDelete(SemaphoreHandle_t s);
/// (1.9) the task holding a mutex (null: none, or not a mutex)
TaskHandle_t xSemaphoreGetMutexHolder(SemaphoreHandle_t s);
/// (1.10) a semaphore's count (a mutex: 1 while free)
UBaseType_t uxSemaphoreGetCount(SemaphoreHandle_t s);
#ifdef __cplusplus
}
#endif
