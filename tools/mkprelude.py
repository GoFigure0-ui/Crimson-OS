#!/usr/bin/env python3
"""mkprelude.py — apps/web/prelude.js as a C string (apps/build/js_prelude.h)
for the Browser's JavaScript (Ed8 V8).
Usage: python3 -I tools/mkprelude.py <prelude.js> <out.h>"""
import sys
src, out = sys.argv[1], sys.argv[2]
js = open(src, encoding="utf-8").read()
lines = []
for line in js.split("\n"):
    lines.append('"' + line.replace("\\", "\\\\").replace('"', '\\"') + '\\n"')
open(out, "w").write("/* Made by tools/mkprelude.py from %s: don't edit. */\nstatic const char js_prelude[] =\n%s;\n" % (src, "\n".join(lines)))
print("js_prelude.h: %d lines" % len(lines))
