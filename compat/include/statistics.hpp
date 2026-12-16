// emu-sdk compat: the firmwares' statistics.hpp, on the SDK's stats service
// (the firmware keeps the frame rate and frame times)
#pragma once
#include <cstdint>

#include "emu/sdk.hpp"

inline void update_frame_time(uint64_t frame_time) { emu::sdk::stats::frame_time(frame_time); }
inline void reset_frame_time() { emu::sdk::stats::reset(); }
