// cores.csv (host/core_types.cpp): what plays which file. A plain program:
// tools/run_tests.py builds it for the machine it runs on.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

#include "emu/core_types.hpp"

using emu::sdk::CoreTypes;

static int failures = 0;
static void check(bool ok, const char *what) {
  if (!ok) failures++;
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

static const char kBuiltIn[] = R"(# the firmware's
[consoles]
nes, NES
genesis, Sega Genesis, Genesis
32x, Sega 32X, 32X
playstation, PlayStation
pc, PC

[files]
.nes, nes, nes, load
.md, 32x, 32x, has=32X@0x100
.md, genesis, genesis, load
.gen, genesis, genesis, load
stage.dir, mgs, playstation
jk1.gob, jk, pc
.gob, darkforces, pc
.p8, pico8, pc
.p8.png, pico8, pc
)";

// the files a `has` reads, and how often one was
static std::map<std::string, std::string> files;
static int reads = 0;
static size_t read_file(const std::string &path, uint32_t offset, char *to, size_t size) {
  reads++;
  const auto it = files.find(path);
  if (it == files.end() || it->second.size() <= offset) return 0;
  const size_t n = std::min<size_t>(size, it->second.size() - offset);
  memcpy(to, it->second.data() + offset, n);
  return n;
}

static std::string core(const CoreTypes &t, const char *path, const CoreTypes::There &there = nullptr) {
  const auto type = t.find(path, read_file, there);
  return type ? type->core : "-";
}

int main() {
  std::vector<std::string> notes;
  const CoreTypes t(kBuiltIn, "", &notes);
  check(notes.empty(), "the table is all right");
  check(core(t, "/sdcard/mario.nes") == "nes" && core(t, "/sdcard/MARIO.NES") == "nes" && core(t, "mario.nes") == "nes",
        "an ending, in any case, with and without a folder");
  check(core(t, "/sdcard/nes") == "-" && core(t, "/sdcard/.nes") == "nes" && core(t, "/sdcard/mario.nes.txt") == "-" &&
            core(t, "/sdcard/x.nes/readme") == "-" && core(t, "") == "-" && core(t, "/") == "-",
        "nothing else has that ending");
  check(core(t, "/sdcard/mgs/STAGE.DIR") == "mgs" && core(t, "/sdcard/mgs/OLDSTAGE.DIR") == "-", "a whole name is only that");
  check(core(t, "/sdcard/jk/JK1.GOB") == "jk" && core(t, "/sdcard/df/DARK.GOB") == "darkforces", "the first line that fits");
  check(core(t, "/sdcard/a.p8") == "pico8" && core(t, "/sdcard/a.p8.png") == "pico8" && core(t, "/sdcard/a.png") == "-",
        "an ending of two parts");
  check(reads == 0, "no file was read for these");

  files["/sdcard/32.md"] = std::string(0x100, 'x') + "SEGA 32X        ";
  files["/sdcard/late.md"] = std::string(0x110, 'x') + "32X";
  files["/sdcard/16.md"] = std::string(0x100, 'x') + "SEGA GENESIS    ";
  files["/sdcard/short.md"] = "SEGA 32X";
  check(core(t, "/sdcard/32.md") == "32x" && core(t, "/sdcard/16.md") == "genesis" && core(t, "/sdcard/late.md") == "genesis" &&
            core(t, "/sdcard/short.md") == "genesis" && core(t, "/sdcard/missing.md") == "genesis",
        "has: 16 bytes from there, and only there");
  check(core(t, "/sdcard/32.md", [](const std::string &c) { return c != "32x"; }) == "genesis" &&
            core(t, "/sdcard/a.nes", [](const std::string &) { return false; }) == "-",
        "a line whose core is missing does not count");

  const auto nes = t.find("a.nes", read_file), mgs = t.find("stage.dir", read_file), gen = t.find("a.gen", read_file);
  check(nes->load && !mgs->load && gen->load, "load");
  check(nes->console->name == "NES" && nes->console->short_name == "NES" && gen->console->name == "Sega Genesis" &&
            gen->console->short_name == "Genesis" && gen->console->key == "genesis",
        "a console's names");
  check(nes->console->order < gen->console->order && gen->console->order < mgs->console->order, "the consoles' order");
  check(t.find("jk1.gob", read_file)->console == t.find("dark.gob", read_file)->console, "one console, however many cores");

  // the card's
  const char kCard[] = "\xEF\xBB\xBF[Consoles]\r\nngp, Neo Geo Pocket, NGP\r\nnes, Famicom\r\n\r\n[FILES]\r\n"
                       " .NGC , NGP , ngp , LOAD \r\n.nes, nes2, nes\r\n.xyz, xyz, new";
  notes.clear();
  std::shared_ptr<const emu::sdk::CoreType> kept;
  {
    const CoreTypes both(kBuiltIn, kCard, &notes);
    check(core(both, "a.nes") == "nes2" && core(both, "a.ngc") == "ngp" && core(both, "a.gen") == "genesis", "the card's lines come first");
    kept = both.find("a.ngc", read_file);
    check(kept->load && kept->console->short_name == "NGP" && kept->console->order > both.find("a.p8", read_file)->console->order,
          "a new console goes to the end");
    check(both.find("a.nes", read_file)->console->name == "Famicom" &&
              both.find("a.nes", read_file)->console->order < both.find("a.gen", read_file)->console->order,
          "a console renamed stays in its place");
    check(core(both, "a.nes", [](const std::string &c) { return c != "nes2"; }) == "nes", "without the card's core: the firmware's");
    check(both.find("a.xyz", read_file)->console->name == "new" && notes.size() == 1 && notes[0].find("line 8:") != notes[0].npos &&
              notes[0].find("on the card") != notes[0].npos,
          "a console without a line: shown by its key, and noted");
  }
  check(kept->core == "ngp" && kept->console->name == "Neo Geo Pocket", "what was found outlives the tables");

  // as a spreadsheet saves it: each line as long as the longest
  notes.clear();
  const CoreTypes sheet(kBuiltIn, "[consoles],,,\r\n# key, name, short name,\r\nngp,Neo Geo Pocket,NGP,\r\n,,,\r\n"
                                  "[files],,,\r\n# file, core, console, options\r\n.ngp,ngp,ngp,load\r\n.xyz,ngp,ngp,\r\n", &notes);
  check(core(sheet, "a.ngp") == "ngp" && core(sheet, "a.xyz") == "ngp" && core(sheet, "a.nes") == "nes" &&
            sheet.find("a.ngp", read_file)->console->short_name == "NGP" && sheet.find("a.ngp", read_file)->load &&
            !sheet.find("a.xyz", read_file)->load && notes.empty(),
        "a table from a spreadsheet");

  // what is wrong with a line
  const char *const wrong[] = {"[files]\n.a", "[files]\n.a, b", "[files]\n, b, pc", "[files]\n., b, pc", "[files]\n.a, ../b, pc",
                               "[files]\n.a, b c, pc", "[files]\nx/y.a, b, pc", "[files]\n.a, b, pc, laod", "[files]\n.a, b, pc, has=X",
                               "[files]\n.a, b, pc, has=@1", "[files]\n.a, b, pc, has=X@1g", "[files]\n.a, b, pc, has=X@0x123456789",
                               "[files]\n.a, b, pc, has=12345678901234567@0", "[files]\n.a, abcdefghijklmnopqrstuvwxyz0123456, pc",
                               "[consoles]\nab", "[consoles]\na b, C", ".a, b, pc", "[file]"};
  bool all = true;
  for (const char *w : wrong) {
    notes.clear();
    const CoreTypes bad(kBuiltIn, w, &notes);
    if (notes.size() != 1 || core(bad, "x.a") != "-" || core(bad, "a.nes") != "nes") {
      all = false;
      printf("     (%s: %u notes)\n", w, (unsigned)notes.size());
    }
  }
  check(all, "a wrong line is noted and left out, the others count");
  notes.clear();
  check(core(CoreTypes("", "", &notes), "a.nes") == "-" && core(CoreTypes(), "a.nes") == "-" && notes.empty(), "no table at all");
  std::string junk;
  for (int i = 0; i < 5000; i++) junk += "junk\n";
  const CoreTypes none("", junk, &notes);
  check(notes.size() == 21 && notes.back() == "(and more)", "a file that is no table: some notes, not all");
  const std::string noise(20000, ','), dots(5000, '\n');
  check(core(CoreTypes(noise, dots + "[files]\n.nes,nes,nes" + noise), "a.nes") == "nes", "long lines, many lines");

  printf("%s\n", failures ? "FAILED" : "all ok");
  return failures != 0;
}
