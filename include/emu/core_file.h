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
//
// Fast sections (SDK 1.1, include/emu/fast.h): the core's code and data
// marked for the chip's internal RAM follow the image in the file: the fast
// code, the fast data's initialised bytes, then `reloc_count` relocation
// records. They are linked at placeholder addresses (core/<target>.ld); the
// loader puts them in internal RAM (or, when there is none to spare, in the
// core window after .bss) and adjusts every reference to them by the
// distance moved: each record says where a reference is and how to adjust
// it (EMU_CORE_RELOC_*). A 1.0 core's header has zeros there: no fast
// sections.

#include <stddef.h>
#include <stdint.h>

#define EMU_CORE_MAGIC "EMUCORE"  // (8 bytes with the NUL)
#define EMU_CORE_FORMAT 1
#define EMU_CORE_HEADER_SIZE 512

// A relocation record (uint32_t): where the reference is (its group's
// offset), its kind and the groups of the place and of what it refers to.
// A group's offset: the image's (either view of the window), or from
// fast_code_addr / fast_data_addr.
#define EMU_CORE_RELOC_OFFSET(r) ((r) & 0xFFFFFFu)
#define EMU_CORE_RELOC_KIND(r) (((r) >> 24) & 0xFu)
#define EMU_CORE_RELOC_SITE(r) (((r) >> 28) & 0x3u)
#define EMU_CORE_RELOC_TARGET(r) (((r) >> 30) & 0x3u)
#define EMU_CORE_GROUP_IMAGE 0
#define EMU_CORE_GROUP_FAST_CODE 1
#define EMU_CORE_GROUP_FAST_DATA 2
// the kinds: a 32-bit address (+= the target's move); RISC-V lui / auipc,
// whose upper 20 bits take the target's move (minus the site's for auipc:
// pc-relative), the moves being multiples of 4 KB (fast_align) so the low
// 12 bits in the instruction that pairs with it stay right; a 32-bit
// pc-relative offset
#define EMU_CORE_RELOC_ABS32 0
#define EMU_CORE_RELOC_HI20 1
#define EMU_CORE_RELOC_PCREL_HI20 2
#define EMU_CORE_RELOC_PCREL32 3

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
  // -- 1.1: the fast sections (0 for none) --
  uint32_t fast_code_addr; // where the fast code is linked (a placeholder)
  uint32_t fast_code_size; // its bytes, after the image in the file
  uint32_t fast_data_addr; // where the fast data is linked (a placeholder)
  uint32_t fast_data_size; // its initialised bytes, after the fast code
  uint32_t fast_bss_size;  // the zeroed bytes after them in memory
  uint32_t fast_align;     // a fast section's address modulo this must stay its link address's
  uint32_t reloc_count;    // relocation records (uint32_t), after the fast data
  uint32_t extra_crc32;    // zlib's CRC-32 of everything after the image
} emu_core_header_t;

#ifdef __cplusplus
static_assert(sizeof(emu_core_header_t) <= EMU_CORE_HEADER_SIZE, "the header fits its sector");
static_assert(offsetof(emu_core_header_t, fast_code_addr) == 148, "1.0's header is frozen; fields are appended");
static_assert(sizeof(emu_core_header_t) == 180, "the header's layout is frozen");
#else
_Static_assert(sizeof(emu_core_header_t) <= EMU_CORE_HEADER_SIZE, "the header fits its sector");
_Static_assert(offsetof(emu_core_header_t, fast_code_addr) == 148, "1.0's header is frozen; fields are appended");
_Static_assert(sizeof(emu_core_header_t) == 180, "the header's layout is frozen");
#endif

/// The core's entry point (at `entry`): runs the core's static constructors
/// and returns its emu::sdk::CoreInfo. `host_version` is the SDK version the
/// firmware implements.
typedef const void *(*emu_core_entry_t)(uint32_t host_version);
/// (1.6) entry(EMU_CORE_ENTRY_FINISH): the core is being unloaded (after
/// Core::stop()): it runs its static destructors and atexit handlers, the
/// last registered first, and returns null. Only for a core built against
/// 1.6 or later (its header's sdk_version).
#define EMU_CORE_ENTRY_FINISH 0xFFFFFFFFu
