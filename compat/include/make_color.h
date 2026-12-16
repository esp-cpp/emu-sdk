// emu-sdk compat: the firmwares' make_color.h: RGB565, native endian (the
// SDK's frame format; compat/src/platform.cpp)
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
uint16_t make_color(uint8_t r, uint8_t g, uint8_t b);
#ifdef __cplusplus
}
#endif
