"""Turns third_party/certs/cacert.pem into apps/build/cacerts.h: the trusted
root certificates as one C string, built into programs that use HTTPS
(Edition 8 V4). Comments and blank lines are left out; the certificates
themselves are kept exactly.

Usage: python3 -I tools/mkcerts.py <cacert.pem> <output.h>"""
import sys

src, out = sys.argv[1], sys.argv[2]
keep, inside, count = [], False, 0
for line in open(src, encoding="utf-8"):
    line = line.rstrip("\r\n")
    if line == "-----BEGIN CERTIFICATE-----":
        inside = True
        count += 1
    if inside:
        keep.append(line)
    if line == "-----END CERTIFICATE-----":
        inside = False
with open(out, "w") as f:
    f.write("/* Made by tools/mkcerts.py from third_party/certs/cacert.pem (Mozilla's list,\n"
            "   via the curl project, MPL-2.0): %d trusted root certificates. Don't edit. */\n" % count)
    f.write("static const char ca_bundle[] =\n")
    for line in keep:
        f.write('    "%s\\n"\n' % line)
    f.write(";\n")
    f.write("#define CA_BUNDLE_COUNT %d\n" % count)
