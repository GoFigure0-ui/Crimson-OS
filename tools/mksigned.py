"""Writes apps/build/signed_apps.h: the SHA-256 fingerprint of every program,
for the kernel to check before it starts one (signing.c, Edition 7 V10).

Usage: python3 -I tools/mksigned.py <output.h> <program>..."""
import hashlib, os, sys

out, files = sys.argv[1], sys.argv[2:]
lines = ["/* Made by tools/mksigned.py when Crimson OS was built: don't edit. */",
         "static const struct { const char *name; uint8_t sha256[32]; } signed_apps[] = {"]
for f in sorted(files):
    digest = hashlib.sha256(open(f, "rb").read()).digest()
    name = os.path.splitext(os.path.basename(f))[0]   # (Ed9) the same name mkapps.py gives it
    lines.append('    { "%s", { %s } },' % (name, ", ".join("0x%02x" % b for b in digest)))
if not files:
    lines.append('    { "", { 0 } },')
lines.append("};")
open(out, "w").write("\n".join(lines) + "\n")
