// emu-sdk's self-test core: every service of include/emu/sdk.hpp and every
// kind of import abi/*.abi lets a core make, checked from inside a core on a
// real firmware. The library-level tests (tools/run_tests.py) cannot see
// what only the firmware decides: that its export table points at the right
// functions, and that they behave for a core (errno, stdio, files, time,
// thread-local state, atomics on the core's memory, ...).
//
// Use: put selftest.core in place of a core file the firmware loads (e.g.
// as nes.core) and start any game of that console. It prints a line per
// check and "selftest: N checks, M failed" to the console, writes the same
// to emu_sdk_selftest.txt next to the game (a console over USB may drop
// lines; delete the file afterwards; from 1.6 an unload leaves
// emu_sdk_selftest_exit.txt there too, which the next launch checks and deletes), then shows a test pattern until the
// game is quit: green when every check passed, red when one failed. The
// cart's calls (pause menu, reset, save and load states, stop) print a line
// each.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <csetjmp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <pthread.h>

#if SELFTEST_ESPP
#include "logger.hpp"
#include "task.hpp"
#include "timer.hpp"
#endif

#include <dirent.h>
#include <fcntl.h>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "emu/fast.h"
#include "emu/sdk.hpp"

namespace sdk = emu::sdk;

namespace {

int g_checks, g_failed;
std::string g_report; // every line, for the report file

bool check(bool ok, const char *what) {
  g_checks++;
  if (!ok) {
    g_failed++;
  }
  sdk::console::print(ok ? sdk::console::Level::Info : sdk::console::Level::Error, "selftest: %s %s",
                      ok ? "ok  " : "FAIL", what);
  g_report += std::string(ok ? "ok    " : "FAIL  ") + what + "\n";
  return ok;
}

// a static constructor: the entry point runs them before anything else
struct Constructed {
  int value = 0;
  Constructed() { value = 42; }
};
Constructed g_constructed;

// a function-local static with a dynamic initialiser (a guard variable:
// atomics, which are firmware functions on the S3)
int guarded() {
  static const int value = static_cast<int>(sdk::timer::now_us() & 1) + 7;
  return value;
}

// atomics on the core's own memory (PSRAM)
std::atomic<uint8_t> g_a8{0};
std::atomic<uint16_t> g_a16{0};
std::atomic<int> g_a32{0};
std::atomic<uint64_t> g_a64{0};
std::atomic_flag g_flag = ATOMIC_FLAG_INIT;

void check_memory() {
  void *p = malloc(1000);
  if (check(p != nullptr, "malloc")) {
    memset(p, 0x5A, 1000);
    auto *q = static_cast<uint8_t *>(realloc(p, 5000));
    check(q && q[0] == 0x5A && q[999] == 0x5A, "realloc keeps the bytes");
    free(q ? q : p);
  }
  auto *z = static_cast<uint8_t *>(calloc(100, 10));
  bool zero = z != nullptr;
  for (int i = 0; zero && i < 1000; i++) {
    zero = z[i] == 0;
  }
  check(zero, "calloc zeroes");
  free(z);
  void *a = aligned_alloc(64, 640);
  check(a && (reinterpret_cast<uintptr_t>(a) & 63) == 0, "aligned_alloc");
  free(a);
  void *m = memalign(128, 100);
  check(m && (reinterpret_cast<uintptr_t>(m) & 127) == 0, "memalign");
  free(m);
  void *pm = nullptr;
  check(posix_memalign(&pm, 256, 100) == 0 && pm && (reinterpret_cast<uintptr_t>(pm) & 255) == 0, "posix_memalign");
  free(pm);

  // the SDK's allocator
  bool all = true;
  for (auto kind : {sdk::memory::Kind::Any, sdk::memory::Kind::Psram, sdk::memory::Kind::Internal,
                    sdk::memory::Kind::Dma}) {
    auto *b = static_cast<uint8_t *>(sdk::memory::alloc(512, kind, 64));
    all = all && b && (reinterpret_cast<uintptr_t>(b) & 63) == 0;
    if (b) {
      memset(b, 0xA5, 512);
      all = all && b[511] == 0xA5;
      sdk::memory::free(b);
    }
  }
  check(all, "memory::alloc of every kind, aligned");
  const size_t used = sdk::memory::pool_used();
  auto *pool = static_cast<uint8_t *>(sdk::memory::pool_alloc(1000));
  check(pool && pool[0] == 0 && pool[999] == 0 && sdk::memory::pool_used() >= used + 1000,
        "memory::pool_alloc zeroes and counts");
  sdk::memory::pool_clear();
  check(sdk::memory::pool_used() == 0, "memory::pool_clear");
  const size_t internal = sdk::memory::free_bytes(sdk::memory::Kind::Internal);
  void *probe = sdk::memory::alloc(4096, sdk::memory::Kind::Internal, 0);
  const size_t internal_after = sdk::memory::free_bytes(sdk::memory::Kind::Internal);
  sdk::memory::free(probe);
  check(probe && internal_after + 4096 <= internal && sdk::memory::largest_free(sdk::memory::Kind::Psram) > 4096 &&
            sdk::memory::free_bytes(sdk::memory::Kind::Any) >= internal,
        "memory::free_bytes, largest_free (1.1)");

  // C++: new / delete, the containers (libstdc++ in the core)
  int *arr = new int[100];
  arr[99] = 7;
  const bool newed = arr[99] == 7;
  delete[] arr;
  check(newed, "new[] / delete[]");
  std::vector<int> v(10000);
  for (int i = 0; i < 10000; i++) {
    v[i] = 10000 - i;
  }
  std::sort(v.begin(), v.end());
  std::map<std::string, int> names{{"b", 2}, {"a", 1}};
  std::string s = "emu";
  s += "-sdk " + std::to_string(123);
  auto owned = std::make_unique<std::string>(s);
  std::function<int(int)> twice = [](int x) { return 2 * x; };
  check(v.front() == 1 && v.back() == 10000 && names.begin()->first == "a" && *owned == "emu-sdk 123" &&
            twice(21) == 42,
        "std::vector, sort, map, string, unique_ptr, function");
}

// (1.8) an arena over a block of the core's own
void check_arena() {
  constexpr size_t kBlock = 64 * 1024;
  void *block = sdk::memory::alloc(kBlock, sdk::memory::Kind::Psram, 0);
  sdk::memory::Arena *arena = block ? sdk::memory::arena_create(block, kBlock) : nullptr;
  bool ok = arena != nullptr;
  if (arena) {
    const auto empty = sdk::memory::arena_info(arena);
    auto *a = static_cast<uint8_t *>(sdk::memory::arena_alloc(arena, 100, 0));
    auto *b = static_cast<uint8_t *>(sdk::memory::arena_alloc(arena, 256, 64));
    ok = a && b && (reinterpret_cast<uintptr_t>(b) & 63) == 0 && a >= block &&
         a < static_cast<uint8_t *>(block) + kBlock && sdk::memory::arena_size(arena, a) >= 100;
    if (a) {
      memset(a, 0x5A, 100);
      a = static_cast<uint8_t *>(sdk::memory::arena_realloc(arena, a, 1000));
      ok = ok && a && a[0] == 0x5A && a[99] == 0x5A && sdk::memory::arena_size(arena, a) >= 1000;
    }
    const auto used = sdk::memory::arena_info(arena);
    ok = ok && used.allocated_blocks == 2 && used.free_bytes < empty.free_bytes;
    sdk::memory::arena_free(arena, a);
    sdk::memory::arena_free(arena, b);
    const auto freed = sdk::memory::arena_info(arena);
    ok = ok && freed.allocated_blocks == 0 && freed.free_bytes == empty.free_bytes &&
         freed.minimum_free <= used.free_bytes;
    sdk::memory::arena_destroy(arena);
  }
  sdk::memory::free(block);
  check(ok, "memory::arena_create, alloc, realloc, size, info, free, destroy (1.8)");
}

// (1.9) a task's FreeRTOS handle, a task suspending itself, spinlocks,
// the core's build id, a 2D fill
extern "C" void *xTaskGetCurrentTaskHandle(void);
std::atomic<void *> s_seen_handle{nullptr};
std::atomic<int> s_self_suspend_step{0};
void suspends_itself(void *arg) {
  // (it may run before start() returned its Task to the caller)
  auto *const *mine = static_cast<sdk::task::Task *const *>(arg);
  while (!__atomic_load_n(mine, __ATOMIC_ACQUIRE)) {
    sdk::timer::sleep_us(1000);
  }
  s_seen_handle = xTaskGetCurrentTaskHandle();
  s_self_suspend_step = 1;
  sdk::task::suspend(__atomic_load_n(mine, __ATOMIC_ACQUIRE));
  s_self_suspend_step = 2; // (after another task's resume())
}
void check_1_9() {
  static sdk::task::Task *task = nullptr;
  __atomic_store_n(&task, sdk::task::start("selfsusp", suspends_itself, &task, 4096, 0, -1), __ATOMIC_RELEASE);
  bool ok = task != nullptr;
  for (int i = 0; ok && i < 200 && s_self_suspend_step != 1; i++) {
    sdk::timer::sleep_us(1000);
  }
  sdk::timer::sleep_us(5000);
  ok = ok && s_self_suspend_step == 1 && sdk::task::native_handle(task) == s_seen_handle;
  if (task) {
    sdk::task::resume(task);
    sdk::task::join(task);
  }
  check(ok && s_self_suspend_step == 2, "task::native_handle, suspend (the caller), resume (1.9)");
  sdk::sync::Spinlock lock = sdk::sync::kSpinlockFree;
  sdk::sync::critical_enter(&lock);
  sdk::sync::critical_enter(&lock); // (recursive)
  const bool held = lock.count == 2;
  sdk::sync::critical_exit(&lock);
  sdk::sync::critical_exit(&lock);
  check(held && lock.count == 0 && lock.owner == sdk::sync::kSpinlockFree.owner,
        "sync::critical_enter, critical_exit (1.9)");
  check(sdk::host::core_id() != 0, "host::core_id (1.9)");
  check(__FILE__[0] != '/', "a source's name without this machine's folders: " __FILE__);
  // a 2D fill: none on a board without the engine; else the rectangle only
  constexpr uint32_t kW = 64, kH = 32;
  auto *img = static_cast<uint16_t *>(sdk::memory::alloc(kW * kH * 2, sdk::memory::Kind::Psram, 64));
  bool fill_ok = img != nullptr;
  bool filled = false;
  if (img) {
    for (uint32_t i = 0; i < kW * kH; i++) {
      img[i] = 0x1234;
    }
    filled = sdk::video::fill16(img, kW, kH, 8, 4, 16, 8, 0xF800);
    if (filled) {
      for (uint32_t y = 0; y < kH; y++) {
        for (uint32_t x = 0; x < kW; x++) {
          const bool in = x >= 8 && x < 24 && y >= 4 && y < 12;
          fill_ok = fill_ok && img[y * kW + x] == (in ? 0xF800 : 0x1234);
        }
      }
    }
    sdk::memory::free(img);
  }
  char what[64];
  snprintf(what, sizeof what, "video::fill16 (1.9: %s)", filled ? "filled" : "no 2D engine");
  check(fill_ok, what);
}

// (1.10) a static task whose control block is the core's .bss (FreeRTOS
// wants internal RAM: the firmware uses its own)
alignas(8) uint8_t s_bss_tcb[sdk::task::kTaskControlBytes];
std::atomic<int> s_static_ran{0};
void static_body(void *) { s_static_ran = 1; }
void check_1_10() {
  void *stack = sdk::memory::alloc(4096, sdk::memory::Kind::Psram, 16);
  sdk::task::Task *t = stack ? sdk::task::start_static("selfstat", static_body, nullptr, stack, 4096, s_bss_tcb, 0, -1)
                             : nullptr;
  if (t) {
    sdk::task::join(t);
  }
  sdk::memory::free(stack);
  check(t && s_static_ran == 1, "task::start_static, its control block in the core's .bss (1.10)");
}

// (1.11) the touch layouts, the pad's own buttons, overlays, the display
// size hint: what a board without them answers is valid too
// 1.14: a block of PSRAM at a second address; and a longjmp from deep calls while a task over this one runs each
// millisecond (the ESP32-S3's has to be the one that may be interrupted: core/longjmp_esp32s3.c)
__attribute__((noinline)) int deep(int n, jmp_buf &jb, volatile int *left) {
  if (n == 0) {
    longjmp(jb, 7);
  }
  const int below = deep(n - 1, jb, left);
  *left = below;
  return below + n;
}
void interrupts(void *arg) {
  auto *stop = static_cast<std::atomic<bool> *>(arg);
  jmp_buf jb;
  volatile int left = 0;
  while (!stop->load()) {
    if (setjmp(jb) == 0) {
      deep(9, jb, &left);
    }
    sdk::timer::sleep_us(1000);
  }
}
void check_1_14() {
  constexpr size_t kPage = 64 * 1024, kBytes = 2 * kPage;
  auto *const block = static_cast<uint32_t *>(sdk::memory::alloc(kBytes, sdk::memory::Kind::Psram, kPage));
  auto *const other = reinterpret_cast<uint32_t *>(0x3D000000);
#if defined(__XTENSA__)
  bool same = block != nullptr;
  if (block) {
    for (size_t i = 0; i < kBytes / 4; i++) {
      block[i] = i * 2654435761u;
    }
    same = sdk::memory::map_at(other, block, kBytes);
    for (size_t i = 0; same && i < kBytes / 4; i++) {
      same = other[i] == i * 2654435761u;
      other[i] = ~other[i];
    }
    const bool refused = !sdk::memory::map_at(other + 1, block, kBytes) && !sdk::memory::map_at(other, block, 4096) &&
                         other[1] == ~2654435761u; // (and the view that there was stays)
    sdk::memory::unmap();
    for (size_t i = 0; same && i < kBytes / 4; i++) {
      same = block[i] == ~(i * 2654435761u);
    }
    same = same && refused && sdk::memory::map_at(other, block, kBytes);
    sdk::memory::unmap();
    sdk::memory::unmap(); // (nothing)
  }
  check(same, "memory::map_at, unmap: a block at 0x3D000000 (1.14)");
#else
  check(!sdk::memory::map_at(other, block, kBytes), "memory::map_at: none on this chip (1.14)");
#endif
  sdk::memory::free(block);

  std::atomic<bool> stop{false};
  sdk::task::Task *t = sdk::task::start("selfjump", interrupts, &stop, 4096, 1, sdk::task::cpu());
  jmp_buf jb;
  volatile int rounds = 0, wrong = 0, left = 0;
  while (rounds < 100000) {
    const int got = setjmp(jb);
    if (got == 0) {
      deep(5 + rounds % 7, jb, &left);
      wrong = wrong + 1; // (it does not return)
    } else if (got != 7) {
      wrong = wrong + 1;
    }
    rounds = rounds + 1;
  }
  stop = true;
  sdk::task::join(t);
  check(t && wrong == 0, "longjmp, 100000 times while another task runs (1.14)");
}

void check_1_11() {
  const auto scr = sdk::video::screen();
  check((scr.width == 0 && scr.height == 0) || (scr.width >= 160 && scr.height >= 120),
        "video::screen (1.11)");
  const uint32_t look = sdk::input::touch_look_percent();
  check(look >= 10 && look <= 1000, "input::touch_look_percent (1.11)");
  const auto all = sdk::input::buttons().bits;
  check((sdk::input::pad_buttons().bits & ~all) == 0, "input::pad_buttons (1.11)");
  const auto pad = sdk::input::pad();
  check((pad.flags & ~(sdk::input::kHat | sdk::input::kTriggers)) == 0 && (pad.hat & ~0xFu) == 0 &&
            (pad.shoulders & ~3u) == 0,
        "input::pad (1.11)");
  static const sdk::input::TouchLayout layout = [] {
    sdk::input::TouchLayout t{};
    t.size = sizeof t;
    t.num_sticks = 1;
    t.sticks[0] = {0, 0, 200, 200, 80, 100, 100, sdk::input::kStickMove, 0, "MOVE"};
    t.num_buttons = 1;
    t.buttons[0] = {300, 100, 40, 0, -1, {}, "A"};
    return t;
  }();
  sdk::input::set_touch_layout(layout);
  sdk::input::set_touch_mode(sdk::input::TouchMode::Custom);
  const auto tc = sdk::input::touch_controls();
  sdk::input::set_touch_mode(sdk::input::TouchMode::Gamepad);
  check((tc.buttons & ~1u) == 0, "input::set_touch_layout, set_touch_mode, touch_controls (1.11)");
  sdk::video::display_size(320, 240);
  check(sdk::video::wait_frame(500000), "video::wait_frame (1.11)");
}

void check_libc() {
  // errno: the firmware's thread-local variable, through __errno()
  errno = 0;
  const long big = strtol("99999999999999999999", nullptr, 10);
  check(big == LONG_MAX && errno == ERANGE, "errno from strtol (ERANGE)");
  errno = 0;
  const double bad = log(-1.0);
  check(std::isnan(bad) && (!(math_errhandling & MATH_ERRNO) || errno == EDOM), "errno from log(-1) (EDOM)");
  check(strerror(ENOENT) && strlen(strerror(ENOENT)) > 0, "strerror");

  // formatting (the firmware's stdio)
  char buf[96];
  snprintf(buf, sizeof buf, "%d %.3f %s %llx %5.1e", -42, 3.14159, "ok", 0x123456789abcULL, 12345.678);
  check(strcmp(buf, "-42 3.142 ok 123456789abc 1.2e+04") == 0, "snprintf (ints, floats, 64-bit)");
  int i = 0;
  float f = 0;
  check(sscanf("17 2.5", "%d %f", &i, &f) == 2 && i == 17 && f == 2.5f, "sscanf");
  check(printf("selftest: printf reaches the console\n") > 0, "printf");
  fflush(stdout);
  check(stdout != nullptr && stderr != nullptr && stdin != nullptr, "stdin / stdout / stderr");
  check(atoi("-123") == -123 && strtod("2.5e3", nullptr) == 2500.0 && strtoul("ff", nullptr, 16) == 255,
        "atoi, strtod, strtoul");

  // state the C library keeps per thread (picolibc: the firmware's)
  srand(7);
  const int r1 = rand();
  srand(7);
  check(rand() == r1, "srand / rand repeat");
  srandom(9);
  const long r2 = random();
  srandom(9);
  check(random() == r2, "srandom / random repeat");
  srand48(5);
  const long r3 = lrand48();
  srand48(5);
  check(lrand48() == r3, "srand48 / lrand48 repeat");
  char words[] = "a,b;c";
  const char *t1 = strtok(words, ",;");
  const char *t2 = strtok(nullptr, ",;");
  const char *t3 = strtok(nullptr, ",;");
  check(t1 && t2 && t3 && !strcmp(t1, "a") && !strcmp(t2, "b") && !strcmp(t3, "c") && !strtok(nullptr, ",;"),
        "strtok");

  // pure functions linked into the core
  int sorted[] = {5, 3, 9, 1};
  qsort(sorted, 4, sizeof(int), [](const void *x, const void *y) {
    return *static_cast<const int *>(x) - *static_cast<const int *>(y);
  });
  const int key = 9;
  check(sorted[0] == 1 && sorted[3] == 9 &&
            bsearch(&key, sorted, 4, sizeof(int),
                    [](const void *x, const void *y) {
                      return *static_cast<const int *>(x) - *static_cast<const int *>(y);
                    }) == &sorted[3],
        "qsort, bsearch");
  char text[] = "emulator sdk";
  check(strstr(text, "sdk") == text + 9 && strchr(text, 'l') == text + 3 && toupper('q') == 'Q' &&
            isalpha('z') && memcmp(text, "emulates", 6) == 0 && memcmp(text, "emulates", 7) > 0,
        "string and ctype functions");
  volatile int64_t big64 = 1234567890123LL;
  volatile uint64_t u64 = 0xFFFFFFFFFFULL;
  check(big64 / 7 == 176366841446LL && big64 % 7 == 1 && u64 * 3 == 0x2FFFFFFFFFDULL &&
            static_cast<int64_t>(static_cast<double>(big64)) == 1234567890123LL,
        "64-bit division, multiplication, conversion (libgcc)");
  check(fabsf(sqrtf(2.0f) - 1.41421356f) < 1e-6f && fabs(sin(0.5) - 0.479425538604203) < 1e-12 &&
            pow(2.0, 10.0) == 1024.0 && floor(-1.5) == -2.0 && fabs(fmod(7.5, 2.0) - 1.5) < 1e-12 &&
            fabsf(expf(1.0f) - 2.7182818f) < 1e-5f,
        "math (libm)");
}

void check_time() {
  const int64_t t0 = sdk::timer::now_us();
  sdk::timer::sleep_us(20000);
  const int64_t slept = sdk::timer::now_us() - t0;
  check(slept >= 19000 && slept < 200000, "timer::sleep_us(20 ms) / now_us");
  const int64_t t1 = sdk::timer::now_us();
  usleep(5000);
  check(sdk::timer::now_us() - t1 >= 4500, "usleep");
  struct timeval tv {};
  check(gettimeofday(&tv, nullptr) == 0 && time(nullptr) >= 0, "gettimeofday, time");
  struct timespec a {}, b {};
  check(clock_gettime(CLOCK_MONOTONIC, &a) == 0 && clock_gettime(CLOCK_MONOTONIC, &b) == 0 &&
            (b.tv_sec > a.tv_sec || (b.tv_sec == a.tv_sec && b.tv_nsec >= a.tv_nsec)),
        "clock_gettime (monotonic)");
  const time_t fixed = 1700000000; // 2023-11-14 22:13:20 UTC
  struct tm tm {};
  char date[32] = "";
  check(gmtime_r(&fixed, &tm) && tm.tm_year == 123 && tm.tm_mon == 10 && tm.tm_mday == 14 && tm.tm_hour == 22 &&
            strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S", &tm) > 0 && !strcmp(date, "2023-11-14 22:13:20"),
        "gmtime_r, strftime");
}

// -- 1.1: tasks and semaphores --
struct PingPong {
  sdk::sync::Semaphore *ping = nullptr, *pong = nullptr;
  int rounds = 0, cpu = -1;
};

void pong(void *arg) {
  auto *p = static_cast<PingPong *>(arg);
  p->cpu = sdk::task::cpu();
  for (int i = 0; i < 100; i++) {
    if (!sdk::sync::take(p->ping, 1000000)) {
      return;
    }
    p->rounds++;
    sdk::sync::give(p->pong);
  }
}

std::atomic<int> g_shared{0};

void add_10000(void *) {
  for (int i = 0; i < 10000; i++) {
    g_shared.fetch_add(1);
  }
}

// 1.3: a task that counts until told to stop (suspended meanwhile: it
// counts nothing), and one that waits for a mutex
struct Counter {
  std::atomic<int> count{0};
  std::atomic<bool> stop{false};
  bool psram_stack = false;
};
void count_up(void *arg) {
  auto *c = static_cast<Counter *>(arg);
  int local = 0; // (on the stack: PSRAM's when started so)
  const auto a = reinterpret_cast<uintptr_t>(&local);
#if defined(__riscv) // the P4's PSRAM is mapped from 0x48000000
  c->psram_stack = a >= 0x48000000 && a < 0x4C000000;
#else // the S3's data bus maps it from 0x3C000000
  c->psram_stack = a >= 0x3C000000 && a < 0x3E000000;
#endif
  while (!c->stop) {
    c->count++;
    sdk::timer::sleep_us(1000);
  }
}
struct Locked {
  sdk::sync::Mutex *m;
  std::atomic<bool> got{false};
};
void wait_for_lock(void *arg) {
  auto *l = static_cast<Locked *>(arg);
  if (sdk::sync::lock(l->m, sdk::sync::kForever)) {
    l->got = true;
    sdk::sync::unlock(l->m);
  }
}

// (does one piece of work, then waits for the next, which never comes)
struct Waiter {
  sdk::sync::Semaphore *work;
  std::atomic<bool> done{false};
};
void wait_for_work(void *arg) {
  auto *w = static_cast<Waiter *>(arg);
  for (;;) {
    sdk::sync::take(w->work, sdk::sync::kForever);
    w->done = true;
  }
}

void check_tasks_1_3() {
  Counter c;
  sdk::task::Task *t = sdk::task::start("selftest count", count_up, &c, 4096, 0, -1, sdk::memory::Kind::Psram);
  sdk::timer::sleep_us(20000);
  sdk::task::suspend(t);
  sdk::timer::sleep_us(2000);
  const int at_suspend = c.count;
  sdk::timer::sleep_us(30000);
  const int while_suspended = c.count - at_suspend;
  sdk::task::resume(t);
  sdk::timer::sleep_us(20000);
  const int after_resume = c.count - at_suspend;
  c.stop = true;
  sdk::task::join(t);
  check(t && c.psram_stack && at_suspend > 0 && while_suspended == 0 && after_resume > 0,
        "task with a PSRAM stack, suspend, resume (1.3)");

  Locked l{sdk::sync::mutex()};
  bool ok = l.m && sdk::sync::lock(l.m, 0) && sdk::sync::lock(l.m, 0); // (twice: recursive)
  sdk::task::Task *w = sdk::task::start("selftest lock", wait_for_lock, &l, 4096, 0, -1);
  sdk::timer::sleep_us(20000);
  const bool waited = !l.got;
  sdk::sync::unlock(l.m);
  sdk::timer::sleep_us(5000);
  const bool still_held = !l.got; // (locked twice: one unlock still holds it)
  sdk::sync::unlock(l.m);
  sdk::task::join(w);
  check(ok && w && waited && still_held && l.got, "recursive mutex: locked twice, another task waits for both unlocks (1.3)");
  sdk::sync::destroy(l.m);

  // a task that never returns, deleted where it is
  Counter k;
  sdk::task::Task *stuck = sdk::task::start("selftest stuck", count_up, &k, 4096, 0, -1);
  sdk::timer::sleep_us(10000);
  sdk::task::kill(stuck);
  const int at_kill = k.count;
  sdk::timer::sleep_us(20000);
  check(stuck && at_kill > 0 && k.count == at_kill, "task::kill (1.3)");

  // and one on the other CPU, deleted as it goes to wait without end: at a
  // little later point each time. (A firmware whose kill() tells it only once
  // stands still here.)
  constexpr int kRounds = 400;
  int killed = 0;
  sdk::console::print(sdk::console::Level::Info, "selftest: %d tasks killed on their way into a wait", kRounds);
  for (int i = 0; i < kRounds; i++) {
    Waiter w{sdk::sync::semaphore(1, 0)};
    sdk::task::Task *t = w.work ? sdk::task::start("selftest wait", wait_for_work, &w, 4096, 0, 1 - sdk::task::cpu())
                                : nullptr;
    if (!t) {
      break;
    }
    sdk::sync::give(w.work);
    while (!w.done) {
    }
    for (volatile int spin = 0; spin < i; spin++) {
    }
    sdk::task::kill(t);
    sdk::sync::destroy(w.work);
    killed++;
  }
  check(killed == kRounds, "task::kill: a task about to wait, on the other CPU");
}

// 1.3: threads, the firmware's POSIX threads under libstdc++'s. (FreeRTOS's
// calls by hand: this core does not build compat/'s headers.)
extern "C" {
void *xTaskGetCurrentTaskHandle(void);
uint32_t uxTaskPriorityGet(void *task);
void vTaskPrioritySet(void *task, uint32_t priority);
char *pcTaskGetName(void *task);
int32_t xTaskGetCoreID(void *task);
}
// (a global std::mutex: never destroyed, as a core's statics are not, so the
// firmware frees its FreeRTOS mutex when the game ends)
std::mutex g_global_mutex;
std::atomic<int> g_key_destroyed{0};

void check_threads_1_3() {
  // std::thread, join, a value back
  int got = 0;
  std::thread t([&got] { got = 42; });
  t.join();
  check(got == 42, "std::thread, join (1.3)");

  // a mutex and a condition variable: 100 hand-offs between two threads
  {
    std::mutex m;
    std::condition_variable cv;
    int turn = 0, rounds = 0;
    std::thread other([&] {
      for (int i = 0; i < 100; i++) {
        std::unique_lock<std::mutex> l(m);
        cv.wait(l, [&] { return turn == 1; });
        turn = 0;
        rounds++;
        cv.notify_all();
      }
    });
    bool ok = true;
    for (int i = 0; i < 100 && ok; i++) {
      std::unique_lock<std::mutex> l(m);
      turn = 1;
      cv.notify_all();
      ok = cv.wait_for(l, std::chrono::seconds(1), [&] { return turn == 0; });
    }
    other.join();
    check(ok && rounds == 100, "std::mutex, std::condition_variable: 100 hand-offs, wait_for (1.3)");
  }

  // wait_for's timeout, and a static mutex (the firmware makes it on first use)
  {
    std::unique_lock<std::mutex> l(g_global_mutex);
    std::condition_variable cv;
    const auto t0 = std::chrono::steady_clock::now();
    const bool woke = cv.wait_for(l, std::chrono::milliseconds(20), [] { return false; });
    const auto waited = std::chrono::steady_clock::now() - t0;
    check(!woke && waited >= std::chrono::milliseconds(19) && waited < std::chrono::milliseconds(200),
          "condition_variable::wait_for times out; a global std::mutex (1.3)");
  }

  // std::call_once from two threads
  {
    std::once_flag once;
    std::atomic<int> calls{0};
    auto f = [&] { std::call_once(once, [&] { calls++; }); };
    std::thread a(f), b(f);
    a.join();
    b.join();
    check(calls == 1, "std::call_once (1.3)");
  }

  // a key's destructor runs when its thread ends
  {
    pthread_key_t key;
    const bool made = pthread_key_create(&key, [](void *) { g_key_destroyed++; }) == 0;
    std::thread k([&] { pthread_setspecific(key, &key); });
    k.join();
    check(made && g_key_destroyed == 1, "pthread key, its destructor at the thread's end (1.3)");
    pthread_key_delete(key);
  }

  // thread_config: name, PSRAM stack, CPU, priority
  {
    const int me = sdk::task::cpu();
    const sdk::task::ThreadConfig c{
        .size = sizeof(sdk::task::ThreadConfig),
        .name = "selftest thr",
        .stack_bytes = 8192,
        .priority = 3,
        .cpu = 1 - me,
        .stack = sdk::memory::Kind::Psram,
    };
    const bool set = sdk::task::thread_config(&c);
    char name[20] = {};
    int cpu = -1;
    uint32_t prio = 0;
    bool psram = false;
    std::thread th([&] {
      strncpy(name, pcTaskGetName(nullptr), sizeof name - 1);
      cpu = xTaskGetCoreID(xTaskGetCurrentTaskHandle());
      prio = uxTaskPriorityGet(nullptr);
      int local = 0;
      const auto a = reinterpret_cast<uintptr_t>(&local);
#if defined(__riscv)
      psram = a >= 0x48000000 && a < 0x4C000000;
#else
      psram = a >= 0x3C000000 && a < 0x3E000000;
#endif
    });
    th.join();
    sdk::task::thread_config(nullptr);
    check(set && strcmp(name, "selftest thr") == 0 && cpu == 1 - me && prio == 3 && psram,
          "task::thread_config: name, CPU, priority, PSRAM stack (1.3)");
  }

  // the game's task's priority: changed here, put back by the firmware when
  // the game ends (its log says nothing about it; the next launch's line
  // shows the priority it starts with)
  {
    // (left raised: the firmware must put it back)
    const uint32_t before = uxTaskPriorityGet(nullptr);
    vTaskPrioritySet(nullptr, before + 1);
    char what[120];
    snprintf(what, sizeof what,
             "vTaskPrioritySet on the game's task: %u -> %u (the same on the next launch: put back) (1.3)",
             static_cast<unsigned>(before), static_cast<unsigned>(uxTaskPriorityGet(nullptr)));
    check(uxTaskPriorityGet(nullptr) == before + 1, what);
  }
}

#if SELFTEST_ESPP
// espp's own Task, Timer, Logger and fmt, built into the core (ESPP)
void check_espp() {
  using namespace std::chrono_literals;
  {
    std::atomic<int> runs{0};
    auto task = espp::Task::make_unique(
        {.callback = [&](std::mutex &m, std::condition_variable &cv, bool &notified) {
           runs++;
           std::unique_lock<std::mutex> l(m);
           cv.wait_for(l, 10s, [&] { return notified; });
           return false;
         },
         .task_config = {.name = "selftest espp", .stack_size_bytes = 4096, .priority = 5}});
    const bool started = task->start();
    std::this_thread::sleep_for(20ms);
    const auto t0 = std::chrono::steady_clock::now();
    task->stop();
    const auto took = std::chrono::steady_clock::now() - t0;
    check(started && runs >= 1 && took < 100ms, "espp::Task: its mutex, condition variable, stop() wakes it (1.3)");
  }
  {
    std::atomic<int> ticks{0};
    espp::Timer timer({.name = "selftest timer", .period = 10ms, .callback = [&] {
                         ticks++;
                         return false;
                       }});
    std::this_thread::sleep_for(205ms);
    timer.stop();
    const int n = ticks;
    sdk::console::print(sdk::console::Level::Info, "selftest: espp::Timer at 10 ms: %d in 205 ms", n);
    check(n >= 15 && n <= 25, "espp::Timer, every 10 ms (1.3)");
  }
  {
    espp::Logger log({.tag = "selftest", .level = espp::Logger::Verbosity::INFO});
    log.info("espp's Logger in a core: {} {:.2f}", 42, 3.14159);
    check(fmt::format("{:>6.2f}|{:#x}|{}", 3.14159, 255, std::string("s")) == "  3.14|0xff|s", "fmt::format (1.3)");
  }
}
#endif

// what a core leaves (on purpose, last): the firmware ends and frees them
// when the game ends, and its log says so ("deleted 1 thread(s) still
// running", "freed ... it left")
std::thread *g_left_running;
std::mutex *g_left_mutex;
void leave_threads() {
  g_left_running = new std::thread([] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  });
  g_left_mutex = new std::mutex;
  g_left_mutex->lock();
  g_left_mutex->unlock();
  pthread_key_t key;
  pthread_key_create(&key, [](void *) {});
  sdk::console::print(sdk::console::Level::Info,
                      "selftest: left a thread running, a mutex and a key: the firmware ends and frees them");
}

// 1.6: code the core writes and runs; static destructors / atexit at unload
std::string g_exit_marker; // (where the atexit handler writes; a static with a destructor too)
void check_1_6(const sdk::LaunchInfo &game) {
  void *code = sdk::memory::alloc_code(64, 64);
#if defined(__riscv)
  bool ran = false;
  if (code) {
    // li a0, 42 ; ret
    const uint32_t insns[] = {0x02a00513u, 0x00008067u};
    memcpy(code, insns, sizeof insns);
    sdk::memory::sync_code(code, sizeof insns);
    ran = reinterpret_cast<int (*)(void)>(code)() == 42;
  }
  check(code && ran, "memory::alloc_code, sync_code: written code runs (1.6)");
#else
  check(!code, "memory::alloc_code: none on the ESP32-S3 (1.6)");
#endif
  sdk::memory::free(code);

  // the last unload ran this core's atexit handlers: the marker it left
  std::string dir = game.rom_path ? game.rom_path : "";
  dir = dir.substr(0, dir.rfind('/'));
  g_exit_marker = dir + "/emu_sdk_selftest_exit.txt";
  FILE *f = fopen(g_exit_marker.c_str(), "rb");
  if (f) {
    fclose(f);
    remove(g_exit_marker.c_str());
    check(true, "atexit / static destructors ran at the last unload (1.6)");
  } else {
    sdk::console::print(sdk::console::Level::Info,
                        "selftest: no marker from a last unload (the first run): launch again to check atexit (1.6)");
  }
  atexit([] {
    if (FILE *m = fopen(g_exit_marker.c_str(), "wb")) {
      fputs("atexit ran\n", m);
      fclose(m);
    }
  });
}

void check_tasks() {
  PingPong p;
  p.ping = sdk::sync::semaphore(1, 0);
  p.pong = sdk::sync::semaphore(1, 0);
  const int me = sdk::task::cpu();
  sdk::task::Task *t = sdk::task::start("selftest pong", pong, &p, 4096, 0, 1 - me);
  bool ok = p.ping && p.pong && t;
  for (int i = 0; ok && i < 100; i++) {
    sdk::sync::give(p.ping);
    ok = sdk::sync::take(p.pong, 1000000);
  }
  sdk::task::join(t);
  check(ok && p.rounds == 100 && p.cpu == 1 - me, "task on the other CPU, binary semaphores (100 round trips), join");
  sdk::sync::destroy(p.ping);
  sdk::sync::destroy(p.pong);

  sdk::sync::Semaphore *c = sdk::sync::semaphore(3, 2);
  const bool two = c && sdk::sync::count(c) == 2;
  const int64_t t0 = sdk::timer::now_us();
  const bool counted = c && sdk::sync::take(c, 0) && sdk::sync::take(c, 0) && !sdk::sync::take(c, 3000);
  const int64_t waited = sdk::timer::now_us() - t0;
  check(counted && waited >= 2000 && waited < 100000, "counting semaphore, take's timeout");
  const bool none = c && sdk::sync::count(c) == 0;
  if (c) {
    sdk::sync::give(c);
  }
  const bool one = c && sdk::sync::count(c) == 1;
  check(two && none && one, "sync::count (1.10)");
  sdk::sync::destroy(c);

  // one counter, both CPUs adding to it at once: a read-modify-write that
  // was not atomic across CPUs would lose some
  g_shared = 0;
  sdk::task::Task *adder = sdk::task::start("selftest add", add_10000, nullptr, 4096, 0, 1 - me);
  add_10000(nullptr);
  sdk::task::join(adder);
  check(adder && g_shared.load() == 20000, "atomic adds from both CPUs at once (20000)");

  sdk::task::yield();
  const bool muted = sdk::audio::muted();
  sdk::host::unlocked(true);
  sdk::host::unlocked(false);
  sdk::console::print(sdk::console::Level::Info, "selftest: the sound is %s", muted ? "off" : "on");
  check(true, "task::yield, audio::muted, host::unlocked");
}

void check_files(const sdk::LaunchInfo &game) {
  std::string dir = game.rom_path ? game.rom_path : "";
  dir = dir.substr(0, dir.rfind('/'));
  const std::string path = dir + "/emu_sdk_selftest.tmp", moved = dir + "/emu_sdk_selftest.tmp2";
  uint8_t data[1000];
  for (int i = 0; i < 1000; i++) {
    data[i] = static_cast<uint8_t>(i * 7);
  }
  FILE *out = fopen(path.c_str(), "wb");
  if (!check(out != nullptr, "fopen for writing (next to the game)")) {
    return;
  }
  check(fwrite(data, 1, sizeof data, out) == sizeof data && fprintf(out, "end") == 3, "fwrite, fprintf");
  check(fclose(out) == 0, "fclose");
  struct stat st {};
  check(stat(path.c_str(), &st) == 0 && st.st_size == 1003, "stat (size)");
  FILE *in = fopen(path.c_str(), "rb");
  uint8_t back[100] = {};
  check(in && fseek(in, 500, SEEK_SET) == 0 && ftell(in) == 500 && fread(back, 1, 100, in) == 100 &&
            !memcmp(back, data + 500, 100) && fseek(in, -3, SEEK_END) == 0 && fgetc(in) == 'e',
        "fopen for reading, fseek, ftell, fread, fgetc");
  if (in) {
    fclose(in);
  }
  check(rename(path.c_str(), moved.c_str()) == 0 && access(moved.c_str(), F_OK) == 0, "rename, access");
  check(remove(moved.c_str()) == 0 && stat(moved.c_str(), &st) != 0 && errno == ENOENT, "remove (then ENOENT)");
  const std::string sub = dir + "/emu_sdk_selftest.d";
  check(mkdir(sub.c_str(), 0777) == 0 && rmdir(sub.c_str()) == 0, "mkdir, rmdir");

  // the game's own file: listed in its folder, and the same bytes as the
  // firmware's copy
  const char *name = strrchr(game.rom_path, '/') + 1;
  bool listed = false;
  if (DIR *d = opendir(dir.c_str())) {
    while (const dirent *e = readdir(d)) {
      listed = listed || !strcmp(e->d_name, name);
    }
    closedir(d);
  }
  check(listed, "opendir, readdir (the game is listed)");
  const int fd = open(game.rom_path, O_RDONLY);
  uint8_t head[16] = {};
  check(fd >= 0 && read(fd, head, sizeof head) == sizeof head && lseek(fd, 0, SEEK_END) == (off_t)game.rom_size &&
            close(fd) == 0 && (!game.rom_data || !memcmp(head, game.rom_data, sizeof head)),
        "open, read, lseek, close (the game's file = the firmware's copy)");
}

void check_atomics() {
  g_a8.fetch_add(3);
  g_a16.fetch_add(300);
  g_a32.fetch_add(5);
  int expected = 5;
  const bool swapped = g_a32.compare_exchange_strong(expected, 9);
  g_a64.fetch_add(0x100000000ULL);
  check(g_a8 == 3 && g_a16 == 300 && swapped && g_a32 == 9 && g_a64.load() == 0x100000000ULL &&
            !g_flag.test_and_set() && g_flag.test_and_set(),
        "atomics: 1, 2, 4 and 8 bytes, compare-exchange, flag");
  g_flag.clear();
  check(g_constructed.value == 42, "static constructors ran");
  check(guarded() == guarded() && (guarded() == 7 || guarded() == 8), "function-local static (guard)");
}

// --- fast sections (include/emu/fast.h): references every way between the
// image and the fast code and data, which the loader moved --------------------
int g_image_value = 7;
const char g_image_text[] = "image rodata"; // (12 characters)
EMU_SDK_FAST_DATA int g_fast_value = 11;
EMU_SDK_FAST_BSS int g_fast_zero[64];
EMU_SDK_FAST_DATA const char *g_fast_to_image = g_image_text;
__attribute__((noinline)) int image_add(int a, int b) { return a + b; }
EMU_SDK_FAST_CODE __attribute__((noinline)) int fast_fn(int x) {
  // a call into the image, imports (memcpy: the firmware's; strlen: the
  // image's), the image's data, the fast data and bss
  g_fast_zero[x & 63] += 1;
  char copy[16];
  memcpy(copy, g_fast_to_image, sizeof g_image_text);
  return image_add(x, g_image_value) + g_fast_value + static_cast<int>(strlen(copy));
}
// a jump table (in the image's read-only data) into fast code
EMU_SDK_FAST_CODE __attribute__((noinline)) int fast_switch(int x) {
  switch (x) {
  case 0: return 10;
  case 1: return 21;
  case 2: return fast_fn(0);
  case 3: return 43;
  case 4: return 54;
  case 5: return 65;
  case 6: return 76;
  case 7: return image_add(80, 7);
  case 8: return 98;
  default: return -1;
  }
}
// (by its name only: FAST_CODE_FUNCTIONS, CMakeLists.txt)
extern "C" __attribute__((noinline)) int emu_selftest_fast_by_name(int x) { return image_add(x, g_fast_value); }
int (*g_image_to_fast_code)(int) = fast_fn;
int *g_image_to_fast_data = &g_fast_value;
EMU_SDK_FAST_DATA int (*g_fast_to_fast_code)(int) = fast_switch;
EMU_SDK_FAST_DATA int *g_fast_to_fast_bss = &g_fast_zero[63];
__attribute__((noinline)) int image_calls_fast(int x) { return fast_fn(x); }

// where an address is: internal RAM or not (the core window, PSRAM)
// (not inlined: the address less a constant would be one number, which cannot be corrected when the code moves)
__attribute__((noinline)) bool internal_address(const void *p) {
  const auto a = reinterpret_cast<uintptr_t>(p);
#if defined(__riscv) // ESP32-P4: L2MEM
  return a >= 0x4FF00000 && a < 0x4FFC0000;
#else // ESP32-S3: IRAM, DRAM
  return (a >= 0x40370000 && a < 0x403E0000) || (a >= 0x3FC88000 && a < 0x3FD00000);
#endif
}

void check_fast() {
  const bool code_internal = internal_address(reinterpret_cast<const void *>(&fast_fn));
  const bool data_internal = internal_address(&g_fast_value) && internal_address(g_fast_zero);
  char where[96];
  snprintf(where, sizeof where, "fast code %s, fast data %s (both moved: their references work)",
           code_internal ? "in internal RAM" : "in PSRAM", data_internal ? "in internal RAM" : "in PSRAM");
  bool zero = true;
  for (int v : g_fast_zero) {
    zero = zero && v == 0;
  }
  check(zero && g_fast_value == 11 && g_fast_to_image == g_image_text, "fast data: initialised, bss zeroed");
  check(fast_fn(3) == 3 + 7 + 11 + 12 && g_fast_zero[3] == 1 && image_calls_fast(4) == 4 + 7 + 11 + 12,
        "fast code: calls into and out of it, an import, the image's and its own data");
  check(g_image_to_fast_code(5) == 35 && g_image_to_fast_code == &fast_fn && *g_image_to_fast_data == 11 &&
            g_fast_to_fast_code == &fast_switch && g_fast_to_fast_bss == &g_fast_zero[63],
        "pointers to fast code and data, in the image and in fast data");
  int sum = 0;
  for (int i = 0; i <= 9; i++) {
    sum += fast_switch(i);
  }
  check(sum == 10 + 21 + 30 + 43 + 54 + 65 + 76 + 87 + 98 - 1, "a jump table into fast code");
  check(internal_address(reinterpret_cast<const void *>(&emu_selftest_fast_by_name)) == code_internal &&
            emu_selftest_fast_by_name(5) == 16,
        "FAST_CODE_FUNCTIONS (build): with the other fast code");
  check(true, where);
}

// REDEFINE_SYMS (the build's, CMakeLists.txt): the call to the first is
// renamed to the second in this core's own objects (it links only so)
extern "C" uint32_t emu_selftest_before_rename(void);
extern "C" uint32_t emu_selftest_after_rename(void) { return 0x52454E44; }

void check_services(const sdk::LaunchInfo &game) {
  check(sdk::host::version() == sdk::kVersion, "host::version");
  check(emu_selftest_before_rename() == 0x52454E44, "REDEFINE_SYMS (build, 1.8)");
  check(game.size >= sizeof(sdk::LaunchInfo) && game.rom_path && game.rom_path[0] == '/', "LaunchInfo");
  // (1.9: the folder for a game's own files)
  check(game.size >= offsetof(sdk::LaunchInfo, save_dir) + sizeof(game.save_dir) && game.save_dir &&
            game.save_dir[0] == '/',
        "LaunchInfo save_dir (1.9)");
  // (1.2: the firmware's scratch block, when it did not read the game into
  // it: writable; else none)
  bool scratch_ok = (game.scratch == nullptr) == (game.scratch_size == 0);
  if (game.scratch && game.scratch_size) {
    game.scratch[0] = 0x5A;
    game.scratch[game.scratch_size - 1] = 0xA5;
    scratch_ok = game.scratch[0] == 0x5A && game.scratch[game.scratch_size - 1] == 0xA5;
  }
  char scratch_what[64];
  snprintf(scratch_what, sizeof scratch_what, "LaunchInfo scratch (%u KB)", static_cast<unsigned>(game.scratch_size / 1024));
  check(scratch_ok, scratch_what);
  sdk::input::haptic(1);
  check(true, "input::haptic");
  // (1.4: nothing held while the selftest starts: the latch holds what was
  // pressed since the last call, a superset of what is held now)
  const uint32_t held = sdk::input::buttons().bits;
  const uint32_t latched = sdk::input::buttons_latched().bits;
  check((latched & held) == held, "input::buttons_latched (1.4)");
  // (1.5: nobody touches the screen while the selftest starts)
  sdk::input::touch_pointer_only(true);
  const auto finger = sdk::input::touch(true);
  sdk::input::touch_pointer_only(false);
  const uint32_t touch_held = sdk::input::touch_buttons().bits;
  check(finger.fingers == 0 && (touch_held & ~sdk::input::buttons().bits) == 0,
        "input::touch, touch_buttons, touch_pointer_only (1.5)");
  // (1.8: keys, buttons and sticks only from a device that is plugged in;
  // nothing is pressed while the selftest starts)
  const uint32_t devices = sdk::input::devices();
  const auto keys = sdk::input::keyboard();
  bool no_keys = true;
  for (const uint8_t k : keys.keys) {
    no_keys = no_keys && k == 0;
  }
  const auto mouse = sdk::input::take_mouse();
  const auto sticks = sdk::input::sticks();
  const bool centred = sticks.lx == 0 && sticks.ly == 0 && sticks.rx == 0 && sticks.ry == 0;
  char devices_what[96];
  snprintf(devices_what, sizeof devices_what, "input::devices (%lx), keyboard, take_mouse, sticks (1.8)",
           static_cast<unsigned long>(devices));
  check((devices & ~7u) == 0 && (no_keys || (devices & sdk::input::kKeyboard)) &&
            ((mouse.buttons == 0 && mouse.dx == 0 && mouse.dy == 0) || (devices & sdk::input::kMouse)) &&
            (centred || (devices & sdk::input::kSticks)),
        devices_what);
  check(sdk::video::frame_buffer(0) && sdk::video::frame_buffer(1) && !sdk::video::frame_buffer(2),
        "video::frame_buffer(0, 1; not 2)");
  sdk::audio::sample_rate(32000);
  int16_t silence[2 * 256] = {};
  check(sdk::audio::play(silence, 256) <= 256, "audio::sample_rate, play");
  check((sdk::input::buttons().bits >> 14) == 0, "input::buttons");
  sdk::stats::frame_time(1000);
  sdk::stats::reset();
  check(true, "stats::frame_time, reset");
}

// settings (CoreInfo::settings): the firmware's menu shows them; values
// come back by settings::value()
const char *const kPatterns[] = {"Stripes", "Checks", "Plain"};
const sdk::settings::Setting kSettings[] = {
    {.key = "pattern", .label = "Pattern", .kind = sdk::settings::Kind::Choice, .default_value = 0, .min = 0,
     .max = 0, .step = 0, .choices = kPatterns, .choice_count = 3},
    {.key = "speed", .label = "Speed", .kind = sdk::settings::Kind::Number, .default_value = 1, .min = 1, .max = 8,
     .step = 1, .choices = nullptr, .choice_count = 0},
    {.key = "invert", .label = "Invert", .kind = sdk::settings::Kind::Toggle, .default_value = 0, .min = 0, .max = 0,
     .step = 0, .choices = nullptr, .choice_count = 0},
};

void check_settings() {
  const int32_t pattern = sdk::settings::value(0), speed = sdk::settings::value(1), invert = sdk::settings::value(2);
  char what[96];
  snprintf(what, sizeof what, "settings::value (pattern %ld, speed %ld, invert %ld; past the last: 0)",
           static_cast<long>(pattern), static_cast<long>(speed), static_cast<long>(invert));
  check(pattern >= 0 && pattern < 3 && speed >= 1 && speed <= 8 && (invert == 0 || invert == 1) &&
            sdk::settings::value(3) == 0,
        what);
}

constexpr int kW = 64, kH = 48;

class SelfTest final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &game) noexcept override {
    g_checks = g_failed = 0;
    g_report.clear();
    check_services(game);
    check_memory();
    check_libc();
    check_time();
    check_atomics();
    check_tasks();
    check_tasks_1_3();
    check_threads_1_3();
#if SELFTEST_ESPP
    check_espp();
#endif
    check_files(game);
    check_fast();
    check_settings();
    check_1_6(game);
    check_arena();
    check_1_9();
    check_1_10();
    check_1_11();
    check_1_14();
    leave_threads();
    sdk::console::print(g_failed ? sdk::console::Level::Error : sdk::console::Level::Info,
                        "selftest: %d checks, %d failed", g_checks, g_failed);
    std::string report = game.rom_path;
    report = report.substr(0, report.rfind('/')) + "/emu_sdk_selftest.txt";
    if (FILE *f = fopen(report.c_str(), "w")) {
      fprintf(f, "%s%d checks, %d failed\n", g_report.c_str(), g_checks, g_failed);
      fclose(f);
    }
    sdk::video::native_size(kW, kH, -1);
    sdk::video::palette(nullptr, 0); // (RGB565 frames)
    read_settings();
    return sdk::Status::Ok;
  }

  void run() noexcept override {
    auto *fb = reinterpret_cast<uint16_t *>(sdk::video::frame_buffer(0));
    if (sdk::video::frame_in_use(fb)) {
      sdk::timer::sleep_us(1000);
      return;
    }
    // stripes (or checks, or nothing: the "pattern" setting) moving "speed"
    // rows a frame, on green (all passed) or red; "invert" swaps the colours
    uint16_t bg = g_failed ? sdk::rgb565(200, 0, 0) : sdk::rgb565(0, 160, 0), fg = sdk::rgb565(255, 255, 255);
    if (invert_) {
      std::swap(bg, fg);
    }
    for (int y = 0; y < kH; y++) {
      for (int x = 0; x < kW; x++) {
        const int t = frames_ * speed_;
        const bool on = pattern_ == 0 ? ((x + y + t) / 8) % 2 : pattern_ == 1 ? ((x + t) / 8 + y / 8) % 2 : false;
        fb[y * kW + x] = on ? bg : fg;
      }
    }
    frames_++;
    sdk::video::push_frame(fb);
    sdk::timer::sleep_us(30000);
  }

  void reset() noexcept override {
    frames_ = 0;
    sdk::console::print(sdk::console::Level::Info, "selftest: reset");
  }

  bool save_state(const char *path) noexcept override {
    FILE *f = fopen(path, "wb");
    const bool ok = f && fprintf(f, "selftest %d", frames_) > 0;
    if (f) {
      fclose(f);
    }
    sdk::console::print(sdk::console::Level::Info, "selftest: save_state %s: %s", path, ok ? "written" : "failed");
    return ok;
  }

  bool load_state(const char *path) noexcept override {
    FILE *f = fopen(path, "rb");
    int frames = -1;
    const bool ok = f && fscanf(f, "selftest %d", &frames) == 1;
    if (f) {
      fclose(f);
    }
    sdk::console::print(sdk::console::Level::Info, "selftest: load_state %s: %s (frame %d)", path,
                        ok ? "read" : "not a selftest state", frames);
    return ok;
  }

  sdk::Frame frame() noexcept override {
    return {reinterpret_cast<const uint16_t *>(sdk::video::frame_buffer(0)), kW, kH, kW};
  }

  void paused(bool paused) noexcept override {
    sdk::console::print(sdk::console::Level::Info, "selftest: paused(%d)", paused ? 1 : 0);
  }

  void settings_changed() noexcept override {
    read_settings();
    sdk::console::print(sdk::console::Level::Info, "selftest: settings_changed: pattern %d, speed %d, invert %d",
                        pattern_, speed_, invert_ ? 1 : 0);
  }

  void stop() noexcept override {
    sdk::memory::pool_clear();
    sdk::console::print(sdk::console::Level::Info, "selftest: stop after %d frames", frames_);
  }

private:
  void read_settings() {
    pattern_ = static_cast<int>(sdk::settings::value(0));
    speed_ = static_cast<int>(sdk::settings::value(1));
    invert_ = sdk::settings::value(2) != 0;
  }

  int frames_ = 0;
  int pattern_ = 0, speed_ = 1;
  bool invert_ = false;
};

SelfTest g_core;

const sdk::CoreInfo g_info{
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "selftest",
    .version = "1",
    .save_extension = "_selftest.sav",
    .display_width = kW,
    .display_height = kH,
    .core = &g_core,
    .settings = kSettings,
    .setting_count = 3,
};

} // namespace

EMU_SDK_CORE(g_info)
