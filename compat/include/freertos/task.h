// emu-sdk compat: FreeRTOS's task.h: waiting (the SDK's sleep_us); a core's
// own tasks are the SDK's (emu::sdk::task) or threads (std::thread,
// pthread_create, espp::Task). 1.3: the firmware's calls that look at a task
// (espp's Task uses them), and setting a priority (the caller's or one of
// the core's threads': clamped to the firmware's range, put back when the
// game ends).
#pragma once
#include "freertos/FreeRTOS.h"
#ifdef __cplusplus
extern "C" {
#endif
void vTaskDelay(TickType_t ticks);
TickType_t xTaskGetTickCount(void);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
UBaseType_t uxTaskPriorityGet(TaskHandle_t task);
void vTaskPrioritySet(TaskHandle_t task, UBaseType_t priority);
char *pcTaskGetName(TaskHandle_t task);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task);
BaseType_t xTaskGetCoreID(TaskHandle_t task);
/// The CPU the caller runs on (the SDK's task::cpu)
BaseType_t xPortGetCoreID(void);
/// Let the other ready tasks of the same priority run (the core runtime's
/// sched_yield: the SDK's task::yield)
int sched_yield(void);
#define taskYIELD() ((void)sched_yield())
#ifdef __cplusplus
}
#endif
