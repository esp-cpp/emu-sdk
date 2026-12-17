#pragma once
// The firmware side: loading a core file (include/emu/core_file.h) into the
// core window and starting it. One core at a time.
//
// The firmware also implements the services of include/emu/sdk.hpp and
// exports them, with the C library functions of abi/libc.abi, through the
// table cmake/emu_host.cmake generates (emu_sdk_host_exports()).
#include <cstddef>

#include "emu/sdk.hpp"

namespace emu::sdk::loader {

/// Load the core file at `path` and run its entry point: its CoreInfo, or
/// null with `error` set to why (a sentence or two for the player: missing,
/// damaged, made for another chip or a newer SDK, a firmware function it
/// needs that this firmware lacks, no memory). Unloads the core loaded
/// before, if any (its Core::stop() must have run).
const CoreInfo *load(const char *path, char *error, size_t error_size);

/// Unload the loaded core (after its Core::stop()): its code and data are
/// gone, the memory goes back to the heap. Nothing when none is loaded.
void unload();

/// The loaded core's name, "" for none
const char *loaded();

/// The fast internal RAM (DMA-capable: not the RTC / LP SRAM) the loader
/// leaves free when it places a core's fast sections (include/emu/fast.h),
/// data first: what does not fit stays in PSRAM. Default 16 KB; set it
/// before load().
void set_internal_reserve(size_t bytes);

/// (1.4) Whether the loaded core ended its game itself (host::end_game())
/// since the last call: the firmware stops it and goes back to its game list
bool game_ended();

} // namespace emu::sdk::loader
