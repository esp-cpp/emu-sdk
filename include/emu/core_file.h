#pragma once
// The core file (<core>.core on the SD card), as tools/mkcore.py writes it
// and the firmware's loader (host/loader.cpp) reads it: a 512-byte header
// (one sector, so the image that follows starts on a sector boundary and
// the card reads it straight into place), then the core's image: its code,
// read-only data and initialised data, linked at `base` (the target's core
// window, core/<target>.ld). `mem_size - image_size` bytes of .bss follow it
// in memory, zeroed by the loader.
//
// Imports: the image holds `import_count` slots (uint32_t, at `import_slots`)
// and as many pointers to NUL-terminated symbol names (at `import_names`).
// The loader writes each slot with the address of the firmware's export of
// that name (abi/*.abi lists what a firmware exports); the core's calls to
// an import go through a 3-instruction stub that jumps through its slot.

#include <stdint.h>

#define EMU_CORE_MAGIC "EMUCORE"  // (8 bytes with the NUL)
#define EMU_CORE_FORMAT 1
#define EMU_CORE_HEADER_SIZE 512

typedef struct {
  char magic[8];          // EMU_CORE_MAGIC
  uint32_t format;        // EMU_CORE_FORMAT
  uint32_t header_size;   // EMU_CORE_HEADER_SIZE
  char target[16];        // the chip it runs on, e.g. "esp32p4"
  char name[16];          // the core, e.g. "nes"
  uint32_t sdk_version;   // the SDK it was built against: (major << 16) | minor
  uint32_t base;          // where the image is linked (the core window)
  uint32_t image_size;    // its bytes, after this header
  uint32_t mem_size;      // bytes from base: the image, then .bss
  uint32_t entry;         // the entry point (core/crt.cpp emu_sdk_core_entry)
  uint32_t import_slots;  // address of uint32_t[import_count]
  uint32_t import_names;  // address of const char *[import_count]
  uint32_t import_count;
  uint32_t image_crc32;   // zlib's CRC-32 of the image
  char version[32];       // the core's version (its build's git describe)
  char toolchain[32];     // the compiler that built it, e.g. "15.2.0"
} emu_core_header_t;

#ifdef __cplusplus
static_assert(sizeof(emu_core_header_t) <= EMU_CORE_HEADER_SIZE, "the header fits its sector");
static_assert(sizeof(emu_core_header_t) == 148, "the header's layout is frozen");
#else
_Static_assert(sizeof(emu_core_header_t) <= EMU_CORE_HEADER_SIZE, "the header fits its sector");
_Static_assert(sizeof(emu_core_header_t) == 148, "the header's layout is frozen");
#endif

/// The core's entry point (at `entry`): runs the core's static constructors
/// and returns its emu::sdk::CoreInfo. `host_version` is the SDK version the
/// firmware implements.
typedef const void *(*emu_core_entry_t)(uint32_t host_version);
