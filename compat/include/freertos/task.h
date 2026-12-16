// emu-sdk compat: FreeRTOS's task.h: waiting (the SDK's sleep_us); a core's
// own tasks are the SDK's (emu::sdk::task)
#pragma once
#include "freertos/FreeRTOS.h"
#ifdef __cplusplus
extern "C" {
#endif
void vTaskDelay(TickType_t ticks);
TickType_t xTaskGetTickCount(void);
#ifdef __cplusplus
}
#endif
