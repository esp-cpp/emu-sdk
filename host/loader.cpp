// Loading a core file (include/emu/core_file.h) into the core window.
//
// The window is a range of virtual addresses nothing else maps (core/<chip>.ld).
// The core's image is read into heap pages (64 KB-aligned, the MMU's page),
// then these are mapped a second time at the window, where its .bss is zeroed,
// its imports are written and the core runs. Nothing touches the pages through
// the heap's mapping meanwhile; unload() unmaps them and frees them.
//
// The pages are one block if the heap has one that large, else several: games
// come and go, and a few small blocks in the middle of the PSRAM cut it up. In
// the window they follow each other.
//
// ESP32-P4: one view of the window, above the PSRAM the heap maps.
// ESP32-S3: an MMU entry serves the instruction bus and the data bus alike, so
// the window has two views of the same pages: the code runs at the
// instruction-bus one, the data is at the data-bus one (kDataAlias apart).
//
// Fast sections (SDK 1.1, include/emu/fast.h): the core's fast code and data
// go to internal RAM while the firmware keeps its reserve of it (else after
// .bss in the window); every reference to and from them is adjusted by the
// distance they moved (the core file's relocation records). Code runs from
// internal RAM only where memory protection allows it (ESP-IDF's
// CONFIG_ESP_SYSTEM_MEMPROT off).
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
#include "esp_memory_utils.h"
#include "esp_mmu_map.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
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
#if CONFIG_IDF_TARGET_ESP32P4
// The core's pages reach a whole MB of the window: the P4 fetches ahead of
// branches it has not resolved yet, and a core's (seen with the 32X core,
// 960 KB: core 1 fetched 0x4A0FC200, past its pages, every frame) can land in
// the rest of the MB its code is in. A fetch from an unmapped page is an MSPI
// error ESP-IDF aborts for, though nothing ever runs what it fetched; mapped,
// it is a cache line of the core's own zeroed pages.
constexpr size_t kSpanUnit = 1024 * 1024;
#else
constexpr size_t kSpanUnit = kPage;
#endif
constexpr size_t kChunk = 64 * 1024;
constexpr uint32_t kCoreInfoSize_1_0 = 28;

// the heap's blocks mapped at the window, one after the other (the first is null:
// no core)
struct Piece {
  void *block;    // the heap's
  uint8_t *pages; // the whole MMU pages in it
  size_t bytes;
};
constexpr size_t kPieces = 64; // (S3: as many as the window has pages)
Piece s_pieces[kPieces];
size_t s_span;    // their bytes
char s_name[16];  // the core's
uint32_t s_core_id; // (1.9) its image's CRC-32
// (1.6) its entry point, to run its static destructors at unload: set once
// its constructors ran, for a core built against 1.6 or later
emu_core_entry_t s_finish = nullptr;

// a fast section's place while its core is loaded
struct Fast {
  void *block = nullptr;    // the internal RAM's heap block, or null (in the window)
  uint8_t *write = nullptr; // where the loader writes it
  uintptr_t run = 0;        // its address for the core (code: the instruction bus's)
  size_t size = 0;          // bytes in memory
};
Fast s_fast_code, s_fast_data;
size_t s_internal_reserve = 16 * 1024;

// whether code may run from internal RAM: ESP-IDF's memory protection splits
// internal RAM into code (not writable) and data (not executable), and then
// the heap has no executable memory (no MALLOC_CAP_EXEC)
#if defined(MALLOC_CAP_EXEC)
constexpr bool kInternalCode = true;
#else
constexpr bool kInternalCode = false;
#endif

size_t align_up(size_t n, size_t a) { return (n + a - 1) & ~(a - 1); }

// the fast internal RAM free (not the RTC / LP SRAM, which the internal heap
// also has: the DMA-capable RAM is the rest)
size_t fast_ram_free() { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA); }

// internal RAM for a fast section, if the firmware's reserve stays free:
// fast internal RAM (not the RTC / LP SRAM), the address aligned like its
// link address (`align`)
Fast internal_fast(size_t size, size_t align, bool code) {
  Fast f;
  f.size = size;
  if (!size || (code && !kInternalCode) || fast_ram_free() < size + align + s_internal_reserve) {
    return f;
  }
  if (!code) {
    f.block = heap_caps_aligned_alloc(align, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    f.write = static_cast<uint8_t *>(f.block);
    f.run = reinterpret_cast<uintptr_t>(f.block);
    return f;
  }
#if !defined(MALLOC_CAP_EXEC)
  (void)align; // (no executable heap: kInternalCode)
#elif CONFIG_IDF_TARGET_ESP32S3
  // the same RAM has an address on the data bus, where the heap gives it and it
  // is written, and one on the instruction bus
  //
  // Much code is a native game's. Its save states are its memory as it is, with
  // addresses of that code in it (return addresses, callbacks), so they only
  // load with the code where it was. And the heap's free part begins some bytes
  // further up or down in each start. So it goes to a multiple of kSteady if
  // there is that much to spare: the same one in spite of them.
  constexpr size_t kMuch = 32 * 1024, kSteady = 8 * 1024;
  const bool steady = size >= kMuch && align < kSteady && fast_ram_free() >= size + kSteady + s_internal_reserve;
  void *p = nullptr;
  const size_t steps[] = {kSteady, align};
  for (const size_t a : steps) {
    if (p || (a == kSteady && !steady)) {
      continue;
    }
    p = heap_caps_aligned_alloc(a, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (p && !(esp_ptr_in_diram_dram(p) && esp_ptr_in_diram_dram(static_cast<uint8_t *>(p) + size - 1))) {
      heap_caps_free(p); // (it is on the data bus only)
      p = nullptr;
    }
  }
  if (p) {
    f.block = p;
    f.write = static_cast<uint8_t *>(p);
    f.run = reinterpret_cast<uintptr_t>(esp_ptr_diram_dram_to_iram(p));
  }
#else
  void *p = heap_caps_aligned_alloc(align, size, MALLOC_CAP_EXEC);
  if (p && esp_ptr_in_rtc_iram_fast(p)) { // (the LP SRAM: several times slower)
    heap_caps_free(p);
    p = nullptr;
  }
  f.block = p;
  f.write = static_cast<uint8_t *>(p);
  f.run = reinterpret_cast<uintptr_t>(p);
#endif
  return f;
}

void free_fast() {
  Fast *const regions[] = {&s_fast_code, &s_fast_data};
  for (Fast *f : regions) {
    if (f->block) {
      heap_caps_free(f->block);
    }
    *f = Fast{};
  }
}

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
  // (1.1: the fast sections)
  const bool fast = h.fast_code_size || h.fast_data_size || h.fast_bss_size;
  if (fast && (h.fast_align < 4 || h.fast_align > kPage || (h.fast_align & (h.fast_align - 1)) ||
               h.fast_code_addr % h.fast_align || h.fast_data_addr % h.fast_align ||
               h.fast_code_size > kWindowSize || h.fast_data_size + h.fast_bss_size > kWindowSize ||
               h.reloc_count > kWindowSize)) {
    return "damaged (its fast sections' layout is wrong)";
  }
  if (!fast && h.reloc_count) {
    return "damaged (relocations without fast sections)";
  }
  return nullptr;
}

// adjust every reference the records name: the fast sections moved by
// delta[group] (the image: 0). `base` / `limit`: where each group's bytes
// are being written, and how many. False on a record that does not fit.
bool relocate(const uint32_t *records, uint32_t count, const intptr_t delta[3], uint8_t *const base[3],
              const size_t limit[3]) {
  for (uint32_t i = 0; i < count; i++) {
    const uint32_t r = records[i];
    const uint32_t offset = EMU_CORE_RELOC_OFFSET(r), kind = EMU_CORE_RELOC_KIND(r);
    const uint32_t site = EMU_CORE_RELOC_SITE(r), target = EMU_CORE_RELOC_TARGET(r);
    if (site > 2 || target > 2 || offset + 4 > limit[site]) {
      return false;
    }
    uint8_t *at = base[site] + offset;
    uint32_t v;
    memcpy(&v, at, 4); // (RISC-V instructions may be 2-aligned)
    switch (kind) {
    case EMU_CORE_RELOC_ABS32:
      v += static_cast<uint32_t>(delta[target]);
      break;
    case EMU_CORE_RELOC_HI20: // (lui: the move is a multiple of 4 KB, so it only changes the upper 20 bits)
      v += static_cast<uint32_t>(delta[target]);
      break;
    case EMU_CORE_RELOC_PCREL_HI20: // (auipc, likewise)
    case EMU_CORE_RELOC_PCREL32:
      v += static_cast<uint32_t>(delta[target] - delta[site]);
      break;
    default:
      return false;
    }
    memcpy(at, &v, 4);
  }
  return true;
}

// read n bytes; how many there were (fewer: the file ends, or an error)
size_t read_all(int fd, uint8_t *to, size_t n) {
  size_t done = 0;
  while (done < n) {
    const ssize_t got = read(fd, to + done, n - done < kChunk ? n - done : kChunk);
    if (got <= 0) {
      break;
    }
    done += static_cast<size_t>(got);
  }
  return done;
}

// Mapping pages turns the caches off for a moment, so the caller's stack must
// be in internal RAM (IDF asserts it). An app may have its main loop's in
// PSRAM: then a task made for the call does it. (Not
// esp_execute_shared_stack_function(): while it runs, the task's place for its
// FPU registers is not where FreeRTOS looks for it.)
template <typename F> esp_err_t on_internal_stack(F &&f) {
  int here;
  if (esp_ptr_internal(&here)) {
    return f();
  }
  struct Call {
    F &f;
    esp_err_t err{ESP_ERR_NO_MEM};
    SemaphoreHandle_t done;
  } call{f, ESP_ERR_NO_MEM, xSemaphoreCreateBinary()};
  if (!call.done) {
    return ESP_ERR_NO_MEM;
  }
  TaskHandle_t task = nullptr;
  const auto run = [](void *arg) {
    auto &c = *static_cast<Call *>(arg);
    c.err = c.f();
    xSemaphoreGive(c.done);
    vTaskSuspend(nullptr); // (deleted by the caller, with its stack)
  };
  if (xTaskCreatePinnedToCoreWithCaps(run, "emu_map", 4096, &call, uxTaskPriorityGet(nullptr), &task, xPortGetCoreID(),
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == pdPASS) {
    xSemaphoreTake(call.done, portMAX_DELAY);
    vTaskDeleteWithCaps(task);
  }
  vSemaphoreDelete(call.done);
  return call.err;
}

void free_pieces() {
  for (Piece &p : s_pieces) {
    heap_caps_free(p.block);
    p = {};
  }
}

// `span` bytes of PSRAM in whole MMU pages: one block, or else as much as the
// largest one has, and the rest likewise
bool alloc_pieces(size_t span) {
  void *useless[16]; // (blocks without a whole page: held, so that the next largest is another)
  size_t n_useless = 0;
  bool ok = false;
  Piece *p = s_pieces;
  for (int tries = 0; p < s_pieces + kPieces && tries < 100; tries++) {
    p->block = heap_caps_aligned_alloc(kPage, span, MALLOC_CAP_SPIRAM);
    if (p->block) {
      p->pages = static_cast<uint8_t *>(p->block);
      p->bytes = span;
      ok = true;
      break;
    }
    // (all of it, and not an aligned part: for one the heap wants a block that is
    // up to two pages larger. What is before the first page stays unused, what is
    // after the last one goes back)
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    if (largest < kPage) {
      break;
    }
    void *const block = heap_caps_malloc(largest, MALLOC_CAP_SPIRAM);
    if (!block) {
      continue; // (another task was faster)
    }
    const auto from = reinterpret_cast<uintptr_t>(block), first = align_up(from, kPage);
    const size_t whole = first < from + largest ? (from + largest - first) / kPage * kPage : 0;
    if (!whole) {
      if (n_useless == sizeof useless / sizeof *useless) {
        heap_caps_free(block);
        break;
      }
      useless[n_useless++] = block;
      continue;
    }
    const size_t bytes = whole < span ? whole : span;
    if (void *const same = heap_caps_realloc(block, first + bytes - from, MALLOC_CAP_SPIRAM); same != block) {
      heap_caps_free(same ? same : block); // (a smaller one stays where it is; if not, this is no use)
      break;
    }
    *p++ = {block, reinterpret_cast<uint8_t *>(first), bytes};
    span -= bytes;
    if (!span) {
      ok = true;
      break;
    }
  }
  while (n_useless) {
    heap_caps_free(useless[--n_useless]);
  }
  if (!ok) {
    free_pieces();
  }
  return ok;
}

// how many of the pieces are mapped (all, or what there was before an error); on
// a stack in internal RAM
esp_err_t unmap_pieces(size_t n) {
  esp_err_t err = ESP_OK;
  uintptr_t to = kWindow;
  for (size_t i = 0; i < n && s_pieces[i].pages; to += s_pieces[i++].bytes) {
    if (const esp_err_t e = esp_mmu_unmap(reinterpret_cast<void *>(to)); e != ESP_OK) {
      err = e;
    }
  }
  return err;
}

void hide_pieces() {
  if (const esp_err_t err = on_internal_stack([] { return unmap_pieces(kPieces); }); err != ESP_OK) {
    ESP_LOGE(TAG, "unmapping the core: %s", esp_err_to_name(err));
  }
}

// the pages, a second time at the window
esp_err_t show_pieces() {
  return on_internal_stack([] {
    uintptr_t to = kWindow;
    for (size_t i = 0; i < kPieces && s_pieces[i].pages; to += s_pieces[i++].bytes) {
      esp_paddr_t paddr = 0;
      mmu_target_t target;
      void *mapped = nullptr;
      esp_err_t err = esp_mmu_vaddr_to_paddr(s_pieces[i].pages, &paddr, &target);
      if (err == ESP_OK) {
        // (the driver's bookkeeping: an executable range may not say writable;
        // the MMU entry has no such bits, and the core's data is written fine)
        err = esp_mmu_map_virt(to, paddr, s_pieces[i].bytes, MMU_TARGET_PSRAM0,
                               static_cast<mmu_mem_caps_t>(MMU_MEM_CAP_EXEC | MMU_MEM_CAP_READ | MMU_MEM_CAP_32BIT), 0,
                               &mapped);
      }
      if (err == ESP_OK && mapped != reinterpret_cast<void *>(to)) {
        esp_mmu_unmap(mapped);
        err = ESP_ERR_INVALID_STATE;
      }
      if (err != ESP_OK) {
        unmap_pieces(i);
        return err;
      }
    }
    return static_cast<esp_err_t>(ESP_OK);
  });
}

// the window's pages back to the heap
void release() {
  if (!s_pieces[0].pages) {
    return;
  }
  // (anything of the core's still running would run code that goes now)
  emu::sdk::services::release_leftovers(s_name);
  emu::sdk::memory::unmap();
  sync_window(s_span, true);
  free_fast(); // (first: unmapping may take a task, with a stack in internal RAM)
  hide_pieces();
  free_pieces();
  s_name[0] = '\0';
}

} // namespace

namespace emu::sdk::loader {

const char *loaded() { return s_name; }

void set_internal_reserve(size_t bytes) { s_internal_reserve = bytes; }

void unload() {
  if (s_finish) {
    // its static destructors and atexit handlers (after Core::stop()), as a
    // program's at exit: what they free is the firmware's heap
    const auto finish = s_finish;
    s_finish = nullptr;
    finish(EMU_CORE_ENTRY_FINISH);
  }
  if (s_pieces[0].pages) {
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

  // the fast sections: internal RAM if there is room to spare, else the
  // window after .bss (aligned like their link addresses: the window's
  // address is a page's)
  // (the data first: when there is room for one, a renderer's tables and
  // line buffers gain more than its code, which the cache holds better)
  const size_t internal_before = fast_ram_free();
  size_t end = hdr.mem_size;
  const size_t fast_align = hdr.fast_align ? hdr.fast_align : 16;
  s_fast_data = internal_fast(hdr.fast_data_size + hdr.fast_bss_size, fast_align, false);
  // (P4: whole cache lines, for syncing the code)
  s_fast_code = internal_fast(align_up(hdr.fast_code_size, 128), fast_align, true);
  size_t code_at = 0, data_at = 0; // (their offsets in the window, if there)
  if (hdr.fast_code_size && !s_fast_code.block) {
    code_at = align_up(end, fast_align);
    end = code_at + hdr.fast_code_size;
  }
  if (hdr.fast_data_size + hdr.fast_bss_size && !s_fast_data.block) {
    data_at = align_up(end, fast_align);
    end = data_at + hdr.fast_data_size + hdr.fast_bss_size;
  }
  const size_t span = align_up(end, kSpanUnit);
  if (span > kWindowSize || !alloc_pieces(span)) {
    close(fd);
    free_fast();
    fail(error, error_size, "No %u KB of PSRAM for the %.16s core (%u KB are free, the largest block has %u KB).",
         (unsigned)(span / 1024), hdr.name, (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
         (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    return nullptr;
  }
  // nothing of the blocks may be dirty in the cache before the card's DMA
  // writes them, and after: what reached them through the CPU (a partial last
  // sector, bounce buffers) is written back and nothing stale stays
  const auto sync = [] {
    for (const Piece &p : s_pieces) {
      if (p.pages) {
        esp_cache_msync(p.pages, p.bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
      }
    }
  };
  sync();
  size_t done = 0;
  for (const Piece *p = s_pieces; done < hdr.image_size; p++) {
    const size_t want = hdr.image_size - done < p->bytes ? hdr.image_size - done : p->bytes;
    const size_t got = read_all(fd, p->pages, want);
    done += got;
    if (got != want) {
      break;
    }
  }
  sync();
  bool shown = false; // (at the window)
  const auto fail_free = [&](const char *fmt, auto... args) {
    free_fast();
    if (shown) {
      sync_window(span, true);
      hide_pieces();
    }
    free_pieces();
    fail(error, error_size, fmt, args...);
    return nullptr;
  };
  if (done != hdr.image_size) {
    close(fd);
    return fail_free("Its core file, %s, could not be read (%u of %u bytes).", on_card(path), (unsigned)done,
                     (unsigned)hdr.image_size);
  }
  // from here on through the window, where the pages follow each other, in its
  // data's view
  s_span = span;
  if (const esp_err_t err = show_pieces(); err != ESP_OK) {
    close(fd);
    return fail_free("The core could not be mapped at %p (%s).", reinterpret_cast<void *>(kWindow),
                     esp_err_to_name(err));
  }
  shown = true;
  sync_window(span, false);
  auto *const pages = reinterpret_cast<uint8_t *>(kWindow + kDataAlias);
  if (code_at) {
    s_fast_code.write = pages + code_at;
    s_fast_code.run = kWindow + code_at;
  }
  if (data_at) {
    s_fast_data.write = pages + data_at;
    s_fast_data.run = kWindow + kDataAlias + data_at;
  }
  // the fast sections and their records follow the image
  memset(pages + hdr.image_size, 0, span - hdr.image_size); // .bss (and the window's fast room)
  uint32_t *records = nullptr;
  if (hdr.reloc_count) {
    records = static_cast<uint32_t *>(heap_caps_malloc(4 * hdr.reloc_count, MALLOC_CAP_SPIRAM));
  }
  // (the card's driver knows no memory at the window: a part at a time by a buffer)
  const auto read_fast = [&](const Fast &f, size_t n) {
    if (f.block || !n) {
      return read_all(fd, f.write, n) == n;
    }
    constexpr size_t kPart = 4096;
    auto *const part = static_cast<uint8_t *>(heap_caps_malloc(kPart, MALLOC_CAP_SPIRAM));
    size_t done_fast = 0;
    while (part && done_fast < n) {
      const size_t want = n - done_fast < kPart ? n - done_fast : kPart;
      if (read_all(fd, part, want) != want) {
        break;
      }
      memcpy(f.write + done_fast, part, want);
      done_fast += want;
    }
    heap_caps_free(part);
    return done_fast == n;
  };
  const bool fast_read = (!hdr.reloc_count || records) && read_fast(s_fast_code, hdr.fast_code_size) &&
                         read_fast(s_fast_data, hdr.fast_data_size) &&
                         read_all(fd, reinterpret_cast<uint8_t *>(records), 4 * hdr.reloc_count) == 4 * hdr.reloc_count;
  close(fd);
  const int64_t t1 = esp_timer_get_time();
  if (!fast_read) {
    heap_caps_free(records);
    return fail_free(records || !hdr.reloc_count ? "Its core file, %s, could not be read (it ends early)."
                                                 : "No memory for its core file's relocations (%s).",
                     on_card(path));
  }
  const uint32_t crc = esp_rom_crc32_le(0, pages, hdr.image_size);
  uint32_t extra_crc = 0;
  if (hdr.fast_code_size || hdr.fast_data_size || hdr.reloc_count) {
    extra_crc = esp_rom_crc32_le(extra_crc, s_fast_code.write, hdr.fast_code_size);
    extra_crc = esp_rom_crc32_le(extra_crc, s_fast_data.write, hdr.fast_data_size);
    extra_crc = esp_rom_crc32_le(extra_crc, reinterpret_cast<const uint8_t *>(records), 4 * hdr.reloc_count);
  }
  if (crc != hdr.image_crc32 || extra_crc != hdr.extra_crc32) {
    heap_caps_free(records);
    return fail_free("Its core file, %s, is damaged (CRC %08" PRIx32 ", its header says %08" PRIx32 "). Copy it again.",
                     on_card(path), crc != hdr.image_crc32 ? crc : extra_crc,
                     crc != hdr.image_crc32 ? hdr.image_crc32 : hdr.extra_crc32);
  }
  if (s_fast_data.write) {
    memset(s_fast_data.write + hdr.fast_data_size, 0, hdr.fast_bss_size); // the fast .bss
  }
  const int64_t t2 = esp_timer_get_time();

  // imports: addresses in the image are either view's of the window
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
    heap_caps_free(records);
    return fail_free("The %.16s core needs %u firmware function%s this firmware lacks (%s%s): update the firmware.",
                     hdr.name, n_missing, n_missing == 1 ? "" : "s", missing, n_missing > 3 ? ", ..." : "");
  }
  // the references to and from the moved fast sections
  if (hdr.reloc_count) {
    const intptr_t delta[3] = {0, static_cast<intptr_t>(s_fast_code.run - hdr.fast_code_addr),
                               static_cast<intptr_t>(s_fast_data.run - hdr.fast_data_addr)};
    uint8_t *const base[3] = {pages, s_fast_code.write, s_fast_data.write};
    const size_t limit[3] = {hdr.mem_size, hdr.fast_code_size, hdr.fast_data_size + hdr.fast_bss_size};
    const bool ok = (delta[1] | delta[2]) % static_cast<intptr_t>(fast_align) == 0 &&
                    relocate(records, hdr.reloc_count, delta, base, limit);
    heap_caps_free(records);
    if (!ok) {
      return fail_free("Its core file, %s, is damaged (a relocation does not fit).", on_card(path));
    }
  }
  // fast code in internal RAM: written through the data cache (P4) or the
  // data bus (S3), run through the instruction bus
  if (s_fast_code.block) {
#if CONFIG_IDF_TARGET_ESP32S3
    __asm__ volatile("memw" ::: "memory");
#else
    esp_cache_msync(reinterpret_cast<void *>(s_fast_code.run), s_fast_code.size,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
#endif
  }
  const int64_t t3 = esp_timer_get_time();
  // what was written at the window goes to the pages, and nothing stale stays
  // for the instruction bus
  sync_window(span, true);
  sync_window(span, false);
  snprintf(s_name, sizeof s_name, "%.15s", hdr.name);
  s_core_id = hdr.image_crc32;
  const int64_t t4 = esp_timer_get_time();

  const auto entry = reinterpret_cast<emu_core_entry_t>(static_cast<uintptr_t>(hdr.entry));
  const auto *info = static_cast<const CoreInfo *>(entry(kVersion));
  s_finish = hdr.sdk_version >= ((1u << 16) | 6u) ? entry : nullptr;
  const int64_t t5 = esp_timer_get_time();
  // (a CoreInfo is at least 1.0's; later versions append)
  if (!info || info->size < kCoreInfoSize_1_0 || info->sdk_version != hdr.sdk_version || !info->core) {
    s_finish = nullptr;
    release();
    fail(error, error_size, "The %.16s core did not start (its entry point gave no core).", hdr.name);
    return nullptr;
  }
  ESP_LOGI(TAG,
           "%s %s (SDK %u.%u): %u KB image + %u KB bss, read %lld ms, CRC %lld ms, %u imports %lld us, "
           "sync %lld us, constructors %lld us",
           s_name, hdr.version, (unsigned)(hdr.sdk_version >> 16), (unsigned)(hdr.sdk_version & 0xFFFF),
           (unsigned)(hdr.image_size / 1024), (unsigned)((hdr.mem_size - hdr.image_size) / 1024),
           (t1 - t0) / 1000, (t2 - t1) / 1000, (unsigned)hdr.import_count, t3 - t2, t4 - t3, t5 - t4);
  if (s_pieces[1].pages) {
    size_t n = 0;
    while (n < kPieces && s_pieces[n].pages) {
      n++;
    }
    ESP_LOGI(TAG, "%s: its %u KB are in %u pieces of the PSRAM (the first has %u KB)", s_name, (unsigned)(span / 1024),
             (unsigned)n, (unsigned)(s_pieces[0].bytes / 1024));
  }
  if (hdr.fast_code_size || hdr.fast_data_size + hdr.fast_bss_size) {
    // (a backtrace's fast code addresses: minus the move, they are the .elf's)
    ESP_LOGI(TAG,
             "%s: fast code %u B at 0x%08x (%s, linked at 0x%08x), fast data %u B at 0x%08x (%s), %u relocations; "
             "fast internal RAM free %u KB -> %u KB",
             s_name, (unsigned)hdr.fast_code_size, (unsigned)s_fast_code.run,
             s_fast_code.block ? "internal" : "PSRAM", (unsigned)hdr.fast_code_addr,
             (unsigned)(hdr.fast_data_size + hdr.fast_bss_size), (unsigned)s_fast_data.run,
             s_fast_data.block ? "internal" : "PSRAM", (unsigned)hdr.reloc_count, (unsigned)(internal_before / 1024),
             (unsigned)(fast_ram_free() / 1024));
  }
  return info;
}

} // namespace emu::sdk::loader

namespace emu::sdk::memory {

// (1.14) A second view of a block of PSRAM, by the MMU, as the window's of the
// core's pages is
#if CONFIG_IDF_TARGET_ESP32S3
namespace {
void *s_shown; // the address, or null
size_t s_shown_bytes;
} // namespace

bool map_at(void *address, void *block, size_t bytes) noexcept {
  const auto to = reinterpret_cast<uintptr_t>(address), from = reinterpret_cast<uintptr_t>(block);
  if (!bytes || (to | from | bytes) % kPage || !esp_ptr_external_ram(block)) {
    ESP_LOGE(TAG, "map_at: %u bytes of %p at %p: not whole pages of PSRAM", (unsigned)bytes, block, address);
    return false;
  }
  unmap();
  // (what the caches still have of it is written back, and gone)
  esp_cache_msync(block, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
  esp_paddr_t paddr = 0;
  mmu_target_t target;
  void *mapped = nullptr;
  esp_err_t err = esp_mmu_vaddr_to_paddr(block, &paddr, &target);
  if (err == ESP_OK) {
    err = on_internal_stack([&] {
      return esp_mmu_map_virt(to, paddr, bytes, MMU_TARGET_PSRAM0,
                              static_cast<mmu_mem_caps_t>(MMU_MEM_CAP_READ | MMU_MEM_CAP_WRITE | MMU_MEM_CAP_32BIT |
                                                          MMU_MEM_CAP_8BIT),
                              0, &mapped);
    });
  }
  if (err != ESP_OK || mapped != address) {
    if (err == ESP_OK) {
      on_internal_stack([&] { return esp_mmu_unmap(mapped); });
    }
    ESP_LOGE(TAG, "map_at: %u KB of %p at %p: %s", (unsigned)(bytes / 1024), block, address, esp_err_to_name(err));
    return false;
  }
  esp_cache_msync(address, bytes, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
  s_shown = address;
  s_shown_bytes = bytes;
  return true;
}

void unmap() noexcept {
  if (!s_shown) {
    return;
  }
  esp_cache_msync(s_shown, s_shown_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
  if (auto err = on_internal_stack([] { return esp_mmu_unmap(s_shown); }); err != ESP_OK) {
    ESP_LOGE(TAG, "unmapping %p: %s", s_shown, esp_err_to_name(err));
    return; // (it is still there: the next call tries again)
  }
  s_shown = nullptr;
}
#else
bool map_at(void *, void *, size_t) noexcept { return false; }
void unmap() noexcept {}
#endif

} // namespace emu::sdk::memory

namespace emu::sdk {
inline namespace v1 {
namespace host {
uint32_t core_id() noexcept { return s_core_id; }
} // namespace host
} // namespace v1
} // namespace emu::sdk
