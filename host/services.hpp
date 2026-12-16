// host/services.cpp, for the loader
#pragma once

namespace emu::sdk::services {
/// Delete the tasks and semaphores the core `core` left (it is being
/// unloaded), with a message if there are any
void release_leftovers(const char *core);
} // namespace emu::sdk::services
