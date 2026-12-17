// The SDK core's stand-in for ESP-IDF's generated sdkconfig.h: only the chip
// (from the compiler: a core file is built for one)
#pragma once
#if defined(__riscv)
#define CONFIG_IDF_TARGET_ESP32P4 1
#define CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ 360
#elif defined(__XTENSA__)
#define CONFIG_IDF_TARGET_ESP32S3 1
#define CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ 240
#endif
// the firmwares' FreeRTOS tick (1 kHz) and pthread defaults
#define CONFIG_FREERTOS_HZ 1000
#define CONFIG_PTHREAD_TASK_PRIO_DEFAULT 5
#define CONFIG_PTHREAD_TASK_STACK_SIZE_DEFAULT 3072
#define CONFIG_PTHREAD_STACK_MIN 768
