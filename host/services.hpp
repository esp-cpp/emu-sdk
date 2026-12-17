// host/services.cpp, for the loader
#pragma once

namespace emu::sdk::services {
/// Delete the tasks and semaphores the core `core` left (it is being
/// unloaded), with a message if there are any
void release_leftovers(const char *core);
/// (host/threads.cpp) End or free the threads, keys, mutexes and condition
/// variables the core left, and put back the priorities it changed
void release_threads(const char *core);
/// Whether `task` (a FreeRTOS handle) is one the core started (task::start)
bool is_core_task(void *task);
/// (1.4) Forget a host::end_game() (a new core is loaded)
void clear_game_ended();
} // namespace emu::sdk::services
