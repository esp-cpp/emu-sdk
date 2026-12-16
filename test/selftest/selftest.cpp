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
// lines; delete the file afterwards), then shows a test pattern until the
// game is quit: green when every check passed, red when one failed. The
// cart's calls (pause menu, reset, save and load states, stop) print a line
// each.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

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
  const int64_t t0 = sdk::timer::now_us();
  const bool counted = c && sdk::sync::take(c, 0) && sdk::sync::take(c, 0) && !sdk::sync::take(c, 3000);
  const int64_t waited = sdk::timer::now_us() - t0;
  check(counted && waited >= 2000 && waited < 100000, "counting semaphore, take's timeout");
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

void check_services(const sdk::LaunchInfo &game) {
  check(sdk::host::version() == sdk::kVersion, "host::version");
  check(game.size >= sizeof(sdk::LaunchInfo) && game.rom_path && game.rom_path[0] == '/', "LaunchInfo");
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
    check_files(game);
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
    return sdk::Status::Ok;
  }

  void run() noexcept override {
    auto *fb = reinterpret_cast<uint16_t *>(sdk::video::frame_buffer(0));
    if (sdk::video::frame_in_use(fb)) {
      sdk::timer::sleep_us(1000);
      return;
    }
    // stripes moving one row a frame, on green (all passed) or red
    const uint16_t bg = g_failed ? sdk::rgb565(200, 0, 0) : sdk::rgb565(0, 160, 0);
    for (int y = 0; y < kH; y++) {
      for (int x = 0; x < kW; x++) {
        fb[y * kW + x] = ((x + y + frames_) / 8) % 2 ? bg : sdk::rgb565(255, 255, 255);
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

  void stop() noexcept override {
    sdk::memory::pool_clear();
    sdk::console::print(sdk::console::Level::Info, "selftest: stop after %d frames", frames_);
  }

private:
  int frames_ = 0;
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
};

} // namespace

EMU_SDK_CORE(g_info)
