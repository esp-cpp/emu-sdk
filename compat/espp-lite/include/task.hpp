// emu-sdk compat (espp-lite, for a COMPAT core that does not build espp
// itself: emu_sdk_add_core's ESPP builds the real one): the part of espp's
// Task the ports use: a task that calls a callback until it returns true or
// the task is stopped, on the SDK's tasks (compat/espp-lite/src/task.cpp).
// Its priority is the starting task's (the SDK's are relative); the stack is
// internal RAM (stack_alloc_caps is ignored).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "emu/sdk.hpp"

namespace espp {
class Task {
public:
  using simple_callback_fn = std::function<bool()>;
  struct BaseConfig {
    std::string name;
    size_t stack_size_bytes{4096};
    size_t priority{0};
    int core_id{-1};
    uint32_t stack_alloc_caps{0};
  };
  struct Config {
    simple_callback_fn callback;
    BaseConfig task_config;
  };

  static std::unique_ptr<Task> make_unique(const Config &config) { return std::make_unique<Task>(config); }

  explicit Task(const Config &config) : config_(config) {}
  ~Task() { stop(); }
  Task(const Task &) = delete;
  Task &operator=(const Task &) = delete;

  bool start();
  /// Ask the callback loop to end and wait for it
  bool stop();
  bool is_started() const { return task_ != nullptr; }
  bool is_running() const { return is_started(); }

private:
  static void entry(void *arg);
  Config config_;
  emu::sdk::task::Task *task_{nullptr};
  std::atomic<bool> stop_{false};
};
} // namespace espp
