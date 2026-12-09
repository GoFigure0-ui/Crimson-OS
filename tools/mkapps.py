#!/usr/bin/env python3
"""mkapps.py — bundles programs into one file for the CD (/boot/apps.bin),
which GRUB loads and process.c reads. Layout: "MYAP", a count, a table of
(32-byte name, offset, size), then the files. The name's last byte says
what kind of program it is: 1 = it opens a window (an "app" in the
sidebar), 0 = it works in a terminal.
Usage: python3 -I tools/mkapps.py <output> [--window name,name] <program>..."""
import os, struct, sys

out, files = sys.argv[1], sys.argv[2:]
windowed = set()
if files[:1] == ["--window"]:
    windowed = set(n for n in files[1].split(",") if n)
    files = files[2:]
header = 8 + 40 * len(files)
table, blob = b"", b""
for f in files:
    name = os.path.splitext(os.path.basename(f))[0].encode()
    assert len(name) < 32, name
    data = open(f, "rb").read()
    entry = name.ljust(31, b"\0") + bytes([1 if name.decode() in windowed else 0])
    table += struct.pack("<32sII", entry, header + len(blob), len(data))
    blob += data + b"\0" * (-len(data) % 16)
open(out, "wb").write(struct.pack("<II", 0x5041594D, len(files)) + table + blob)
print("apps.bin:", ", ".join(os.path.basename(f) for f in files))
