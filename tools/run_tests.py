#!/usr/bin/env python3
"""emu-sdk's tests that need no board, for each chip whose compiler is on the
PATH (ESP-IDF's export.sh puts them there):

1. tools/abi.py: abi/emu.abi matches include/emu/sdk.hpp (as that chip's
   compiler mangles it).
2. tools/gen_exports.py: the chip's export table (every symbol once, sorted).
3. test/selftest builds into a core file whose header is right (magic,
   format, chip, SDK version, the chip's window, entry, CRC) and whose
   imports are all in the ABI.
4. The selftest core built from a copy of the SDK in another folder is the
   same file, byte for byte.
5. test/bad: cores that must not build fail with mkcore's message (a
   firmware function outside the ABI, a thread-local variable); one that has
   a folder of this machine in it builds with a warning.

And, if this machine has a C++ compiler of its own, test/core_types: which
core plays which file (cores.csv).

    run_tests.py [--chip esp32p4 --chip esp32s3] [--build DIR] [--espp DIR] [--keep]

The selftest core files are left in DIR/<chip>/selftest/selftest.core (for a
board: test/selftest/selftest.cpp says how to run it).
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

SDK = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CHIPS = {
    "esp32p4": {"cxx": "riscv32-esp-elf-g++", "window": 0x4A000000, "data_alias": 0, "fast_align": 4096},
    "esp32s3": {"cxx": "xtensa-esp32s3-elf-g++", "window": 0x43400000, "data_alias": -0x06000000, "fast_align": 16},
}
FAILURES = []
ESPP = None  # (--espp: the selftest builds espp in)


def say(ok, what):
    print(("ok    " if ok else "FAIL  ") + what, flush=True)
    if not ok:
        FAILURES.append(what)
    return ok


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def abi_symbols(chip):
    syms = set()
    for name in ("libc.abi", "emu.abi"):
        for line in open(os.path.join(SDK, "abi", name)):
            words = line.split("#", 1)[0].split()
            chips = [w[1:] for w in words[2:] if w.startswith("@")]
            if words and (not chips or chip in chips):
                syms.add(words[1])
    return syms


def cmake_core(project, build, chip, extra=(), sdk=SDK):
    """configure + build a core project; (returncode, output)"""
    cfg = run(["cmake", "-S", project, "-B", build, "-G", "Ninja", f"-DEMU_SDK_DIR={sdk}",
               f"-DCMAKE_TOOLCHAIN_FILE={sdk}/cmake/toolchain-{chip}.cmake", *extra])
    if cfg.returncode != 0:
        return cfg.returncode, cfg.stdout + cfg.stderr
    b = run(["cmake", "--build", build])
    return b.returncode, b.stdout + b.stderr


def check_core_file(path, chip, imports_txt):
    data = open(path, "rb").read()
    h = struct.unpack_from("<8sII16s16sIIIIIIIII32s32s", data, 0)
    magic, fmt, hsize, target, name, sdk_version, base, image_size, mem_size, entry, slots, names, count, crc = h[:14]
    hdr = open(os.path.join(SDK, "include/emu/sdk.hpp")).read()
    major, minor = (int(re.search(rf"#define EMU_SDK_VERSION_{k} (\d+)", hdr).group(1)) for k in ("MAJOR", "MINOR"))
    c = CHIPS[chip]
    say(magic == b"EMUCORE\0" and fmt == 1 and hsize == 512, f"{chip}: selftest.core header: magic, format, size")
    say(target.split(b"\0")[0].decode() == chip, f"{chip}: selftest.core names its chip")
    say(sdk_version == (major << 16) | minor, f"{chip}: selftest.core records SDK {major}.{minor}")
    fca, fcs, fda, fds, fbs, falign, nrel, xcrc = struct.unpack_from("<8I", data, 148)
    say(base == c["window"] and image_size <= mem_size and len(data) == 512 + image_size + fcs + fds + 4 * nrel,
        f"{chip}: selftest.core is linked at the chip's window, its parts' sizes = file")
    say(c["window"] <= entry < c["window"] + mem_size, f"{chip}: selftest.core entry in the code")
    say(zlib.crc32(data[512:512 + image_size]) & 0xFFFFFFFF == crc and
        zlib.crc32(data[512 + image_size:]) & 0xFFFFFFFF == xcrc, f"{chip}: selftest.core CRC-32s (image {crc:08x}: the same on every computer)")
    # the fast sections (the selftest has some of each): placeholders aligned,
    # every relocation record inside its group, kinds the chip can have
    say(fcs > 0 and fds > 0 and fbs > 0 and falign == c["fast_align"] and fca % falign == 0 and fda % falign == 0,
        f"{chip}: selftest.core fast code, data and bss, aligned placeholders")
    limits = [mem_size, fcs, fds + fbs]
    records = struct.unpack_from(f"<{nrel}I", data, 512 + image_size + fcs + fds)
    kinds = {0, 3} if chip == "esp32s3" else {0, 1, 2, 3}  # (Xtensa: no lui / auipc)
    bad = [r for r in records if (r >> 28) & 3 > 2 or (r >> 30) > 2 or (r & 0xFFFFFF) + 4 > limits[(r >> 28) & 3]
           or (r >> 24) & 15 not in kinds or ((r >> 28) & 3) == (r >> 30) == 0]
    say(nrel > 0 and not bad, f"{chip}: selftest.core relocation records ({nrel}) in range"
        + (f" (not: {[hex(r) for r in bad[:4]]})" if bad else ""))
    imports = [l.strip() for l in open(imports_txt) if l.strip()]
    say(len(imports) == count, f"{chip}: selftest.core import count ({count})")
    outside = sorted(set(imports) - abi_symbols(chip))
    say(not outside, f"{chip}: selftest.core imports only ABI symbols" + (f" (not: {outside})" if outside else ""))
    # the names in the image match imports.txt (through the data view)
    off = names - (base + c["data_alias"]) if not (base <= names < base + mem_size) else names - base
    ptrs = struct.unpack_from(f"<{count}I", data, 512 + off)

    def at(a):
        o = a - base if base <= a < base + mem_size else a - (base + c["data_alias"])
        return data[512 + o: data.index(b"\0", 512 + o)].decode()

    say([at(p) for p in ptrs] == imports, f"{chip}: selftest.core import names in the image")


def test_chip(chip, build):
    c = CHIPS[chip]
    r = run([sys.executable, os.path.join(SDK, "tools/abi.py"), "--cxx", c["cxx"], "--target", chip])
    say(r.returncode == 0, f"{chip}: abi.py ({(r.stdout + r.stderr).strip()})")

    out = os.path.join(build, chip, "exports.S")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    r = run([sys.executable, os.path.join(SDK, "tools/gen_exports.py"), "--target", chip, out,
             os.path.join(SDK, "abi/libc.abi"), os.path.join(SDK, "abi/emu.abi")])
    names = re.findall(r'^\.Lemu_sdk_name\d+: \.asciz "([^"]+)"', open(out).read(), re.M) if r.returncode == 0 else []
    say(r.returncode == 0 and names == sorted(set(names)) and set(names) == abi_symbols(chip),
        f"{chip}: export table ({len(names)} symbols, sorted, each once)")

    sb = os.path.join(build, chip, "selftest")
    rc, log = cmake_core(os.path.join(SDK, "test/selftest"), sb, chip,
                         [f"-DEMU_SDK_ESPP_DIR={ESPP}"] if ESPP else [])
    if say(rc == 0, f"{chip}: selftest core builds") :
        check_core_file(os.path.join(sb, "selftest.core"), chip, os.path.join(sb, "selftest.imports.txt"))
    else:
        print(log[-3000:])

    # the same sources in another folder, built in another one: the same file
    # (a save state that is a core's memory loads only in the core that wrote it)
    copy = os.path.join(build, chip, "a-copy-of-the-sdk-in-a-folder-with-a-longer-name")
    shutil.rmtree(copy, ignore_errors=True)
    shutil.copytree(SDK, copy, ignore=lambda folder, names: [
        n for n in names if n in (".git", "__pycache__")
        or os.path.realpath(os.path.join(folder, n)) == os.path.realpath(build)])
    cb = os.path.join(build, chip, "selftest-of-the-copy")
    rc2, log = cmake_core(os.path.join(copy, "test/selftest"), cb, chip,
                          [f"-DEMU_SDK_ESPP_DIR={ESPP}"] if ESPP else [], copy)
    if say(rc2 == 0, f"{chip}: selftest core builds from a copy of the SDK"):
        if rc == 0:
            one, two = (open(os.path.join(d, "selftest.core"), "rb").read() for d in (sb, cb))
            say(one == two, f"{chip}: selftest.core is the same file from both folders")
    else:
        print(log[-3000:])

    rc, log = cmake_core(os.path.join(SDK, "test/bad"), os.path.join(build, chip, "bad-names_folder"), chip,
                         ["-DBAD_CASE=names_folder"])
    if not say(rc == 0 and "names folders of this machine" in log and os.path.join(SDK, "test/bad") in log,
               f"{chip}: a core with a folder of this machine in it builds, with a warning"):
        print(log[-3000:])

    for case, expect in (("firmware_only", r"neither the firmware exports.*\n\s+esp_restart"),
                         ("tls", r"thread-local")):
        bb = os.path.join(build, chip, "bad-" + case)
        rc, log = cmake_core(os.path.join(SDK, "test/bad"), bb, chip, [f"-DBAD_CASE={case}"])
        ok = rc != 0 and re.search(expect, log, re.S) is not None
        if not say(ok, f"{chip}: a core with {case.replace('_', ' ')} is refused, saying why"):
            print(log[-3000:])


def test_host(build):
    """The parts of the firmware side that are plain C++"""
    cxx = shutil.which(os.environ.get("CXX", "c++"))
    # (without the command line tools a Mac's c++ only offers to install them)
    if cxx and sys.platform == "darwin" and run(["/usr/bin/xcode-select", "-p"]).returncode != 0:
        cxx = None
    if not cxx:
        print("--    core_types: skipped, no C++ compiler for this machine", flush=True)
        return
    os.makedirs(build, exist_ok=True)
    out = os.path.join(build, "core_types_test")
    r = run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-I", os.path.join(SDK, "include"),
             os.path.join(SDK, "host/core_types.cpp"), os.path.join(SDK, "test/core_types/core_types_test.cpp"), "-o", out])
    if say(r.returncode == 0, "core_types: the test builds"):
        r = run([out])
        if not say(r.returncode == 0, "core_types: cores.csv says what plays which file"):
            print(r.stdout + r.stderr)
    else:
        print(r.stderr[-3000:])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--chip", action="append", choices=sorted(CHIPS))
    ap.add_argument("--build", help="build folder (default: a temporary one)")
    ap.add_argument("--espp", help="espp's components/ (or a project's managed_components/): the selftest "
                    "builds espp's Task, Timer and Logger in")
    a = ap.parse_args()
    global ESPP
    ESPP = os.path.abspath(a.espp) if a.espp else None
    chips = a.chip or [c for c in CHIPS if shutil.which(CHIPS[c]["cxx"])]
    if not chips:
        sys.exit("run_tests: no chip's compiler on the PATH (source ESP-IDF's export.sh)")
    build = os.path.abspath(a.build or tempfile.mkdtemp(prefix="emu-sdk-tests-"))
    for chip in chips:
        if not shutil.which(CHIPS[chip]["cxx"]):
            say(False, f"{chip}: {CHIPS[chip]['cxx']} is not on the PATH")
            continue
        test_chip(chip, build)
    test_host(build)
    print(f"run_tests: {len(FAILURES)} failed ({', '.join(chips)}; build in {build})")
    sys.exit(1 if FAILURES else 0)


if __name__ == "__main__":
    main()
