"""Bakes the dice dealer's expressions (tools/art/dice_dealer_sheet.png, the user's own art: 2 rows of 4 pictures,
waist up) into plugin/src/apps/dice_dealer.h.

The sheet is large pixel-style art on a transparent background without an exact pixel grid. Each picture is cut out
(rows by empty pixel rows, pictures by empty columns), box-filtered down to a real pixel-art size (--height rows for
the tallest), cut to opaque / transparent, stripped of the effect marks around her (only the biggest blob is kept),
and placed on one canvas with the heads and the bottoms lined up. One palette for all (k-means, index 0 =
transparent), run-length encoded, so the phone needs no image decoder.

    py -I tools/make_dice_dealer.py [--height 76] [--colors 48] [--preview out.png]

No third-party modules: a minimal PNG reader / writer for 8-bit RGBA, non-interlaced files.
"""

import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "art", "dice_dealer_sheet.png")
OUT = os.path.join(HERE, "..", "plugin", "src", "apps", "dice_dealer.h")
EXPRESSIONS = 8
# the sheet's order, left to right, top row first; apps/dice.cpp names them the same way
NAMES = ["welcome", "wink", "think", "cheer", "annoyed", "surprised", "beckon", "sad"]


def read_png(path):
    with open(path, "rb") as f:
        data = f.read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", path
    pos, idat, w, h, ctype = 8, b"", 0, 0, 6
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, inter = struct.unpack(">IIBBBBB", body)
            assert depth == 8 and ctype in (2, 6) and inter == 0, (path, depth, ctype, inter)
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
    bpp = 4 if ctype == 6 else 3
    raw = zlib.decompress(idat)
    stride = w * bpp
    out = bytearray(w * h * 4)
    prev = bytearray(stride)
    for y in range(h):
        ft = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if ft == 1:
                line[x] = (line[x] + a) & 255
            elif ft == 2:
                line[x] = (line[x] + b) & 255
            elif ft == 3:
                line[x] = (line[x] + (a + b) // 2) & 255
            elif ft == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        for x in range(w):
            o = (y * w + x) * 4
            out[o:o + 3] = line[x * bpp:x * bpp + 3]
            out[o + 3] = line[x * bpp + 3] if bpp == 4 else 255
        prev = line
    return w, h, out


def write_png(path, w, h, rgba):
    raw = b"".join(b"\0" + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def kmeans(colors, k, rounds=12):
    """colors: list of (r, g, b) -> palette list"""
    uniq = sorted(set(colors))
    if len(uniq) <= k:
        return uniq
    # seed: spread over the brightness order
    by_lum = sorted(uniq, key=lambda c: c[0] * 3 + c[1] * 6 + c[2])
    centres = [by_lum[int(i * (len(by_lum) - 1) / (k - 1))] for i in range(k)]
    for _ in range(rounds):
        sums = [[0, 0, 0, 0] for _ in centres]
        for c in colors:
            best = min(range(len(centres)), key=lambda i: (c[0] - centres[i][0]) ** 2 + (c[1] - centres[i][1]) ** 2 + (c[2] - centres[i][2]) ** 2)
            s = sums[best]
            s[0] += c[0]
            s[1] += c[1]
            s[2] += c[2]
            s[3] += 1
        centres = [(s[0] // s[3], s[1] // s[3], s[2] // s[3]) if s[3] else centres[i] for i, s in enumerate(sums)]
    return centres


def components(mask, w, h):
    """4-connected components of a boolean grid -> list of index lists"""
    seen = [False] * (w * h)
    out = []
    for i in range(w * h):
        if not mask[i] or seen[i]:
            continue
        stack, comp = [i], []
        seen[i] = True
        while stack:
            j = stack.pop()
            comp.append(j)
            x = j % w
            for n in (j - 1 if x else -1, j + 1 if x + 1 < w else -1, j - w, j + w):
                if 0 <= n < w * h and mask[n] and not seen[n]:
                    seen[n] = True
                    stack.append(n)
        out.append(comp)
    return out


def boxes_of(w, h, px):
    """the sheet's pictures: rows split by empty pixel rows, pictures by empty columns (small specks dropped)"""
    def opaque(x, y):
        return px[(y * w + x) * 4 + 3] >= 128

    rows = [any(opaque(x, y) for x in range(0, w, 3)) for y in range(h)]
    bands, y = [], 0
    while y < h:
        if rows[y]:
            y0 = y
            while y < h and rows[y]:
                y += 1
            if y - y0 > 20:
                bands.append((y0, y))
        y += 1
    out = []
    for by0, by1 in bands:
        cols = [sum(opaque(x, yy) for yy in range(by0, by1, 3)) for x in range(w)]
        segs, x = [], 0
        while x < w:
            if cols[x]:
                x0, mass = x, 0
                while x < w and cols[x]:
                    mass += cols[x]
                    x += 1
                segs.append((x0, x, mass))
            x += 1
        big = max(m for _, _, m in segs)
        out += [(x0, by0, x1, by1) for x0, x1, m in segs if m > big * 0.15]
    return out


def rle_of(idx):
    rle, i = [], 0
    while i < len(idx):
        j = i
        while j < len(idx) and idx[j] == idx[i] and j - i < 255:
            j += 1
        rle += [j - i, idx[i]]
        i = j
    return rle


def main():
    args = sys.argv[1:]
    height = int(args[args.index("--height") + 1]) if "--height" in args else 76
    ncol = int(args[args.index("--colors") + 1]) if "--colors" in args else 48
    preview = args[args.index("--preview") + 1] if "--preview" in args else None
    w, h, px = read_png(SRC)
    boxes = boxes_of(w, h, px)
    assert len(boxes) == EXPRESSIONS, (len(boxes), boxes)
    k = max(b[3] - b[1] for b in boxes) / height
    pics = []  # (tw, th, cells, head centre x)
    for bx0, by0, bx1, by1 in boxes:
        tw, th = max(1, round((bx1 - bx0) / k)), max(1, round((by1 - by0) / k))
        cells = []
        for ty in range(th):
            for tx in range(tw):
                sx0, sx1 = bx0 + int(tx * k), bx0 + max(int(tx * k) + 1, int((tx + 1) * k))
                sy0, sy1 = by0 + int(ty * k), by0 + max(int(ty * k) + 1, int((ty + 1) * k))
                r = g = b = n = total = 0
                for sy in range(sy0, min(sy1, by1)):
                    for sx in range(sx0, min(sx1, bx1)):
                        o = (sy * w + sx) * 4
                        total += 1
                        if px[o + 3] >= 128:
                            r += px[o]
                            g += px[o + 1]
                            b += px[o + 2]
                            n += 1
                cells.append((r // n, g // n, b // n) if n and n * 2 >= total else None)
        # keep the figure, drop the effect marks around her (sparks, "!!")
        comps = components([c is not None for c in cells], tw, th)
        keep = set(max(comps, key=len))
        cells = [c if i in keep else None for i, c in enumerate(cells)]
        xs = [i % tw for i, c in enumerate(cells) if c and i // tw < th // 4]
        pics.append((tw, th, cells, round(sum(xs) / len(xs)) if xs else tw // 2))
    left = max(a for _, _, _, a in pics)
    right = max(tw - a for tw, _, _, a in pics)
    kw, kh = left + right, max(th for _, th, _, _ in pics)
    palette = kmeans([c for _, _, cells, _ in pics for c in cells if c], ncol)

    def nearest(c):
        return 1 + min(range(len(palette)), key=lambda i: (c[0] - palette[i][0]) ** 2 + (c[1] - palette[i][1]) ** 2 + (c[2] - palette[i][2]) ** 2)

    grids = []
    for tw, th, cells, a in pics:
        grid = [0] * (kw * kh)
        ox, oy = left - a, kh - th  # heads and bottoms line up
        for i, c in enumerate(cells):
            if c:
                grid[(oy + i // tw) * kw + ox + i % tw] = nearest(c)
        grids.append(grid)
    streams = [rle_of(g) for g in grids]
    pal = [(0, 0, 0)] + list(palette)
    with open(OUT, "w", newline="\n") as f:
        f.write("// Generated by tools/make_dice_dealer.py from tools/art/dice_dealer_sheet.png (the user's own art). Do not edit.\n")
        f.write("// Pixels: run-length pairs (count, palette index), rows left to right, top to bottom; index 0 = "
                "transparent.\n#pragma once\n\n#include <cstdint>\n\nnamespace DiceArt\n{\n")
        f.write(f"\tinline constexpr int kW = {kw}, kH = {kh};\n")
        f.write(f"\tinline constexpr int kHeadX = {left};  // the middle of her head, the same in every expression\n")
        f.write(f"\tinline constexpr int kExpressions = {len(streams)};  // " + ", ".join(NAMES) + "\n")
        f.write("\tinline constexpr std::uint8_t kPalette[][3] = {\n")
        for i in range(0, len(pal), 8):
            f.write("\t\t" + " ".join("{ %d, %d, %d }," % c for c in pal[i:i + 8]) + "\n")
        f.write("\t};\n")
        for n, rle in enumerate(streams):
            f.write(f"\tinline constexpr std::uint8_t kRle{n}[] = {{\n")
            for i in range(0, len(rle), 24):
                f.write("\t\t" + ",".join(str(v) for v in rle[i:i + 24]) + ",\n")
            f.write("\t};\n")
        f.write("\tinline constexpr const std::uint8_t* kRle[] = { " + ", ".join(f"kRle{n}" for n in range(len(streams))) + " };\n")
        f.write("\tinline constexpr unsigned kRleSize[] = { " + ", ".join(f"sizeof(kRle{n})" for n in range(len(streams))) + " };\n")
        f.write("}\n")
    if preview:
        s, cols = 4, 4
        cw = kw * s + 8
        rows = (len(grids) + cols - 1) // cols
        out = bytearray(cw * cols * kh * s * rows * 4)
        for n, idx in enumerate(grids):
            gx, gy = (n % cols) * cw, (n // cols) * kh * s
            for y in range(kh * s):
                for x in range(kw * s):
                    c = idx[(y // s) * kw + x // s]
                    o = ((gy + y) * cw * cols + gx + x) * 4
                    out[o:o + 4] = bytes(pal[c]) + b"\xff" if c else b"\xf0\xf0\xf0\xff"
        write_png(preview, cw * cols, kh * s * rows, out)
    print(f"{len(grids)} expressions {kw}x{kh}; {len(palette)} colours; rle bytes {[len(r) for r in streams]}")


if __name__ == "__main__":
    main()
