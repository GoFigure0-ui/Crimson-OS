#!/usr/bin/env python3
"""mkkey.py — the Crimson OS public key (keys/crimson-signing.pub, hex) as a
C header for the kernel (Ed8 V7): programs signed with the matching secret
key are the ones Crimson OS vouches for.
Usage: python3 -I tools/mkkey.py <public-key-file> <out.h>"""
import sys
src, out = sys.argv[1], sys.argv[2]
key = bytes.fromhex(open(src).read().split()[0])
assert len(key) == 32, "the public key is 32 bytes (64 hex digits)"
body = ", ".join("0x%02x" % b for b in key)
open(out, "w").write("/* Made by tools/mkkey.py from %s: don't edit. */\n"
                     "static const uint8_t crimson_key[32] = { %s };\n" % (src, body))
print("crimson_key.h:", key.hex())
