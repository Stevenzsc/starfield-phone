"""Which star every planet and moon belongs to -> plugin/src/stars.inc (form ID, star ID), to tell whether two places are
in the same star system. PNDT GNAM (12 bytes) begins with the star's ID; a star system's location (LCTN with the keyword
LocTypeStarSystem 0000149F) has it in XNAM.

    py -I tools/make_star_table.py <Starfield folder>/Data/Starfield.esm plugin/src/stars.inc
"""

import struct
import sys
import zlib


def records(data):
    o = 0
    while o < len(data):
        kind, size = data[o:o + 4], struct.unpack_from("<I", data, o + 4)[0]
        if kind == b"GRUP":
            yield from records(data[o + 24:o + size])
            o += size
            continue
        flags, form = struct.unpack_from("<II", data, o + 8)
        body = data[o + 24:o + 24 + size]
        o += 24 + size
        if flags & 0x40000:
            body = zlib.decompress(body[4:])
        fields, p, big = [], 0, 0
        while p < len(body):
            name, n = body[p:p + 4], struct.unpack_from("<H", body, p + 4)[0]
            p += 6
            if name == b"XXXX":
                big = struct.unpack_from("<I", body, p)[0]
                p += n
                continue
            n, big = big or n, 0
            fields.append((name, body[p:p + n]))
            p += n
        yield kind, form, fields


def main():
    table = {}
    with open(sys.argv[1], "rb") as f:
        f.seek(24 + struct.unpack_from("<I", f.read(24), 4)[0])
        while len(head := f.read(24)) == 24:
            size = struct.unpack_from("<I", head, 4)[0]
            if head[8:12] not in (b"PNDT", b"LCTN"):
                f.seek(size - 24, 1)
                continue
            for kind, form, fields in records(f.read(size - 24)):
                if kind == b"PNDT":
                    star = next((v[:4] for n, v in fields if n == b"GNAM" and len(v) == 12), None)
                else:
                    system = any(n == b"KWDA" and 0x149F in struct.unpack(f"<{len(v) // 4}I", v) for n, v in fields)
                    star = next((v for n, v in fields if n == b"XNAM"), None) if system else None
                if star:
                    table[form] = struct.unpack("<I", star)[0]
    with open(sys.argv[2], "w", encoding="ascii", newline="\r\n") as out:
        out.write("// made by tools/make_star_table.py: { planet, moon or star system location, star }, sorted\n")
        rows = [f"{{ 0x{form:X}, 0x{star:X} }}," for form, star in sorted(table.items())]
        for i in range(0, len(rows), 6):
            out.write("\t\t" + " ".join(rows[i:i + 6]) + "\n")
    print(len(table), "places,", len(set(table.values())), "stars")


if __name__ == "__main__":
    main()
