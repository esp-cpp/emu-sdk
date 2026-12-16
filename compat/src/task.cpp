// emu-sdk compat: espp::Task on the SDK's tasks (compat/include/task.hpp)
#include "task.hpp"

namespace espp {

void Task::entry(void *arg) {
  auto *self = static_cast<Task *>(arg);
  while (!self->stop_.load()) {
    if (self->config_.callback && self->config_.callback()) {
      break; // (the callback asked to stop)
    }
  }
}

bool Task::start() {
  if (task_) {
    return true;
  }
  stop_ = false;
  const auto &c = config_.task_config;
  task_ = emu::sdk::task::start(c.name.c_str(), &Task::entry, this, static_cast<uint32_t>(c.stack_size_bytes), 0,
                                c.core_id);
  return task_ != nullptr;
}

bool Task::stop() {
  if (!task_) {
    return false;
  }
  stop_ = true;
  emu::sdk::task::join(task_);
  task_ = nullptr;
  return true;
}

} // namespace espp
