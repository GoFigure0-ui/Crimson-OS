"""make.py — (Ed10 V1) makes the test pages' generated files: green.png,
green.webp (a hand-written lossless WebP, so no tools are needed) and
many.html (5,000 rules and 2,000 elements, for timing styles).
Run with: python3 -I tests/web/make.py"""
import os, struct, zlib
here = os.path.dirname(os.path.abspath(__file__))
W = H = 120
G = (0x00, 0x88, 0x00)

def png():
    raw = b''.join(b'\0' + bytes(G) * W for _ in range(H))
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', W, H, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))

def webp():
    # VP8L: bits are written least significant first.
    bits = []
    def put(v, n): bits.extend((v >> i) & 1 for i in range(n))
    put(W - 1, 14); put(H - 1, 14); put(0, 1); put(0, 3)   # size, no alpha used, version 0
    put(0, 1)                                              # no transforms
    put(0, 1); put(0, 1)                                   # no colour cache, no meta prefix codes
    def one_symbol(sym):                                   # a "simple" prefix code with one symbol: costs 0 bits a pixel
        put(1, 1); put(0, 1)
        if sym < 2: put(0, 1); put(sym, 1)
        else: put(1, 1); put(sym, 8)
    one_symbol(G[1]); one_symbol(G[0]); one_symbol(G[2]); one_symbol(255); one_symbol(0)   # green, red, blue, alpha, distance
    while len(bits) % 8: bits.append(0)
    data = b'\x2f' + bytes(sum(bits[i + k] << k for k in range(8)) for i in range(0, len(bits), 8))
    chunk = b'VP8L' + struct.pack('<I', len(data)) + data + (b'\0' if len(data) % 2 else b'')
    return b'RIFF' + struct.pack('<I', 4 + len(chunk)) + b'WEBP' + chunk

def many():
    rules, body = [], []
    for i in range(5000):
        k = i % 5
        sel = ['.c%d' % i, '.box .c%d' % i, 'div.c%d > span' % i, '#e%d' % (i % 2000), 'section .c%d p' % i][k]
        rules.append('%s { color: #%06x; padding: %dpx; }' % (sel, (i * 2654435761) & 0xffffff, i % 7))
    for i in range(2000):
        body.append('<div class="box c%d" id="e%d"><span>item %d</span></div>' % (i, i, i))
    return ('<!doctype html>\n<html><head><meta charset="utf-8"><title>Many rules</title>\n'
            '<link rel="stylesheet" href="test.css">\n<style>\n' + '\n'.join(rules) + '\n</style></head>\n<body>\n'
            '<h1>Many rules</h1>\n<p class="how">5,000 rules and 2,000 elements: see the Styles time in about:page.</p>\n'
            + '\n'.join(body) + '\n</body></html>\n')

for name, data in (('green.png', png()), ('green.webp', webp()), ('many.html', many().encode())):
    with open(os.path.join(here, name), 'wb') as f: f.write(data)
    print(name, len(data), 'bytes')
