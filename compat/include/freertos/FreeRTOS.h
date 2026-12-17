// emu-sdk compat: FreeRTOS's FreeRTOS.h: the tick, for ports that wait in
// ticks (the firmwares' is 1 ms: CONFIG_FREERTOS_HZ 1000)
#pragma once
#include <stdint.h>
typedef uint32_t TickType_t;
typedef int32_t BaseType_t;
typedef uint32_t UBaseType_t;
typedef uint8_t StackType_t; // (ESP-IDF's: stacks in bytes)
/// A task (the firmware's FreeRTOS handle; tasks.h's calls take it)
typedef struct tskTaskControlBlock *TaskHandle_t;
#define configTICK_RATE_HZ 1000
#define configMAX_PRIORITIES 25
#define configNUMBER_OF_CORES 2
#define portNUM_PROCESSORS 2
#define tskNO_AFFINITY ((BaseType_t)0x7FFFFFFF)
#define portTICK_PERIOD_MS (1000 / configTICK_RATE_HZ)
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms) * configTICK_RATE_HZ / 1000)
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY ((TickType_t)0xFFFFFFFFu)
/// A spinlock's type (its initialiser), for a port that hands one to an
/// allocator (multi_heap_set_lock: compat's arenas lock themselves); compat has
/// no portENTER_CRITICAL
typedef struct {
  uint32_t owner;
  uint32_t count;
} portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {0xB33FFFFFu, 0}
