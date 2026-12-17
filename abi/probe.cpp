// Every firmware service in include/emu/sdk.hpp, by address: tools/abi.py
// compiles this and lists what it references, which is abi/emu.abi's
// symbols. A function added to sdk.hpp is added here too (with the minor
// version that adds it in abi/emu.abi).
#include "emu/sdk.hpp"

namespace sdk = emu::sdk;

__attribute__((used)) const void *const emu_sdk_probe[] = {
    // 1.0
    reinterpret_cast<const void *>(&sdk::video::frame_buffer),
    reinterpret_cast<const void *>(&sdk::video::native_size),
    reinterpret_cast<const void *>(&sdk::video::palette),
    reinterpret_cast<const void *>(&sdk::video::push_frame),
    reinterpret_cast<const void *>(&sdk::video::frame_slot_free),
    reinterpret_cast<const void *>(&sdk::video::frame_in_use),
    reinterpret_cast<const void *>(&sdk::audio::sample_rate),
    reinterpret_cast<const void *>(&sdk::audio::play),
    reinterpret_cast<const void *>(&sdk::input::buttons),
    reinterpret_cast<const void *>(&sdk::timer::now_us),
    reinterpret_cast<const void *>(&sdk::timer::sleep_us),
    reinterpret_cast<const void *>(&sdk::memory::alloc),
    reinterpret_cast<const void *>(&sdk::memory::free),
    reinterpret_cast<const void *>(&sdk::memory::pool_alloc),
    reinterpret_cast<const void *>(&sdk::memory::pool_clear),
    reinterpret_cast<const void *>(&sdk::memory::pool_used),
    reinterpret_cast<const void *>(&sdk::stats::frame_time),
    reinterpret_cast<const void *>(&sdk::stats::reset),
    reinterpret_cast<const void *>(&sdk::console::print),
    reinterpret_cast<const void *>(&sdk::console::vprint),
    reinterpret_cast<const void *>(&sdk::host::version),
    reinterpret_cast<const void *>(&sdk::host::panic),
    reinterpret_cast<const void *>(&sdk::host::std_stream),
    // 1.1
    reinterpret_cast<const void *>(&sdk::audio::muted),
    reinterpret_cast<const void *>(&sdk::host::unlocked),
    reinterpret_cast<const void *>(static_cast<sdk::task::Task *(*)(const char *, sdk::task::Entry, void *, uint32_t,
                                                                     int32_t, int32_t) noexcept>(&sdk::task::start)),
    reinterpret_cast<const void *>(&sdk::task::join),
    reinterpret_cast<const void *>(&sdk::task::yield),
    reinterpret_cast<const void *>(&sdk::task::cpu),
    reinterpret_cast<const void *>(&sdk::sync::semaphore),
    reinterpret_cast<const void *>(&sdk::sync::give),
    reinterpret_cast<const void *>(&sdk::sync::take),
    reinterpret_cast<const void *>(static_cast<void (*)(sdk::sync::Semaphore *) noexcept>(&sdk::sync::destroy)),
    reinterpret_cast<const void *>(&sdk::memory::free_bytes),
    reinterpret_cast<const void *>(&sdk::memory::largest_free),
    reinterpret_cast<const void *>(&sdk::settings::value),
    // 1.2
    reinterpret_cast<const void *>(&sdk::input::haptic),
    // 1.3
    reinterpret_cast<const void *>(static_cast<sdk::task::Task *(*)(const char *, sdk::task::Entry, void *, uint32_t,
                                                                     int32_t, int32_t, sdk::memory::Kind) noexcept>(
        &sdk::task::start)),
    reinterpret_cast<const void *>(&sdk::task::suspend),
    reinterpret_cast<const void *>(&sdk::task::resume),
    reinterpret_cast<const void *>(&sdk::task::kill),
    reinterpret_cast<const void *>(&sdk::task::thread_config),
    // 1.4
    reinterpret_cast<const void *>(&sdk::input::buttons_latched),
    reinterpret_cast<const void *>(&sdk::host::end_game),
    // 1.5
    reinterpret_cast<const void *>(&sdk::input::touch),
    reinterpret_cast<const void *>(&sdk::input::touch_buttons),
    reinterpret_cast<const void *>(&sdk::input::touch_pointer_only),
    reinterpret_cast<const void *>(&sdk::input::devices),
    reinterpret_cast<const void *>(&sdk::input::keyboard),
    reinterpret_cast<const void *>(&sdk::input::take_mouse),
    reinterpret_cast<const void *>(&sdk::input::sticks),
    reinterpret_cast<const void *>(&sdk::memory::arena_create),
    reinterpret_cast<const void *>(&sdk::memory::arena_destroy),
    reinterpret_cast<const void *>(&sdk::memory::arena_alloc),
    reinterpret_cast<const void *>(&sdk::memory::arena_realloc),
    reinterpret_cast<const void *>(&sdk::memory::arena_free),
    reinterpret_cast<const void *>(&sdk::memory::arena_size),
    reinterpret_cast<const void *>(&sdk::memory::arena_info),
    reinterpret_cast<const void *>(&sdk::task::native_handle),
    reinterpret_cast<const void *>(&sdk::video::fill16),
    reinterpret_cast<const void *>(&sdk::sync::critical_enter),
    reinterpret_cast<const void *>(&sdk::sync::critical_exit),
    reinterpret_cast<const void *>(&sdk::host::core_id),
    reinterpret_cast<const void *>(&sdk::task::start_static),
    reinterpret_cast<const void *>(&sdk::sync::count),
    // 1.6
    reinterpret_cast<const void *>(&sdk::memory::alloc_code),
    reinterpret_cast<const void *>(&sdk::memory::sync_code),
    reinterpret_cast<const void *>(&sdk::sync::mutex),
    reinterpret_cast<const void *>(&sdk::sync::lock),
    reinterpret_cast<const void *>(&sdk::sync::unlock),
    reinterpret_cast<const void *>(static_cast<void (*)(sdk::sync::Mutex *) noexcept>(&sdk::sync::destroy)),
};
