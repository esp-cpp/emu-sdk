#pragma once
// The firmware side of a core's settings (sdk.hpp, CoreInfo::settings): the
// player's values, kept in a text file per core ("key=value" lines), served
// to the core by settings::value(). The firmware shows them in its menu
// (count(), setting(), value(), set()) and calls Core::settings_changed()
// when changed() says so. One core's at a time.
#include <cstddef>
#include <cstdint>

#include "emu/sdk.hpp"

namespace emu::sdk::core_settings {

/// The settings of the core `info` describes, with the values in the file
/// at `path` (the firmware picks it; missing or unreadable: the defaults).
/// A value out of a setting's range is its default. `game` (1.7): the game's
/// name (e.g. its ROM file's), for the settings that are the game's own
/// (CoreInfo::per_game_settings): kept in the same file as "key@game=value".
void open(const CoreInfo &info, const char *path, const char *game = nullptr);
/// Forget them (the core goes): no settings, value() 0
void close();

size_t count();
/// The setting at `index` (null past count())
const settings::Setting *setting(size_t index);
int32_t value(size_t index);
/// Whether the file has a value for it (false: the default, the player never
/// chose; a firmware may carry an older setting of its own over)
bool stored(size_t index);
/// The player's choice: kept (clamped to the setting's range) and the file
/// written; true if the value changed
bool set(size_t index, int32_t value);
/// Whether a value changed since the last call (then the firmware calls
/// Core::settings_changed(), on the game's task)
bool changed();

} // namespace emu::sdk::core_settings
