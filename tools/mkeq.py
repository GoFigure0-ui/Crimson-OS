"""Works out the equalizer's filters for sound.c (Ed11 V1): run by `make`.

  python3 -I tools/mkeq.py apps/build/eq_table.h

Seven bands, 63 Hz to 16 kHz, each 2.5 times the last. For each, a "peaking" filter (Robert
Bristow-Johnson's well-known formulas) for every whole step from -12 to +12 dB, and a band-pass filter for
the level blocks. The numbers are whole ones, 2^28 = 1, so the kernel needs no fractions."""
import math, sys
RATE, ONE = 48000, 1 << 28
BANDS = [63, 160, 400, 1000, 2500, 6300, 16000]
Q = math.sqrt(2.5) / 1.5                          # as wide as the distance to the next band
def whole(b0, b1, b2, a0, a1, a2): return [round(x / a0 * ONE) for x in (b0, b1, b2, a1, a2)]
def peak(f, db):
    if not db: return [ONE, 0, 0, 0, 0]
    w, g = 2 * math.pi * f / RATE, 10 ** (db / 40)
    a, c = math.sin(w) / (2 * Q), math.cos(w)
    return whole(1 + a * g, -2 * c, 1 - a * g, 1 + a / g, -2 * c, 1 - a / g)
def band(f):
    w = 2 * math.pi * f / RATE
    a, c = math.sin(w) / (2 * Q), math.cos(w)
    return whole(a, 0, -a, 1 + a, -2 * c, 1 - a)
rows = lambda f: "{" + ",".join(map(str, f)) + "}"
out = ["/* Made by tools/mkeq.py: the equalizer's filters. */", "static const int32_t eq_peak[7][25][5] = {"]
for f in BANDS: out.append(" {" + ",\n  ".join(rows(peak(f, d)) for d in range(-12, 13)) + "},   /* %d Hz */" % f)
out += ["};", "static const int32_t eq_band[7][5] = {"] + [" " + rows(band(f)) + "," for f in BANDS] + ["};", ""]
open(sys.argv[1], "w").write("\n".join(out))
