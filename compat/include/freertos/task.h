// emu-sdk compat: FreeRTOS's task.h: waiting (the SDK's sleep_us); a core's
// own tasks are the SDK's (emu::sdk::task) or threads (std::thread,
// pthread_create, espp::Task). 1.3: the firmware's calls that look at a task
// (espp's Task uses them), and setting a priority (the caller's or one of
// the core's threads': clamped to the firmware's range, put back when the
// game ends). 1.9: FreeRTOS's own task calls for ports written with them
// (compat/src/freertos_tasks.cpp): a task they make is an SDK task, with its
// FreeRTOS handle; notifications are a counting semaphore per task.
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

// -- 1.9 --
typedef void (*TaskFunction_t)(void *);
/// (FreeRTOS's values: eTaskGetState() is the firmware's)
typedef enum { eRunning = 0, eReady, eBlocked, eSuspended, eDeleted, eInvalid } eTaskState;
/// A static task's control block (the firmware's FreeRTOS one fits:
/// emu::sdk::task::kTaskControlBytes); in internal RAM
typedef struct {
  uint64_t reserved[64]; // (512 bytes, 8-aligned)
} StaticTask_t;
/// `stack_depth`: bytes (ESP-IDF's); `priority`: FreeRTOS's (the SDK's are
/// relative to the caller's: worked out); `core` 0, 1 or tskNO_AFFINITY.
/// The stack in internal RAM (WithCaps: as its caps say; a static task's are
/// the port's, its stack and control block: emu::sdk::task::start_static)
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg,
                                   UBaseType_t priority, TaskHandle_t *created, BaseType_t core);
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg, UBaseType_t priority,
                       TaskHandle_t *created);
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg,
                                           UBaseType_t priority, TaskHandle_t *created, BaseType_t core,
                                           uint32_t caps);
#define xTaskCreateWithCaps(fn, name, depth, arg, prio, created, caps)                                         \
  xTaskCreatePinnedToCoreWithCaps(fn, name, depth, arg, prio, created, tskNO_AFFINITY, caps)
TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg,
                                           UBaseType_t priority, StackType_t *stack, StaticTask_t *tcb,
                                           BaseType_t core);
TaskHandle_t xTaskCreateStatic(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg,
                               UBaseType_t priority, StackType_t *stack, StaticTask_t *tcb);
/// Null: the caller (it stops, and is freed by the next task call that
/// can: a task's function may also return)
void vTaskDelete(TaskHandle_t task);
void vTaskDeleteWithCaps(TaskHandle_t task);
/// Null: the caller
void vTaskSuspend(TaskHandle_t task);
void vTaskResume(TaskHandle_t task);
eTaskState eTaskGetState(TaskHandle_t task);
TaskHandle_t xTaskGetHandle(const char *name);
BaseType_t xTaskDelayUntil(TickType_t *previous_wake, TickType_t increment);
#define vTaskDelayUntil(previous_wake, increment) ((void)xTaskDelayUntil(previous_wake, increment))
/// Notifications (a count, as xTaskNotifyGive / ulTaskNotifyTake use it)
BaseType_t xTaskNotifyGive(TaskHandle_t task);
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *higher_priority_woken);
uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks);
/// (the count: cleared whatever `bits`; the count before)
uint32_t ulTaskNotifyValueClear(TaskHandle_t task, uint32_t bits);
/// (profiling: a core sees no other tasks)
UBaseType_t uxTaskGetNumberOfTasks(void);
TaskHandle_t xTaskGetIdleTaskHandleForCore(BaseType_t core);
void vTaskGetRunTimeStats(char *buffer);
typedef struct {
  TaskHandle_t xHandle;
  const char *pcTaskName;
  UBaseType_t xTaskNumber;
  eTaskState eCurrentState;
  UBaseType_t uxCurrentPriority;
  UBaseType_t uxBasePriority;
  uint32_t ulRunTimeCounter;
  StackType_t *pxStackBase;
  uint32_t usStackHighWaterMark;
  BaseType_t xCoreID;
} TaskStatus_t;
UBaseType_t uxTaskGetSystemState(TaskStatus_t *status, UBaseType_t count, uint32_t *total_run_time);
#ifdef __cplusplus
}
#endif
