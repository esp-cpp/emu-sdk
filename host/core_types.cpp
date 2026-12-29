// Which core plays which files (emu/core_types.hpp)
#include "emu/core_types.hpp"

#include <algorithm>
#include <map>

namespace emu::sdk {

namespace {

constexpr size_t kHasWindow = 16;    // the bytes a `has` looks at
constexpr size_t kLongestCore = 32;  // (a file name on the card: <core>.core)
constexpr size_t kMostNotes = 20;    // (a file that is no table at all: a note for each of its lines)

using Notes = std::vector<std::string>;

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

std::string lower(std::string_view s) {
  std::string out(s);
  for (char &c : out) c = lower(c);
  return out;
}

std::string_view trim(std::string_view s) {
  constexpr std::string_view space = " \t\r\n\v\f";
  const size_t first = s.find_first_not_of(space);
  if (first == s.npos) return {};
  return s.substr(first, s.find_last_not_of(space) - first + 1);
}

// the next piece of `s` up to `end`, which goes with it
std::string_view next(std::string_view &s, char end) {
  const size_t at = s.find(end);
  const std::string_view piece = s.substr(0, at);
  s = at == s.npos ? std::string_view{} : s.substr(at + 1);
  return piece;
}

// a core's or a console's: part of a file name on the card
bool is_key(std::string_view s) {
  return !s.empty() && s.size() <= kLongestCore && std::all_of(s.begin(), s.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}

// a byte's number, 256 or 0x100
bool number(std::string_view s, uint32_t &out) {
  uint32_t base = 10;
  if (s.size() > 2 && s[0] == '0' && lower(s[1]) == 'x') {
    base = 16;
    s.remove_prefix(2);
  }
  if (s.empty() || s.size() > 7) return false; // (28 bits: more than any game)
  out = 0;
  for (const char c : s) {
    const char l = lower(c);
    const uint32_t digit = l >= '0' && l <= '9' ? l - '0' : l >= 'a' && l <= 'f' ? l - 'a' + 10 : 99;
    if (digit >= base) return false;
    out = out * base + digit;
  }
  return true;
}

// `line(section, text, number)` for each line of a table that says something
template <typename F> void each_line(std::string_view table, F &&line) {
  if (table.substr(0, 3) == "\xEF\xBB\xBF") table.remove_prefix(3); // (some editors' first bytes)
  std::string section;
  for (int n = 1; !table.empty(); n++) {
    const std::string_view text = trim(next(table, '\n'));
    if (text.find_first_not_of(", \t") == text.npos || text[0] == '#') continue; // (an empty row of a spreadsheet: ,,,)
    if (text[0] == '[') {
      section = lower(trim(text.substr(0, text.find(',')))); // (a spreadsheet writes [files],,,)
      if (section == "[consoles]" || section == "[files]") continue;
    }
    line(section, text, n);
  }
}

} // namespace

CoreTypes::CoreTypes(std::string_view built_in, std::string_view card, Notes *notes) {
  struct Table {
    std::string_view text;
    const char *name;
  };
  const Table firmwares{built_in, "the firmware's cores.csv"}, cards{card, "cores.csv on the card"};
  const auto note = [&](const Table &table, int line, const std::string &what) {
    if (!notes || notes->size() > kMostNotes) return;
    notes->push_back(notes->size() == kMostNotes ? "(and more)"
                                                 : std::string(table.name) + ", line " + std::to_string(line) + ": " + what);
  };

  // the consoles: in the firmware's order, by the card's names
  std::map<std::string, std::shared_ptr<ConsoleInfo>> consoles;
  const auto console = [&](const std::string &key) {
    auto &c = consoles[key];
    if (!c) c = std::make_shared<ConsoleInfo>(ConsoleInfo{key, key, key, static_cast<int>(consoles.size())});
    return c;
  };
  for (const Table &table : {firmwares, cards}) {
    each_line(table.text, [&](const std::string &section, std::string_view text, int line) {
      if (section != "[consoles]") {
        if (section != "[files]") note(table, line, "not under [consoles] or [files]");
        return;
      }
      const std::string key = lower(trim(next(text, ',')));
      const std::string_view name = trim(next(text, ',')), short_name = trim(next(text, ','));
      if (!is_key(key) || name.empty()) {
        note(table, line, "a console is: key, name, short name");
        return;
      }
      const auto c = console(key);
      c->name = name;
      c->short_name = short_name.empty() ? name : short_name;
    });
  }

  // the files: the card's first
  for (const Table &table : {cards, firmwares}) {
    each_line(table.text, [&](const std::string &section, std::string_view text, int line) {
      if (section != "[files]") return;
      Line l;
      auto type = std::make_shared<CoreType>();
      l.file = lower(trim(next(text, ',')));
      type->core = lower(trim(next(text, ',')));
      const std::string key = lower(trim(next(text, ',')));
      if (l.file.empty() || l.file == "." || l.file.find('/') != l.file.npos || !is_key(type->core) || !is_key(key)) {
        note(table, line, "a file is: ending or name, core, console, options");
        return;
      }
      while (!text.empty()) {
        const std::string_view option = trim(next(text, ','));
        if (option.empty()) continue;
        if (lower(option) == "load") {
          type->load = true;
          continue;
        }
        const size_t at = option.rfind('@');
        if (lower(option.substr(0, 4)) == "has=" && at != option.npos && at > 4 && at - 4 <= kHasWindow &&
            number(option.substr(at + 1), l.offset)) {
          l.has = option.substr(4, at - 4);
          continue;
        }
        note(table, line, "\"" + std::string(option) + "\" is not an option");
        return; // (without it the line could mean more files than it should)
      }
      if (!consoles.count(key)) note(table, line, "the console \"" + key + "\" has no line under [consoles]: it goes to the end");
      type->console = console(key);
      l.type = std::move(type);
      lines_.push_back(std::move(l));
    });
  }
}

std::shared_ptr<const CoreType> CoreTypes::find(const std::string &path, const Read &read, const There &there) const {
  const std::string name = lower(std::string_view(path).substr(path.rfind('/') + 1)); // (npos + 1: all of it)
  for (const Line &l : lines_) {
    if (l.file[0] == '.' ? name.size() < l.file.size() || name.compare(name.size() - l.file.size(), l.file.npos, l.file) != 0
                         : name != l.file) {
      continue;
    }
    if (there && !there(l.type->core)) continue;
    if (!l.has.empty()) {
      char bytes[kHasWindow];
      const size_t got = read ? read(path, l.offset, bytes, sizeof bytes) : 0;
      if (std::string_view(bytes, std::min(got, sizeof bytes)).find(l.has) == std::string_view::npos) continue;
    }
    return l.type;
  }
  return nullptr;
}

} // namespace emu::sdk
