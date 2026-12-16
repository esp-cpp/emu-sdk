#!/usr/bin/env python3
"""The core files a firmware ships, as symbols for its link (cmake/emu_host.cmake
emu_sdk_ship_cores).

    core_symbols.py OUT.ld CORE_FILE...

For each <name>.core (include/emu/core_file.h), OUT.ld defines two absolute
symbols:
- emu_sdk_core_size_<name>: the file's size, e.g. for the firmware to tell a
  host which files it needs on the card;
- emu_sdk_core_crc_<name>: the CRC-32 of its image. Nothing has to use it: it
  makes the firmware's ELF (and its SHA-256, which names the build) change
  whenever a core it ships does.
Writes OUT.ld only when that changes (a relink otherwise).
"""
import os
import struct
import sys


def main():
    out, files = sys.argv[1], sys.argv[2:]
    lines = ["/* the core files this firmware ships (emu-sdk tools/core_symbols.py) */"]
    for path in files:
        head = open(path, "rb").read(148)
        if len(head) < 148 or head[:8] != b"EMUCORE\0":
            sys.exit(f"core_symbols: {path} is not a core file")
        name = head[32:48].split(b"\0")[0].decode()
        (crc,) = struct.unpack_from("<I", head, 80)  # image_crc32
        lines.append(f"emu_sdk_core_size_{name} = {os.path.getsize(path)};")
        lines.append(f"emu_sdk_core_crc_{name} = 0x{crc:08x};")
    text = "\n".join(lines) + "\n"
    if not os.path.exists(out) or open(out).read() != text:
        open(out, "w").write(text)


if __name__ == "__main__":
    main()
