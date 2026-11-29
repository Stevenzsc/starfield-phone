# Make the SolNet sample picture (the Settled News banner) without any image library.
#   py -I tools/make_web_assets.py <out dir>     (writes solnet_news.png; ship it in Data\SFSE\Plugins\PhoneTest\web)
import math, random, struct, sys, zlib, os

W, H = 640, 200


def png(path, w, h, rows):
    raw = b''.join(b'\0' + bytes(r) for r in rows)
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    data = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    data += chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b'')
    open(path, 'wb').write(data)


def mix(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


random.seed(2330)
stars = {(random.randrange(W), random.randrange(H)): random.random() for _ in range(260)}
stripes = [(214, 66, 44), (234, 139, 44), (243, 198, 62), (48, 128, 194)]
cx, cy, r = 470, 430, 330  # planet: a big disc rising from the bottom right
rows = []
for y in range(H):
    row = []
    for x in range(W):
        c = mix((8, 11, 18), (24, 34, 52), y / (H - 1))
        if (x, y) in stars:
            c = mix(c, (236, 236, 230), 0.35 + 0.65 * stars[(x, y)])
        d = math.hypot(x - cx, y - cy)
        if d < r:
            # lit from the upper left, with a soft atmosphere rim
            lx, ly = (x - cx) / r, (y - cy) / r
            light = max(0.0, -0.6 * lx - 0.8 * ly)
            band = 0.06 * math.sin((y + 0.3 * x) / 9.0)
            c = mix((22, 30, 40), (150, 120, 90), min(1.0, light * 0.9 + band))
        elif d < r + 10:
            c = mix(c, (48, 128, 194), (1 - (d - r) / 10) * 0.6)
        for i, s in enumerate(stripes):  # the four-colour badge
            if 24 + i * 12 <= x < 32 + i * 12 and 150 <= y < 182:
                c = s
        row += c
    rows.append(row)
out = sys.argv[1] if len(sys.argv) > 1 else '.'
os.makedirs(out, exist_ok=True)
png(os.path.join(out, 'solnet_news.png'), W, H, rows)
print('wrote', os.path.join(out, 'solnet_news.png'))
