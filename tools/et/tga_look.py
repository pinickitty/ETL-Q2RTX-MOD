"""Decode a TGA from a pk3 to PNG (colour and alpha side by side) and print its mean colour and alpha range.
usage: python -I tools/et/tga_look.py <pk3> <path in pk3> <out.png>"""
import sys, zipfile, struct, zlib

def tga(d):
    idlen, cmt, typ = d[0], d[1], d[2]
    w, h, bpp, desc = struct.unpack_from('<HHBB', d, 12)
    o = 18 + idlen
    n = bpp // 8
    px = bytearray()
    if typ in (2, 3):
        px = bytearray(d[o:o + w * h * n])
    elif typ in (10, 11):
        while len(px) < w * h * n:
            c = d[o]; o += 1
            k = (c & 127) + 1
            if c & 128:
                px += d[o:o + n] * k; o += n
            else:
                px += d[o:o + n * k]; o += n * k
    else:
        raise SystemExit('tga type %d not handled' % typ)
    rows = []
    for y in range(h):
        row = px[y * w * n:(y + 1) * w * n]
        out = bytearray()
        for x in range(w):
            p = row[x * n:(x + 1) * n]
            if n >= 3: out += bytes((p[2], p[1], p[0], p[3] if n == 4 else 255))
            else: out += bytes((p[0], p[0], p[0], 255))
        rows.append(bytes(out))
    if not (desc & 0x20): rows.reverse()
    return w, h, n, rows

def png(path, w, h, rows_rgb):
    raw = b''.join(b'\x00' + r for r in rows_rgb)
    def chunk(t, c): return struct.pack('>I', len(c)) + t + c + struct.pack('>I', zlib.crc32(t + c) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))

pk3, name, out = sys.argv[1:4]
w, h, n, rows = tga(zipfile.ZipFile(pk3).read(name))
step = max(1, w // 256)
sw, sh = w // step, h // step
rgb = []
tot = [0, 0, 0, 0]; amin, amax, cnt = 255, 0, 0
for y in range(0, sh * step, step):
    r = rows[y]
    line = bytearray(); al = bytearray()
    for x in range(0, sw * step, step):
        p = r[x * 4:x * 4 + 4]
        line += p[:3]; al += bytes((p[3], p[3], p[3]))
        for c in range(4): tot[c] += p[c]
        amin = min(amin, p[3]); amax = max(amax, p[3]); cnt += 1
    rgb.append(bytes(line + al))
png(out, sw * 2, sh, rgb)
print('%s: %dx%d %d bytes a pixel; mean colour %d %d %d, alpha mean %d (min %d max %d)' % (name, w, h, n, tot[0] // cnt, tot[1] // cnt, tot[2] // cnt, tot[3] // cnt, amin, amax))
