// emu-sdk compat: ESP-IDF's soc/soc_caps.h: the few capabilities ports test
#pragma once
#if defined(__riscv) // ESP32-P4
#define SOC_MEM_SPM_SUPPORTED (1)
#define SOC_CPU_HAS_PIE 1
#endif
