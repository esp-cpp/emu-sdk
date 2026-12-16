// Loading a core file (include/emu/core_file.h) into the core window.
//
// The window is a range of virtual addresses nothing else maps (core/<chip>.ld).
// The core's image is read into heap pages (64 KB-aligned, the MMU's page),
// its .bss zeroed and its imports written, then the pages are mapped a second
// time at the window, where the core runs. Nothing reads the pages through
// the heap's mapping meanwhile; unload() unmaps them and frees them.
//
// ESP32-P4: one view of the window, above the PSRAM the heap maps.
// ESP32-S3: an MMU entry serves the instruction bus and the data bus alike, so
// the window has two views of the same pages: the code runs at the
// instruction-bus one, the data is at the data-bus one (kDataAlias apart).
#include "emu/loader.hpp"

#include <cinttypes>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mmu_map.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "emu/core_file.h"
#include "services.hpp"

// the export table (tools/gen_exports.py, in the component cmake/emu_host.cmake
// adds it to): sorted by name
extern "C" {
struct emu_sdk_export_t {
  const char *name;
  const void *address;
};
extern const emu_sdk_export_t emu_sdk_exports[];
extern const uint32_t emu_sdk_export_count;
}

namespace {

const char *TAG = "emu-sdk";

// the window (its code's view), and where its data's view is
#if CONFIG_IDF_TARGET_ESP32P4
constexpr const char *kTarget = "esp32p4";
constexpr uintptr_t kWindow = 0x4A000000; // core/esp32p4.ld
constexpr size_t kWindowSize = 16 * 1024 * 1024;
constexpr intptr_t kDataAlias = 0; // (one view)
#elif CONFIG_IDF_TARGET_ESP32S3
constexpr const char *kTarget = "esp32s3";
constexpr uintptr_t kWindow = 0x43400000; // core/esp32s3.ld: MMU pages 320-383
constexpr size_t kWindowSize = 4 * 1024 * 1024;
constexpr intptr_t kDataAlias = -0x06000000; // the data bus's view: 0x3D400000
#else
#error "emu-sdk: no core window for this target yet"
#endif
constexpr size_t kPage = 64 * 1024; // the MMU's
constexpr size_t kChunk = 64 * 1024;
constexpr uint32_t kCoreInfoSize_1_0 = 28;

void *s_pages;    // the heap block mapped at the window, or null
size_t s_span;    // its bytes
char s_name[16];  // the core's

void fail(char *error, size_t n, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(error, n, fmt, ap);
  va_end(ap);
  ESP_LOGE(TAG, "%s", error);
}

const char *on_card(const char *path) { return strncmp(path, "/sdcard/", 8) == 0 ? path + 8 : path; }

// where a core's address is in its image (either view of the window), or
// kWindowSize for an address outside the window
size_t image_offset(uint32_t address) {
  if (address >= kWindow && address - kWindow < kWindowSize) {
    return address - kWindow;
  }
  const uintptr_t data = kWindow + kDataAlias;
  if (address >= data && address - data < kWindowSize) {
    return address - data;
  }
  return kWindowSize;
}

// the window's caches, for the core's pages: before they are mapped there
// (nothing stale may be cached for the window), or before they go (the
// core's data written back, so no dirty line is left for addresses nothing
// maps)
void sync_window(size_t span, bool unmapping) {
  void *code = reinterpret_cast<void *>(kWindow);
#if CONFIG_IDF_TARGET_ESP32S3
  void *data = reinterpret_cast<void *>(kWindow + kDataAlias);
  esp_cache_msync(data, span,
                  (unmapping ? ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE
                             : ESP_CACHE_MSYNC_FLAG_DIR_M2C) |
                      ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
  esp_cache_msync(code, span, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST);
  __asm__ volatile("isync" ::: "memory");
#else
  // (both cores' instruction caches too)
  esp_cache_msync(code, span,
                  unmapping ? ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE
                            : ESP_CACHE_MSYNC_FLAG_DIR_M2C);
  __asm__ volatile("fence.i" ::: "memory");
#endif
}

const void *find_export(const char *name) {
  size_t lo = 0, hi = emu_sdk_export_count;
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    const int c = strcmp(name, emu_sdk_exports[mid].name);
    if (c == 0) {
      return emu_sdk_exports[mid].address;
    }
    if (c < 0) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  return nullptr;
}

// why a header does not fit this firmware, or null
const char *header_problem(const emu_core_header_t &h) {
  if (memcmp(h.magic, EMU_CORE_MAGIC, sizeof h.magic) != 0) {
    return "not a core file";
  }
  if (h.format != EMU_CORE_FORMAT || h.header_size != EMU_CORE_HEADER_SIZE) {
    return "a core file of another format";
  }
  if (strncmp(h.target, kTarget, sizeof h.target) != 0) {
    return "made for another chip";
  }
  if (h.sdk_version >> 16 != emu::sdk::kVersionMajor) {
    return "made for another major version of the emulator SDK";
  }
  if ((h.sdk_version & 0xFFFF) > emu::sdk::kVersionMinor) {
    return "made for a newer emulator SDK than this firmware has (update the firmware)";
  }
  // (the entry point in the code's view; the import tables in the image)
  if (h.base != kWindow || h.mem_size > kWindowSize || h.image_size > h.mem_size || h.entry < kWindow ||
      h.entry - kWindow >= h.mem_size ||
      (h.import_count && (h.import_count > kWindowSize / 4 ||
                          image_offset(h.import_slots) + 4 * h.import_count > h.mem_size ||
                          image_offset(h.import_names) + 4 * h.import_count > h.image_size))) {
    return "damaged (its layout does not fit the core window)";
  }
  return nullptr;
}

// the window's pages back to the heap
void release() {
  if (!s_pages) {
    return;
  }
  // (anything of the core's still running would run code that goes now)
  emu::sdk::services::release_leftovers(s_name);
  sync_window(s_span, true);
  esp_mmu_unmap(reinterpret_cast<void *>(kWindow));
  heap_caps_free(s_pages);
  s_pages = nullptr;
  s_name[0] = '\0';
}

} // namespace

namespace emu::sdk::loader {

const char *loaded() { return s_name; }

void unload() {
  if (s_pages) {
    ESP_LOGI(TAG, "%s: unloaded (%u KB back to the heap)", s_name, (unsigned)(s_span / 1024));
  }
  release();
}

const CoreInfo *load(const char *path, char *error, size_t error_size) {
  unload();
  error[0] = '\0';
  const int64_t t0 = esp_timer_get_time();
  const int fd = open(path, O_RDONLY);
  if (fd < 0) {
    fail(error, error_size, "Its core file, %s, is not on the SD card.", on_card(path));
    return nullptr;
  }
  // (DMA-capable: the card reads the sector straight into it)
  auto *h = static_cast<emu_core_header_t *>(heap_caps_aligned_alloc(64, EMU_CORE_HEADER_SIZE, MALLOC_CAP_DMA));
  if (!h) {
    close(fd);
    fail(error, error_size, "No memory to read its core file.");
    return nullptr;
  }
  const char *problem = read(fd, h, EMU_CORE_HEADER_SIZE) == EMU_CORE_HEADER_SIZE ? header_problem(*h) : "too short";
  if (problem) {
    close(fd);
    heap_caps_free(h);
    fail(error, error_size, "Its core file, %s, is %s.", on_card(path), problem);
    return nullptr;
  }
  const emu_core_header_t hdr = *h;
  heap_caps_free(h);

  const size_t span = (hdr.mem_size + kPage - 1) & ~(kPage - 1);
  auto *pages = static_cast<uint8_t *>(heap_caps_aligned_alloc(kPage, span, MALLOC_CAP_SPIRAM));
  if (!pages) {
    close(fd);
    fail(error, error_size, "No %u KB of PSRAM for the %.16s core (the largest block is %u KB).",
         (unsigned)(span / 1024), hdr.name, (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    return nullptr;
  }
  // nothing of the block may be dirty in the cache before the card's DMA
  // writes it, and after: what reached it through the CPU (a partial last
  // sector, bounce buffers) is written back and nothing stale stays
  const auto sync = [&] {
    esp_cache_msync(pages, span, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
  };
  sync();
  size_t done = 0;
  while (done < hdr.image_size) {
    const size_t want = hdr.image_size - done < kChunk ? hdr.image_size - done : kChunk;
    const ssize_t got = read(fd, pages + done, want);
    if (got <= 0) {
      break;
    }
    done += static_cast<size_t>(got);
  }
  close(fd);
  sync();
  const int64_t t1 = esp_timer_get_time();
  const auto fail_free = [&](const char *fmt, auto... args) {
    heap_caps_free(pages);
    fail(error, error_size, fmt, args...);
    return nullptr;
  };
  if (done != hdr.image_size) {
    return fail_free("Its core file, %s, could not be read (%u of %u bytes).", on_card(path), (unsigned)done,
                     (unsigned)hdr.image_size);
  }
  const uint32_t crc = esp_rom_crc32_le(0, pages, hdr.image_size);
  if (crc != hdr.image_crc32) {
    return fail_free("Its core file, %s, is damaged (CRC %08" PRIx32 ", its header says %08" PRIx32 "). Copy it again.",
                     on_card(path), crc, hdr.image_crc32);
  }
  memset(pages + hdr.image_size, 0, span - hdr.image_size); // .bss
  const int64_t t2 = esp_timer_get_time();

  // imports: addresses in the image are the window's; the image is at pages
  const auto at = [&](uint32_t address) { return pages + image_offset(address); };
  auto *slots = reinterpret_cast<uint32_t *>(at(hdr.import_slots));
  auto *names = reinterpret_cast<const uint32_t *>(at(hdr.import_names));
  char missing[160] = "";
  unsigned n_missing = 0;
  for (uint32_t i = 0; i < hdr.import_count; i++) {
    const uint32_t name_at = names[i];
    const char *name = image_offset(name_at) < hdr.image_size ? reinterpret_cast<const char *>(at(name_at)) : "?";
    const void *address = find_export(name);
    if (!address) {
      if (n_missing++ < 3 && strlen(missing) + strlen(name) + 3 < sizeof missing) {
        strcat(missing, missing[0] ? ", " : "");
        strcat(missing, name);
      }
      continue;
    }
    slots[i] = reinterpret_cast<uintptr_t>(address);
  }
  if (n_missing) {
    return fail_free("The %.16s core needs %u firmware function%s this firmware lacks (%s%s): update the firmware.",
                     hdr.name, n_missing, n_missing == 1 ? "" : "s", missing, n_missing > 3 ? ", ..." : "");
  }
  sync();
  const int64_t t3 = esp_timer_get_time();

  // the pages, a second time at the window
  esp_paddr_t paddr = 0;
  mmu_target_t target;
  void *mapped = nullptr;
  esp_err_t err = esp_mmu_vaddr_to_paddr(pages, &paddr, &target);
  if (err == ESP_OK) {
    // (the driver's bookkeeping: an executable range may not say writable;
    // the MMU entry has no such bits, and the core's data is written fine)
    err = esp_mmu_map_virt(kWindow, paddr, span, MMU_TARGET_PSRAM0,
                           static_cast<mmu_mem_caps_t>(MMU_MEM_CAP_EXEC | MMU_MEM_CAP_READ | MMU_MEM_CAP_32BIT), 0,
                           &mapped);
  }
  if (err != ESP_OK || mapped != reinterpret_cast<void *>(kWindow)) {
    if (err == ESP_OK) {
      esp_mmu_unmap(mapped);
    }
    return fail_free("The core could not be mapped at %p (%s).", reinterpret_cast<void *>(kWindow),
                     esp_err_to_name(err));
  }
  sync_window(span, false);
  s_pages = pages;
  s_span = span;
  snprintf(s_name, sizeof s_name, "%.15s", hdr.name);
  const int64_t t4 = esp_timer_get_time();

  const auto entry = reinterpret_cast<emu_core_entry_t>(static_cast<uintptr_t>(hdr.entry));
  const auto *info = static_cast<const CoreInfo *>(entry(kVersion));
  const int64_t t5 = esp_timer_get_time();
  // (a CoreInfo is at least 1.0's; later versions append)
  if (!info || info->size < kCoreInfoSize_1_0 || info->sdk_version != hdr.sdk_version || !info->core) {
    release();
    fail(error, error_size, "The %.16s core did not start (its entry point gave no core).", hdr.name);
    return nullptr;
  }
  ESP_LOGI(TAG,
           "%s %s (SDK %u.%u): %u KB image + %u KB bss, read %lld ms, CRC %lld ms, %u imports %lld us, "
           "map %lld us, constructors %lld us",
           s_name, hdr.version, (unsigned)(hdr.sdk_version >> 16), (unsigned)(hdr.sdk_version & 0xFFFF),
           (unsigned)(hdr.image_size / 1024), (unsigned)((hdr.mem_size - hdr.image_size) / 1024),
           (t1 - t0) / 1000, (t2 - t1) / 1000, (unsigned)hdr.import_count, t3 - t2, t4 - t3, t5 - t4);
  return info;
}

} // namespace emu::sdk::loader
