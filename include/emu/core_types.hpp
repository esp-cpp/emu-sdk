#pragma once
// The firmware side: which core plays which files, and the console the game
// list shows them under. It is data, not code: a table (cores.csv) the firmware
// has built in, and one more on the SD card whose lines come first. So a new
// core needs its .core file and a line on the card, and no new firmware.
//
// The table:
//
//   # a comment
//   [consoles]
//   # key, name, short name (in the game list's order)
//   nes, NES
//   genesis, Sega Genesis, Genesis
//
//   [files]
//   # file, core, console, options
//   .nes, nes, nes, load
//   .md, 32x, 32x, has=32X@0x100
//   .md, genesis, genesis, load
//   stage.dir, mgs, playstation
//
// file: the end of the game's file name if it starts with a dot (".nes"), else
// all of it ("stage.dir"); upper and lower case are the same. The first line
// that fits counts. core: <core>.core. Options, any number of them:
//   load           the firmware reads the file into its buffer for game files
//                  (LaunchInfo::rom_data); without it the core reads it itself,
//                  and gets the buffer as its scratch block
//   has=TEXT@N     only a file with TEXT in the 16 bytes from its byte N
//
// Standard C++ only: it runs (and is tested) anywhere.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace emu::sdk {

/// A console, as the game list shows it
struct ConsoleInfo {
  std::string key;        ///< its art and look: boxart/consoles/<key>.jpg
  std::string name;       ///< in the list's header
  std::string short_name; ///< in a badge
  int order = 0;          ///< its place in the list
};

/// What plays a game: a line of the table
struct CoreType {
  std::string core; ///< <core>.core
  std::shared_ptr<const ConsoleInfo> console; ///< (never null)
  bool load = false; ///< the firmware reads the file for the core
};

/// The tables, as one. What find() returned stays valid without them.
class CoreTypes {
public:
  /// Reads up to `size` bytes at `offset` of a file: how many it got
  using Read = std::function<size_t(const std::string &path, uint32_t offset, char *to, size_t size)>;
  /// Whether there is a core of that name
  using There = std::function<bool(const std::string &core)>;

  CoreTypes() = default;
  /// The firmware's table and the card's ("": none). The card's lines come
  /// first; its consoles rename the firmware's, and new ones go to the end of
  /// the list. What is wrong with a line goes to `notes` ("cores.csv on the
  /// card, line 7: ..."), the first twenty: such a line is left out, the others
  /// count.
  CoreTypes(std::string_view built_in, std::string_view card, std::vector<std::string> *notes = nullptr);

  /// What plays the file at `path`, or null. The file is only read for a line
  /// with `has`. A line whose core is not `there` does not count.
  std::shared_ptr<const CoreType> find(const std::string &path, const Read &read, const There &there = nullptr) const;

private:
  struct Line {
    std::string file; // (lower case)
    std::string has;
    uint32_t offset = 0;
    std::shared_ptr<const CoreType> type;
  };
  std::vector<Line> lines_;
};

} // namespace emu::sdk
