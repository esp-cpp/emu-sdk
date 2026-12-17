// The core runtime: linked into every core. The entry point the loader
// calls, and what a separately linked C++ program needs that the firmware
// does not export (or must not: its state is the firmware's own).
//
// Cores build without exceptions and RTTI: everything here that would throw
// stops instead (emu::sdk::host::panic), as the firmware's own -fno-exceptions
// code does.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <ctime>
#include <new>
#include <random>
#include <system_error>

#include <climits>
#include <clocale>
#include <cstring>
#include <dirent.h>

#include "emu/core_file.h"
#include "emu/sdk.hpp"

namespace sdk = emu::sdk;

extern "C" {
// the linker script's: the static constructors
extern void (*const __init_array_start[])(void);
extern void (*const __init_array_end[])(void);
// (1.6) the global destructors (core/<target>.ld)
extern void (*const __fini_array_start[])(void);
extern void (*const __fini_array_end[])(void);
// the core's (EMU_SDK_CORE)
const sdk::CoreInfo *emu_sdk_core_info(void);

// stdin / stdout / stderr: the firmware's streams (data cannot be imported,
// only functions), set at entry
FILE *stdin;
FILE *stdout;
FILE *stderr;

// what to run when the core is unloaded, as a program does at exit: atexit
// handlers and function-local statics' destructors (registered as they come:
// the last first), then the global objects' destructors (.fini_array /
// .dtors: the ESP toolchains build without __cxa_atexit), backwards. A core's
// would otherwise keep their heap memory (the firmware's) for good.
namespace {
struct AtExit {
  void (*fn)(void *);
  void *arg;
};
AtExit *s_at_exit = nullptr;
size_t s_at_exit_count = 0, s_at_exit_room = 0;
sdk::sync::Mutex *s_at_exit_lock = nullptr;

int at_exit(void (*fn)(void *), void *arg) {
  if (s_at_exit_lock) {
    sdk::sync::lock(s_at_exit_lock, sdk::sync::kForever);
  }
  int rc = 0;
  if (s_at_exit_count == s_at_exit_room) {
    const size_t room = s_at_exit_room ? 2 * s_at_exit_room : 32;
    auto *grown = static_cast<AtExit *>(realloc(s_at_exit, room * sizeof(AtExit)));
    if (grown) {
      s_at_exit = grown;
      s_at_exit_room = room;
    } else {
      rc = -1;
    }
  }
  if (rc == 0) {
    s_at_exit[s_at_exit_count++] = {fn, arg};
  }
  if (s_at_exit_lock) {
    sdk::sync::unlock(s_at_exit_lock);
  }
  return rc;
}

void finish() {
  // (one by one: a destructor may register another)
  for (;;) {
    AtExit e{};
    if (s_at_exit_lock) {
      sdk::sync::lock(s_at_exit_lock, sdk::sync::kForever);
    }
    const bool any = s_at_exit_count > 0;
    if (any) {
      e = s_at_exit[--s_at_exit_count];
    }
    if (s_at_exit_lock) {
      sdk::sync::unlock(s_at_exit_lock);
    }
    if (!any) {
      break;
    }
    e.fn(e.arg);
  }
  free(s_at_exit);
  s_at_exit = nullptr;
  s_at_exit_room = 0;
  for (auto *f = __fini_array_end; f > __fini_array_start;) {
    (*--f)();
  }
  if (s_at_exit_lock) {
    sdk::sync::destroy(s_at_exit_lock);
    s_at_exit_lock = nullptr;
  }
}

void call_plain(void *fn) { reinterpret_cast<void (*)(void)>(fn)(); }
} // namespace

__attribute__((used, section(".emu_core_entry"))) const void *emu_sdk_core_entry(uint32_t host_version) {
  if (host_version == EMU_CORE_ENTRY_FINISH) {
    finish();
    return nullptr;
  }
  s_at_exit_lock = sdk::sync::mutex();
  stdin = static_cast<FILE *>(sdk::host::std_stream(0));
  stdout = static_cast<FILE *>(sdk::host::std_stream(1));
  stderr = static_cast<FILE *>(sdk::host::std_stream(2));
  (void)host_version;
  for (auto *f = __init_array_start; f < __init_array_end; ++f) {
    (*f)();
  }
  return emu_sdk_core_info();
}

// std::this_thread::sleep_for and yield (libstdc++) are nanosleep and
// sched_yield, which the firmware does not export: the SDK's sleep_us, yield
int nanosleep(const struct timespec *req, struct timespec *rem) {
  if (!req || req->tv_nsec < 0 || req->tv_nsec >= 1000000000L || req->tv_sec < 0) {
    errno = EINVAL;
    return -1;
  }
  uint64_t us = static_cast<uint64_t>(req->tv_sec) * 1000000u + static_cast<uint64_t>(req->tv_nsec + 999) / 1000;
  while (us) {
    const uint32_t chunk = us > 1000000000u ? 1000000000u : static_cast<uint32_t>(us);
    sdk::timer::sleep_us(chunk);
    us -= chunk;
  }
  if (rem) {
    rem->tv_sec = 0;
    rem->tv_nsec = 0;
  }
  return 0;
}

int sched_yield(void) {
  sdk::task::yield();
  return 0;
}

// static destructors and atexit handlers: run when the core is unloaded
// (emu_sdk_core_entry(EMU_CORE_ENTRY_FINISH), 1.6)
void *__dso_handle = &__dso_handle;
int __cxa_atexit(void (*fn)(void *), void *arg, void *) { return at_exit(fn, arg); }
int atexit(void (*fn)(void)) { return at_exit(call_plain, reinterpret_cast<void *>(fn)); }

void __cxa_pure_virtual(void) { sdk::host::panic("pure virtual function called"); }
void __cxa_deleted_virtual(void) { sdk::host::panic("deleted virtual function called"); }

// function-local statics: the guard's first byte says "done" (the compiler
// checks it inline); the second is "being initialised", taken atomically
int __cxa_guard_acquire(uint32_t *guard) {
  auto *g = reinterpret_cast<volatile uint8_t *>(guard);
  for (;;) {
    if (g[0]) {
      return 0;
    }
    if (!__atomic_test_and_set(reinterpret_cast<uint8_t *>(guard) + 1, __ATOMIC_ACQUIRE)) {
      return 1;
    }
    sdk::timer::sleep_us(1000); // another task is constructing it
  }
}
void __cxa_guard_release(uint32_t *guard) {
  __atomic_store_n(reinterpret_cast<uint8_t *>(guard), 1, __ATOMIC_RELEASE);
}
void __cxa_guard_abort(uint32_t *guard) {
  __atomic_clear(reinterpret_cast<uint8_t *>(guard) + 1, __ATOMIC_RELEASE);
}

// picolibc's math functions report errors through these, which write errno
// as a thread-local variable -- the firmware's, at an offset only its link
// knows. The core's own (errno is (*__errno()) in a core, see
// cmake/emu_core.cmake) keep the math functions in the core.
static double err_d(double y, int e) {
  errno = e;
  return y;
}
static float err_f(float y, int e) {
  errno = e;
  return y;
}
double __math_invalid(double x) { return err_d((x - x) / (x - x), EDOM); }
float __math_invalidf(float x) { return err_f((x - x) / (x - x), EDOM); }
double __math_divzero(uint32_t sign) { return err_d((sign ? -1.0 : 1.0) / 0.0, ERANGE); }
float __math_divzerof(uint32_t sign) { return err_f((sign ? -1.0f : 1.0f) / 0.0f, ERANGE); }
double __math_oflow(uint32_t sign) { return err_d((sign ? -0x1p769 : 0x1p769) * 0x1p769, ERANGE); }
float __math_oflowf(uint32_t sign) { return err_f((sign ? -0x1p97f : 0x1p97f) * 0x1p97f, ERANGE); }
double __math_uflow(uint32_t sign) { return err_d((sign ? -0x1p-767 : 0x1p-767) * 0x1p-767, ERANGE); }
float __math_uflowf(uint32_t sign) { return err_f((sign ? -0x1p-95f : 0x1p-95f) * 0x1p-95f, ERANGE); }
// (lround and the like: only the invalid exception, no errno; picolibc's are
// in the object with its __math_invalid)
void __math_set_invalid(void) {
  volatile double y = 0.0;
  y = y / y;
}
void __math_set_invalidf(void) {
  volatile float y = 0.0f;
  y = y / y;
}

// The firmware has no working directory (libc's stand-in writes errno as the
// firmware's thread-local variable)
__attribute__((weak)) char *getcwd(char *, size_t) {
  errno = ENOSYS;
  return nullptr;
}
// (1.11) The C locale only: libc's locale state is thread-local, which a
// core cannot have (an engine sets "C" at start, a JSON library reads the
// decimal point)
__attribute__((weak)) char *setlocale(int, const char *name) {
  static char c[] = "C";
  return !name || !*name || !strcmp(name, "C") || !strcmp(name, "POSIX") ? c : nullptr;
}
__attribute__((weak)) struct lconv *localeconv(void) {
  static char point[] = ".", empty[] = "";
  static struct lconv c = [] {
    struct lconv l {};
    l.decimal_point = point;
    l.thousands_sep = empty;
    l.grouping = empty;
    l.int_curr_symbol = empty;
    l.currency_symbol = empty;
    l.mon_decimal_point = empty;
    l.mon_thousands_sep = empty;
    l.mon_grouping = empty;
    l.positive_sign = empty;
    l.negative_sign = empty;
    l.int_frac_digits = l.frac_digits = l.p_cs_precedes = l.p_sep_by_space = l.n_cs_precedes =
        l.n_sep_by_space = l.p_sign_posn = l.n_sign_posn = CHAR_MAX;
    return l;
  }();
  return &c;
}
// (1.11) scandir() over the firmware's opendir() / readdir() (the toolchain's
// is a stub that fails, writing libc's thread-local errno), and its usual
// order, by name
__attribute__((weak)) int alphasort(const struct dirent **a, const struct dirent **b) {
  return strcmp((*a)->d_name, (*b)->d_name);
}
__attribute__((weak)) int scandir(const char *path, struct dirent ***list, int (*keep)(const struct dirent *),
                                  int (*order)(const struct dirent **, const struct dirent **)) {
  DIR *d = opendir(path);
  if (!d) {
    return -1;
  }
  struct dirent **v = nullptr;
  size_t n = 0, cap = 0;
  bool failed = false;
  while (const struct dirent *e = readdir(d)) {
    if (keep && !keep(e)) {
      continue;
    }
    if (n == cap) {
      cap = cap ? cap * 2 : 16;
      auto **grown = static_cast<struct dirent **>(realloc(v, cap * sizeof *v));
      if (!grown) {
        failed = true;
        break;
      }
      v = grown;
    }
    // (an entry is as long as its name)
    const size_t bytes = offsetof(struct dirent, d_name) + strlen(e->d_name) + 1;
    auto *copy = static_cast<struct dirent *>(malloc(bytes > sizeof(struct dirent) ? bytes : sizeof(struct dirent)));
    if (!copy) {
      failed = true;
      break;
    }
    memcpy(copy, e, bytes);
    v[n++] = copy;
  }
  closedir(d);
  if (failed) {
    while (n) {
      free(v[--n]);
    }
    free(v);
    return -1;
  }
  if (order && n > 1) {
    qsort(v, n, sizeof *v, reinterpret_cast<int (*)(const void *, const void *)>(order));
  }
  *list = v;
  return static_cast<int>(n);
}
double __math_may_uflow(uint32_t sign) { return err_d((sign ? -0x1.8p-538 : 0x1.8p-538) * 0x1.8p-538, ERANGE); }
float __math_may_uflowf(uint32_t sign) { return err_f((sign ? -0x1.4p-75f : 0x1.4p-75f) * 0x1.4p-75f, ERANGE); }
double __math_check_oflow(double y) { return __builtin_isinf(y) ? err_d(y, ERANGE) : y; }
float __math_check_oflowf(float y) { return __builtin_isinf(y) ? err_f(y, ERANGE) : y; }
double __math_check_uflow(double y) { return y == 0.0 ? err_d(y, ERANGE) : y; }
float __math_check_uflowf(float y) { return y == 0.0f ? err_f(y, ERANGE) : y; }

// the C++ runtime's error paths (libstdc++'s out-of-line throws, and the
// unwinder entry points its prebuilt code references): stop. Weak, like the
// rest of these stand-ins: they keep libstdc++'s own out of the link, and
// give way to them if a core does need those
#define EMU_SDK_STOP(sym) __attribute__((weak)) void sym(void) { sdk::host::panic(#sym); }
EMU_SDK_STOP(_Unwind_Resume)
EMU_SDK_STOP(__cxa_begin_catch)
EMU_SDK_STOP(__cxa_end_catch)
EMU_SDK_STOP(__cxa_rethrow)
EMU_SDK_STOP(__cxa_allocate_exception)
EMU_SDK_STOP(__cxa_throw)
EMU_SDK_STOP(__gxx_personality_v0)
#undef EMU_SDK_STOP
} // extern "C"

namespace std {
[[noreturn]] __attribute__((weak)) void __throw_bad_alloc() { sdk::host::panic("std::bad_alloc"); }
[[noreturn]] __attribute__((weak)) void __throw_bad_array_new_length() { sdk::host::panic("std::bad_array_new_length"); }
[[noreturn]] __attribute__((weak)) void __throw_bad_cast() { sdk::host::panic("std::bad_cast"); }
[[noreturn]] __attribute__((weak)) void __throw_bad_typeid() { sdk::host::panic("std::bad_typeid"); }
[[noreturn]] __attribute__((weak)) void __throw_bad_function_call() { sdk::host::panic("std::bad_function_call"); }
[[noreturn]] __attribute__((weak)) void __throw_logic_error(const char *s) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_domain_error(const char *s) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_invalid_argument(const char *s) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_length_error(const char *s) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_out_of_range(const char *s) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_out_of_range_fmt(const char *s, ...) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_runtime_error(const char *s) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_range_error(const char *s) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_overflow_error(const char *s) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_underflow_error(const char *s) { sdk::host::panic(s); }
[[noreturn]] __attribute__((weak)) void __throw_system_error(int) { sdk::host::panic("std::system_error"); }
[[noreturn]] __attribute__((weak)) void __throw_future_error(int) { sdk::host::panic("std::future_error"); }
[[noreturn]] __attribute__((weak)) void terminate() noexcept { sdk::host::panic("std::terminate"); }
// (1.11) std::random_device: a core has no entropy device. libstdc++'s copy
// of std::string's old (copy-on-write) instantiations names its _M_init, so
// any std::runtime_error (a JSON library's parse errors) pulled in random.o
// and with it libc's thread-local errno. Weak: a core that does use
// random_device links libstdc++'s (and fails on its errno, saying why).
__attribute__((weak)) void random_device::_M_init(const char *, size_t) {
  sdk::host::panic("std::random_device: no entropy device in a core");
}
// std::error_code's categories: libstdc++'s system_error.o, which links its
// exception support and, through it, its streams and locales (half a
// megabyte). Code that only mentions one (espp's Task::get_watchdog_info())
// would pull all of that in; one that uses one stops.
} // namespace std
// (libstdc++ declares them in its inline namespace _V2)
__attribute__((weak)) const std::error_category &std::_V2::generic_category() noexcept {
  sdk::host::panic("std::generic_category (std::error_code): not in emu-sdk cores");
}
__attribute__((weak)) const std::error_category &std::_V2::system_category() noexcept {
  sdk::host::panic("std::system_category (std::error_code): not in emu-sdk cores");
}

// new / delete: the firmware's heap (malloc is an import), PSRAM first as in
// the firmware; failing stops, as without exceptions it must
// (weak: a core may replace them, as C++ lets a program; one that defines its
// own malloc / free gets them through these anyway)
static void *checked_alloc(std::size_t n, std::size_t align) {
  void *p = align > 4 ? aligned_alloc(align, (n + align - 1) & ~(align - 1)) : malloc(n ? n : 1);
  if (!p) {
    sdk::host::panic("operator new: out of memory");
  }
  return p;
}
__attribute__((weak)) void *operator new(std::size_t n) { return checked_alloc(n, 0); }
__attribute__((weak)) void *operator new[](std::size_t n) { return checked_alloc(n, 0); }
__attribute__((weak)) void *operator new(std::size_t n, std::align_val_t a) { return checked_alloc(n, static_cast<std::size_t>(a)); }
__attribute__((weak)) void *operator new[](std::size_t n, std::align_val_t a) { return checked_alloc(n, static_cast<std::size_t>(a)); }
__attribute__((weak)) void *operator new(std::size_t n, const std::nothrow_t &) noexcept { return malloc(n ? n : 1); }
__attribute__((weak)) void *operator new[](std::size_t n, const std::nothrow_t &) noexcept { return malloc(n ? n : 1); }
__attribute__((weak)) void operator delete(void *p) noexcept { free(p); }
__attribute__((weak)) void operator delete[](void *p) noexcept { free(p); }
__attribute__((weak)) void operator delete(void *p, std::size_t) noexcept { free(p); }
__attribute__((weak)) void operator delete[](void *p, std::size_t) noexcept { free(p); }
__attribute__((weak)) void operator delete(void *p, std::align_val_t) noexcept { free(p); }
__attribute__((weak)) void operator delete[](void *p, std::align_val_t) noexcept { free(p); }
__attribute__((weak)) void operator delete(void *p, std::size_t, std::align_val_t) noexcept { free(p); }
__attribute__((weak)) void operator delete[](void *p, std::size_t, std::align_val_t) noexcept { free(p); }
__attribute__((weak)) void operator delete(void *p, const std::nothrow_t &) noexcept { free(p); }
__attribute__((weak)) void operator delete[](void *p, const std::nothrow_t &) noexcept { free(p); }
