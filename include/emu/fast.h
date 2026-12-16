#pragma once
// A core's hot code and data in the chip's internal RAM (SDK 1.1).
//
// A core runs from PSRAM, through the cache. What the cache cannot hold well
// -- a renderer's inner loops, the tables and line buffers it reads for every
// pixel -- runs faster from internal RAM, as a firmware's IRAM_ATTR code and
// its .bss do. Mark it:
//
//   EMU_SDK_FAST_CODE void draw_line(int line) { ... }
//   EMU_SDK_FAST_DATA static const uint16_t lut[256] = { ... };
//   EMU_SDK_FAST_BSS static uint8_t line_buffer[320];   // zero-initialised
//
// or place whole source files with emu_sdk_add_core()'s FAST_CODE_SOURCES
// (their code) and FAST_DATA_SOURCES (their .data and .bss).
//
// The loader puts the marked code and data in internal RAM while the core is
// loaded (data first), and gives the memory back when it is unloaded. The
// firmware keeps a reserve of internal RAM for itself: what does not fit
// (or code, on a firmware whose memory protection forbids running code from
// internal RAM) stays in PSRAM, so a core runs everywhere, only slower.
// Internal RAM is scarce (an ESP32-S3 has ~100 KB to spare at best): mark
// what profiling shows is hot, not everything.
//
// C and C++. In a core's code only (in a firmware build they expand to
// nothing).

#if defined(EMU_SDK_CORE_BUILD)
#define EMU_SDK_FAST_STR2_(x) #x
#define EMU_SDK_FAST_STR_(x) EMU_SDK_FAST_STR2_(x)
// (a section per function / variable, numbered, so the link drops the unused)
#define EMU_SDK_FAST_CODE __attribute__((section(".emu_fast_text." EMU_SDK_FAST_STR_(__COUNTER__))))
#define EMU_SDK_FAST_DATA __attribute__((section(".emu_fast_data." EMU_SDK_FAST_STR_(__COUNTER__))))
// (".bss." makes it zero-initialised: no bytes in the file, and an
// initialiser other than zero is a compile error)
#define EMU_SDK_FAST_BSS __attribute__((section(".bss.emu_fast." EMU_SDK_FAST_STR_(__COUNTER__))))
#else
#define EMU_SDK_FAST_CODE
#define EMU_SDK_FAST_DATA
#define EMU_SDK_FAST_BSS
#endif
