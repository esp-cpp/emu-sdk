// The firmware side of a core's threads (1.3, sdk.hpp: task::ThreadConfig):
// ESP-IDF's POSIX threads, which abi/libc.abi exports to cores, some through
// the wrappers here. They keep track of what a core starts or makes, so that
// what it leaves is ended or freed before the core's memory goes
// (release_threads(), from services::release_leftovers()):
// - threads still running (deleted, with a message: their code goes next),
//   and finished ones never joined;
// - thread-specific keys: their destructors are the core's code, and ESP-IDF
//   skips a deleted key's;
// - mutexes and condition variables: std::mutex never destroys its own (and
//   before 1.6 a core's static destructors never ran), so each would keep its
//   FreeRTOS object (internal RAM) for good;
// - priorities it changed on the firmware's tasks (the game's), put back.
#include <errno.h>
#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_pthread.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "emu/sdk.hpp"
#include "services.hpp"

#define EMU_SDK_WEAK __attribute__((weak))

namespace {

const char *TAG = "emu-sdk";

struct Thread {
  void *(*fn)(void *);
  void *arg;
  pthread_t id;
  std::atomic<TaskHandle_t> task{nullptr};
  std::atomic<bool> done{false}; // (set, and detached, under s_lock)
  bool detached = false;
};

// what task::thread_config() set for a calling task
struct Config {
  TaskHandle_t task;
  esp_pthread_cfg_t cfg; // (thread_name: name, set when used)
  char name[configMAX_TASK_NAME_LEN];
  emu::sdk::memory::Kind stack;
};

struct Priority {
  TaskHandle_t task;
  UBaseType_t original;
};

// (the firmware's own std::mutex: ESP-IDF's pthread_mutex_*, not the wrappers)
std::mutex s_lock;
std::vector<Thread *> s_threads;
std::vector<Config> s_configs;
std::vector<pthread_key_t> s_keys;
std::vector<pthread_mutex_t> s_mutexes;
std::vector<pthread_cond_t> s_conds;
std::vector<Priority> s_priorities;
// ESP-IDF's lazy initialization of PTHREAD_*_INITIALIZER objects, done here
// first so the object is known (separate functions: the two types are the
// same integer) (a spinlock, as ESP-IDF's: the S3's
// compare-and-swap does not work on PSRAM, where a core's data is)
portMUX_TYPE s_init_lock = portMUX_INITIALIZER_UNLOCKED;

int32_t clamp_priority(int32_t p) { return p < 1 ? 1 : p >= configMAX_PRIORITIES ? configMAX_PRIORITIES - 1 : p; }

template <class T> void track(std::vector<T> &v, T x) {
  std::lock_guard<std::mutex> l(s_lock);
  if (std::find(v.begin(), v.end(), x) == v.end()) {
    v.push_back(x);
  }
}
template <class T> void untrack(std::vector<T> &v, T x) {
  std::lock_guard<std::mutex> l(s_lock);
  v.erase(std::remove(v.begin(), v.end(), x), v.end());
}

void init_mutex_if_static(pthread_mutex_t *m) {
  if (!m || *m != static_cast<pthread_mutex_t>(PTHREAD_MUTEX_INITIALIZER)) {
    return;
  }
  pthread_mutex_t fresh;
  if (pthread_mutex_init(&fresh, nullptr) != 0) {
    return; // (ESP-IDF's own lazy initialization tries again, and reports)
  }
  taskENTER_CRITICAL(&s_init_lock);
  const bool won = *m == static_cast<pthread_mutex_t>(PTHREAD_MUTEX_INITIALIZER);
  if (won) {
    *m = fresh;
  }
  taskEXIT_CRITICAL(&s_init_lock);
  if (won) {
    track(s_mutexes, fresh);
  } else {
    pthread_mutex_destroy(&fresh);
  }
}

void init_cond_if_static(pthread_cond_t *c) {
  if (!c || *c != static_cast<pthread_cond_t>(PTHREAD_COND_INITIALIZER)) {
    return;
  }
  pthread_cond_t fresh;
  if (pthread_cond_init(&fresh, nullptr) != 0) {
    return;
  }
  taskENTER_CRITICAL(&s_init_lock);
  const bool won = *c == static_cast<pthread_cond_t>(PTHREAD_COND_INITIALIZER);
  if (won) {
    *c = fresh;
  }
  taskEXIT_CRITICAL(&s_init_lock);
  if (won) {
    track(s_conds, fresh);
  } else {
    pthread_cond_destroy(&fresh);
  }
}

bool is_core_thread(TaskHandle_t task) {
  for (auto *t : s_threads) {
    if (t->task.load() == task) {
      return true;
    }
  }
  return false;
}

void *thread_entry(void *arg) {
  auto *t = static_cast<Thread *>(arg);
  t->task = xTaskGetCurrentTaskHandle();
  void *ret = t->fn(t->arg);
  std::lock_guard<std::mutex> l(s_lock);
  t->done = true;
  if (t->detached) {
    s_threads.erase(std::remove(s_threads.begin(), s_threads.end(), t), s_threads.end());
    delete t;
  }
  return ret;
}

esp_pthread_cfg_t default_cfg() {
  esp_pthread_cfg_t c = esp_pthread_get_default_config();
  c.stack_size = CONFIG_PTHREAD_TASK_STACK_SIZE_DEFAULT;
  c.prio = CONFIG_PTHREAD_TASK_PRIO_DEFAULT;
  c.inherit_cfg = false;
  c.thread_name = nullptr;
  c.pin_to_core = -1;
  c.stack_alloc_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  return c;
}

} // namespace

namespace emu::sdk {
inline namespace v1 {
namespace task {
EMU_SDK_WEAK bool thread_config(const ThreadConfig *c) noexcept {
  const TaskHandle_t self = xTaskGetCurrentTaskHandle();
  std::lock_guard<std::mutex> l(s_lock);
  s_configs.erase(std::remove_if(s_configs.begin(), s_configs.end(), [&](const Config &e) { return e.task == self; }),
                  s_configs.end());
  if (!c) {
    return true;
  }
  if (c->size < sizeof(ThreadConfig) || (c->stack_bytes && c->stack_bytes < PTHREAD_STACK_MIN) ||
      c->cpu >= portNUM_PROCESSORS) {
    return false;
  }
  Config e{};
  e.task = self;
  e.cfg = default_cfg();
  if (c->stack_bytes) {
    e.cfg.stack_size = c->stack_bytes;
  }
  e.cfg.prio = clamp_priority(c->priority ? c->priority : CONFIG_PTHREAD_TASK_PRIO_DEFAULT);
  e.cfg.pin_to_core = c->cpu < 0 ? -1 : c->cpu;
  strlcpy(e.name, c->name ? c->name : CONFIG_PTHREAD_TASK_NAME_DEFAULT, sizeof e.name);
  e.stack = c->stack;
  s_configs.push_back(e);
  return true;
}
} // namespace task
} // namespace v1
} // namespace emu::sdk

extern "C" {

// -- threads --

int emu_sdk_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
  if (!thread || !fn) {
    return EINVAL;
  }
  auto *t = new (std::nothrow) Thread;
  if (!t) {
    return ENOMEM;
  }
  t->fn = fn;
  t->arg = arg;
  int detach = PTHREAD_CREATE_JOINABLE;
  if (attr) {
    pthread_attr_getdetachstate(attr, &detach);
  }
  t->detached = detach == PTHREAD_CREATE_DETACHED;

  // the caller's thread_config() (or the defaults), for this thread only: the
  // calling task's own esp_pthread config is put back after
  esp_pthread_cfg_t cfg = default_cfg();
  char name[configMAX_TASK_NAME_LEN] = CONFIG_PTHREAD_TASK_NAME_DEFAULT;
  auto stack = emu::sdk::memory::Kind::Internal;
  {
    std::lock_guard<std::mutex> l(s_lock);
    const TaskHandle_t self = xTaskGetCurrentTaskHandle();
    for (const auto &e : s_configs) {
      if (e.task == self) {
        cfg = e.cfg;
        memcpy(name, e.name, sizeof name);
        stack = e.stack;
      }
    }
    s_threads.push_back(t);
  }
  cfg.thread_name = name;
  esp_pthread_cfg_t previous;
  const bool had_previous = esp_pthread_get_cfg(&previous) == ESP_OK;

  // where the stack goes: the fast internal RAM first (on the ESP32-P4 not
  // the LP SRAM, as task::start()'s), PSRAM when asked for
  using emu::sdk::memory::Kind;
  const uint32_t first = stack == Kind::Internal ? (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT)
                                                 : (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  const uint32_t then = stack == Kind::Psram ? 0 : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  pthread_t id{};
  cfg.stack_alloc_caps = first;
  esp_pthread_set_cfg(&cfg);
  int rc = pthread_create(&id, attr, thread_entry, t);
  if ((rc == ENOMEM || rc == EAGAIN) && then) {
    cfg.stack_alloc_caps = then;
    esp_pthread_set_cfg(&cfg);
    rc = pthread_create(&id, attr, thread_entry, t);
  }
  if (had_previous) {
    esp_pthread_set_cfg(&previous);
  } else {
    const esp_pthread_cfg_t d = default_cfg();
    esp_pthread_set_cfg(&d);
  }

  std::lock_guard<std::mutex> l(s_lock);
  if (rc != 0) {
    s_threads.erase(std::remove(s_threads.begin(), s_threads.end(), t), s_threads.end());
    delete t;
    return rc;
  }
  t->id = id;
  *thread = id;
  return 0;
}

int emu_sdk_pthread_join(pthread_t id, void **ret) {
  const int rc = pthread_join(id, ret);
  if (rc == 0) {
    std::lock_guard<std::mutex> l(s_lock);
    for (auto it = s_threads.begin(); it != s_threads.end(); ++it) {
      if ((*it)->id == id && !(*it)->detached) {
        delete *it;
        s_threads.erase(it);
        break;
      }
    }
  }
  return rc;
}

int emu_sdk_pthread_detach(pthread_t id) {
  const int rc = pthread_detach(id);
  if (rc == 0) {
    std::lock_guard<std::mutex> l(s_lock);
    for (auto it = s_threads.begin(); it != s_threads.end(); ++it) {
      if ((*it)->id == id && !(*it)->detached) {
        if ((*it)->done) {
          delete *it;
          s_threads.erase(it);
        } else {
          (*it)->detached = true; // (thread_entry frees it)
        }
        break;
      }
    }
  }
  return rc;
}

// -- thread-specific keys --

int emu_sdk_pthread_key_create(pthread_key_t *key, void (*destructor)(void *)) {
  const int rc = pthread_key_create(key, destructor);
  if (rc == 0) {
    track(s_keys, *key);
  }
  return rc;
}

int emu_sdk_pthread_key_delete(pthread_key_t key) {
  const int rc = pthread_key_delete(key);
  if (rc == 0) {
    untrack(s_keys, key);
  }
  return rc;
}

// -- mutexes --

int emu_sdk_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *attr) {
  const int rc = pthread_mutex_init(m, attr);
  if (rc == 0) {
    track(s_mutexes, *m);
  }
  return rc;
}

int emu_sdk_pthread_mutex_destroy(pthread_mutex_t *m) {
  const pthread_mutex_t was = m ? *m : pthread_mutex_t{};
  const int rc = pthread_mutex_destroy(m);
  if (rc == 0 && was != static_cast<pthread_mutex_t>(PTHREAD_MUTEX_INITIALIZER)) {
    untrack(s_mutexes, was);
  }
  return rc;
}

int emu_sdk_pthread_mutex_lock(pthread_mutex_t *m) {
  init_mutex_if_static(m);
  return pthread_mutex_lock(m);
}

int emu_sdk_pthread_mutex_trylock(pthread_mutex_t *m) {
  init_mutex_if_static(m);
  return pthread_mutex_trylock(m);
}

int emu_sdk_pthread_mutex_timedlock(pthread_mutex_t *m, const struct timespec *timeout) {
  init_mutex_if_static(m);
  return pthread_mutex_timedlock(m, timeout);
}

// -- condition variables --

int emu_sdk_pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *attr) {
  const int rc = pthread_cond_init(c, attr);
  if (rc == 0) {
    track(s_conds, *c);
  }
  return rc;
}

int emu_sdk_pthread_cond_destroy(pthread_cond_t *c) {
  const pthread_cond_t was = c ? *c : pthread_cond_t{};
  const int rc = pthread_cond_destroy(c);
  if (rc == 0 && was != static_cast<pthread_cond_t>(PTHREAD_COND_INITIALIZER)) {
    untrack(s_conds, was);
  }
  return rc;
}

int emu_sdk_pthread_cond_signal(pthread_cond_t *c) {
  init_cond_if_static(c);
  return pthread_cond_signal(c);
}

int emu_sdk_pthread_cond_broadcast(pthread_cond_t *c) {
  init_cond_if_static(c);
  return pthread_cond_broadcast(c);
}

int emu_sdk_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
  init_cond_if_static(c);
  return pthread_cond_wait(c, m);
}

int emu_sdk_pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *abstime) {
  init_cond_if_static(c);
  return pthread_cond_timedwait(c, m, abstime);
}

// -- priorities --

// a core's own threads and tasks, or the caller (the game's task): put back
// when the game ends. Not another firmware task's.
void emu_sdk_vTaskPrioritySet(TaskHandle_t task, UBaseType_t priority) {
  const TaskHandle_t self = xTaskGetCurrentTaskHandle();
  const TaskHandle_t target = task ? task : self;
  const auto p = static_cast<UBaseType_t>(clamp_priority(static_cast<int32_t>(priority)));
  {
    std::lock_guard<std::mutex> l(s_lock);
    const bool owned = is_core_thread(target) || emu::sdk::services::is_core_task(target);
    if (!owned) {
      if (target != self) {
        ESP_LOGW(TAG, "a core may not set the priority of a firmware task (%s)", pcTaskGetName(target));
        return;
      }
      if (std::none_of(s_priorities.begin(), s_priorities.end(), [&](const Priority &e) { return e.task == target; })) {
        s_priorities.push_back({target, uxTaskPriorityGet(target)});
      }
    }
  }
  vTaskPrioritySet(target, p);
}

} // extern "C"

namespace emu::sdk::services {

void release_threads(const char *core) {
  // one that just started may not have set its task yet
  for (int i = 0; i < 50; i++) {
    std::lock_guard<std::mutex> l(s_lock);
    if (std::all_of(s_threads.begin(), s_threads.end(), [](Thread *t) { return t->done || t->task.load(); })) {
      break;
    }
    vTaskDelay(1);
  }
  int running = 0;
  std::vector<pthread_t> unjoined;
  {
    // (under the lock: a thread being deleted is not in thread_entry's)
    std::lock_guard<std::mutex> l(s_lock);
    for (auto *t : s_threads) {
      if (!t->done) {
        running++;
        if (const TaskHandle_t task = t->task.load()) {
          vTaskDelete(task); // (what ESP-IDF keeps for it stays: the core did not end it)
        }
      } else {
        unjoined.push_back(t->id); // (finished, never joined: joining frees it)
      }
      delete t;
    }
    s_threads.clear();
  }
  for (auto id : unjoined) {
    pthread_join(id, nullptr);
  }
  std::vector<pthread_key_t> keys;
  std::vector<pthread_mutex_t> mutexes;
  std::vector<pthread_cond_t> conds;
  std::vector<Priority> priorities;
  {
    std::lock_guard<std::mutex> l(s_lock);
    keys.swap(s_keys);
    mutexes.swap(s_mutexes);
    conds.swap(s_conds);
    priorities.swap(s_priorities);
    s_configs.clear();
  }
  for (auto k : keys) {
    pthread_key_delete(k);
  }
  for (auto m : mutexes) {
    pthread_mutex_destroy(&m); // (a copy: the core's memory may be gone; one still locked stays)
  }
  for (auto c : conds) {
    pthread_cond_destroy(&c);
  }
  for (const auto &p : priorities) {
    vTaskPrioritySet(p.task, p.original);
  }
  if (running) {
    ESP_LOGE(TAG, "%s: deleted %d thread(s) still running (a core must join its threads in stop())", core, running);
  }
  if (!keys.empty() || !mutexes.empty() || !conds.empty()) {
    ESP_LOGI(TAG, "%s: freed %u mutex(es), %u condition variable(s), %u key(s) it left", core,
             static_cast<unsigned>(mutexes.size()), static_cast<unsigned>(conds.size()),
             static_cast<unsigned>(keys.size()));
  }
}

} // namespace emu::sdk::services
