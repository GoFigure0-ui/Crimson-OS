#!/usr/bin/env python3
"""mkapps.py — bundles programs into one file for the CD (/boot/apps.bin),
which GRUB loads and process.c reads. Layout: "MYAP", a count, a table of
(32-byte name, offset, size), then the files.
Usage: python3 -I tools/mkapps.py <output> <program>..."""
import os, struct, sys

out, files = sys.argv[1], sys.argv[2:]
header = 8 + 40 * len(files)
table, blob = b"", b""
for f in files:
    name = os.path.splitext(os.path.basename(f))[0].encode()
    assert len(name) < 32, name
    data = open(f, "rb").read()
    table += struct.pack("<32sII", name, header + len(blob), len(data))
    blob += data + b"\0" * (-len(data) % 16)
open(out, "wb").write(struct.pack("<II", 0x5041594D, len(files)) + table + blob)
print("apps.bin:", ", ".join(os.path.basename(f) for f in files))
