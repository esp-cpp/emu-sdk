// The SDK core's stand-in for ESP-IDF's generated sdkconfig.h: only the chip
// (from the compiler: a core file is built for one)
#pragma once
#if defined(__riscv)
#define CONFIG_IDF_TARGET_ESP32P4 1
#elif defined(__XTENSA__)
#define CONFIG_IDF_TARGET_ESP32S3 1
#endif
