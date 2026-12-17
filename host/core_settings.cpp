// A core's settings, the firmware side (include/emu/core_settings.hpp), and
// the service that hands them to the core (settings::value(), weak like the
// other common services: host/services.cpp).
#include "emu/core_settings.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <sys/stat.h>

#include "esp_log.h"

namespace {

const char *TAG = "emu-sdk";
constexpr size_t kMaxSettings = 32;

struct State {
  const emu::sdk::settings::Setting *settings = nullptr;
  size_t count = 0;
  uint32_t per_game = 0; // (1.7) bit i: setting i's value is the game's own
  std::string game;      // ...this game's (its lines' key: "key@game")
  std::string path;
  std::vector<std::string> other_lines; // (other keys' lines: kept as they were)
};
State s_state;
// (read by the core's tasks while the menu's task sets them)
std::atomic<int32_t> s_values[kMaxSettings];
bool s_stored[kMaxSettings];
std::atomic<bool> s_changed{false};

int32_t valid(const emu::sdk::settings::Setting &s, int32_t v) {
  using emu::sdk::settings::Kind;
  switch (s.kind) {
  case Kind::Choice:
    return v >= 0 && static_cast<uint32_t>(v) < s.choice_count ? v : s.default_value;
  case Kind::Toggle:
    return v == 0 || v == 1 ? v : s.default_value;
  case Kind::Number:
    return v >= s.min && v <= s.max ? v : s.default_value;
  }
  return s.default_value;
}

void write_file() {
  // (its folder, if it is the first file there)
  const auto slash = s_state.path.rfind('/');
  if (slash != std::string::npos && slash > 0) {
    mkdir(s_state.path.substr(0, slash).c_str(), 0777);
  }
  FILE *f = fopen(s_state.path.c_str(), "w");
  if (!f) {
    ESP_LOGE(TAG, "core settings: cannot write %s (errno %d)", s_state.path.c_str(), errno);
    return;
  }
  for (size_t i = 0; i < s_state.count; i++) {
    if (s_stored[i]) {
      if (s_state.per_game & (1u << i)) {
        fprintf(f, "%s@%s=%ld\n", s_state.settings[i].key, s_state.game.c_str(), static_cast<long>(s_values[i].load()));
      } else {
        fprintf(f, "%s=%ld\n", s_state.settings[i].key, static_cast<long>(s_values[i].load()));
      }
    }
  }
  for (const auto &line : s_state.other_lines) {
    fprintf(f, "%s\n", line.c_str());
  }
  fclose(f);
}

} // namespace

namespace emu::sdk::core_settings {

void open(const CoreInfo &info, const char *path, const char *game) {
  close();
  // (a 1.0 core's CoreInfo ends before its settings)
  if (info.size < offsetof(CoreInfo, setting_count) + sizeof(info.setting_count) || !info.settings) {
    return;
  }
  s_state.settings = info.settings;
  s_state.count = info.setting_count < kMaxSettings ? info.setting_count : kMaxSettings;
  s_state.path = path;
  // (1.7: the game's own settings; without a game they are the core's)
  if (game && *game && info.size >= offsetof(CoreInfo, per_game_settings) + sizeof(info.per_game_settings)) {
    s_state.per_game = info.per_game_settings;
    s_state.game = game;
  }
  for (size_t i = 0; i < s_state.count; i++) {
    s_values[i] = valid(s_state.settings[i], s_state.settings[i].default_value);
    s_stored[i] = false;
  }
  FILE *f = fopen(path, "r");
  if (!f) {
    return;
  }
  char line[160];
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = '\0';
    char *eq = strchr(line, '=');
    if (!eq) {
      continue;
    }
    *eq = '\0';
    // "key@game": a game's own value, this game's or another's (kept as is)
    char *at = strchr(line, '@');
    if (at) {
      *at = '\0';
    }
    bool known = false;
    for (size_t i = 0; i < s_state.count; i++) {
      const bool per_game = s_state.per_game & (1u << i);
      if (per_game != (at != nullptr) || (at && s_state.game != at + 1)) {
        continue;
      }
      if (strcmp(line, s_state.settings[i].key) == 0) {
        char *end;
        const long v = strtol(eq + 1, &end, 10);
        s_values[i] = valid(s_state.settings[i], end != eq + 1 ? static_cast<int32_t>(v) : INT32_MIN);
        s_stored[i] = true;
        known = true;
      }
    }
    if (!known) {
      if (at) {
        *at = '@';
      }
      *eq = '=';
      s_state.other_lines.emplace_back(line);
    }
  }
  fclose(f);
}

void close() {
  s_state = State{};
  s_changed = false;
}

size_t count() { return s_state.count; }

const settings::Setting *setting(size_t index) {
  return index < s_state.count ? &s_state.settings[index] : nullptr;
}

int32_t value(size_t index) { return index < s_state.count ? s_values[index].load() : 0; }

bool stored(size_t index) { return index < s_state.count && s_stored[index]; }

bool set(size_t index, int32_t v) {
  if (index >= s_state.count) {
    return false;
  }
  v = valid(s_state.settings[index], v);
  const bool different = v != s_values[index].load();
  s_values[index] = v;
  if (different || !s_stored[index]) {
    s_stored[index] = true;
    write_file();
  }
  if (different) {
    s_changed = true;
  }
  return different;
}

bool changed() { return s_changed.exchange(false); }

} // namespace emu::sdk::core_settings

namespace emu::sdk {
inline namespace v1 {
namespace settings {
__attribute__((weak)) int32_t value(uint32_t index) noexcept { return core_settings::value(index); }
} // namespace settings
} // namespace v1
} // namespace emu::sdk
