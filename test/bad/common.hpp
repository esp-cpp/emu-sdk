// the smallest core, for the cases that must not build
#pragma once
#include "emu/sdk.hpp"

namespace bad {
namespace sdk = emu::sdk;
int work();
class Core final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &) noexcept override { return work() ? sdk::Status::Ok : sdk::Status::Error; }
  void run() noexcept override {}
  void reset() noexcept override {}
  bool save_state(const char *) noexcept override { return false; }
  bool load_state(const char *) noexcept override { return false; }
  sdk::Frame frame() noexcept override { return {}; }
  void paused(bool) noexcept override {}
  void stop() noexcept override {}
};
inline Core core;
inline const sdk::CoreInfo info{.size = sizeof(sdk::CoreInfo), .sdk_version = sdk::kVersion, .name = "bad",
                                .version = "0", .save_extension = ".sav", .display_width = 1,
                                .display_height = 1, .core = &core};
} // namespace bad
EMU_SDK_CORE(bad::info)
