"""Carry the "amended" blocks of a Starfield .af over to another .af.

Amended blocks animate NiNodes that are not in the skeleton rig (vanilla 1st-person dataslate idle: 4 of them). The
Animation IO DLL from the addon's rewrite branch (Aug 2026) reads them but does not write them back, and an animation
saved without them makes the held object vanish in game. Layout per CALUMI.Animation (dev branch, SFBGS_Animation.cpp):
  0x24 flags[4], 0x28 version u16, 0x2A bone count, 0x2C frame count, 0x2E index atlas count, 0x30 amended block count,
  0x32 preamble size, 0x34 3 floats; then the preamble (if any), amended name hashes (u32, aligned 4), align 4, the
  index atlas (1 byte per entry), the blocks of the odd atlas sections, then the amended blocks.
A block: 6 counters (1 or 2 bytes), key frame numbers (1 or 2 bytes) for rotation / translation / scalar / priority,
then rotation entries (3 bytes), rotation prefixes (4), translation entries (3), translation prefixes (8, align 2),
scalars (2, align 2), priorities (1). Alignment is absolute (from the file start).
"""
import struct


def _align(p, a):
    return p + (-p) % a


def _flags(data):
    f = data[0x24:0x28]
    # HeaderFlags bit fields are not documented here; only the all-zero case (1-byte counters and keys) is supported
    if any(f):
        raise SystemExit(f"af: header flags {f.hex()} not supported (expected 00000000)")
    return 1, 1


def _read_block(data, p, c, k):
    counts = []
    for _ in range(6):
        p = _align(p, c)
        counts.append(int.from_bytes(data[p:p + c], "little"))
        p += c
    rot, rotp, tra, trap, sca, pri = counts
    fields = {"counts": counts, "keys": []}
    for n in (rot, tra, sca, pri):
        ks = []
        for _ in range(n):
            p = _align(p, k)
            ks.append(data[p:p + k])
            p += k
        fields["keys"].append(ks)
    entries = []
    for n, size, al in ((rot, 3, 1), (rotp, 4, 1), (tra, 3, 1), (trap, 8, 2), (sca, 2, 2), (pri, 1, 1)):
        es = []
        for _ in range(n):
            p = _align(p, al)
            es.append(data[p:p + size])
            p += size
        entries.append((es, al))
    fields["entries"] = entries
    return fields, p


def _write_block(out, b, c, k):
    def put(raw, al):
        while len(out) % al:
            out.append(0)
        out.extend(raw)

    for n in b["counts"]:
        put(n.to_bytes(c, "little"), c)
    for ks in b["keys"]:
        for x in ks:
            put(x, k)
    for es, al in b["entries"]:
        for x in es:
            put(x, al)


def read_amended(data):
    """-> (hashes, blocks) of an .af's amended section."""
    c, k = _flags(data)
    atlas_n, amended, preamble = struct.unpack_from("<HHH", data, 0x2E)
    if preamble:
        raise SystemExit("af: files with a preamble are not supported")
    p = 0x40
    hashes = []
    for _ in range(amended):
        p = _align(p, 4)
        hashes.append(data[p:p + 4])
        p += 4
    p = _align(p, 4)
    atlas = list(data[p:p + atlas_n])
    p += atlas_n
    for j, n in enumerate(atlas):
        if j % 2:
            for _ in range(n):
                _, p = _read_block(data, p, c, k)
    blocks = []
    for _ in range(amended):
        b, p = _read_block(data, p, c, k)
        blocks.append(b)
    if p != len(data):
        raise SystemExit(f"af: parsed {p} of {len(data)} bytes; layout not understood")
    return hashes, blocks


def block_spans(data):
    """[(start, end)] of the main (atlas) blocks, in file order."""
    c, k = _flags(data)
    atlas_n, amended, preamble = struct.unpack_from("<HHH", data, 0x2E)
    if preamble:
        raise SystemExit("af: files with a preamble are not supported")
    p = _align(0x40 + 4 * amended, 4)
    atlas = list(data[p:p + atlas_n])
    p += atlas_n
    spans = []
    for j, n in enumerate(atlas):
        if j % 2:
            for _ in range(n):
                s = p
                _, p = _read_block(data, p, c, k)
                spans.append((s, p))
    return spans


def transplant(vanilla, plain, posed):
    """Vanilla bytes with the blocks that differ between plain (the DLL's unchanged re-export of vanilla) and posed (the
    DLL's export with our changes) taken from posed. Keeps everything the DLL rewrites (bone count, extra empty blocks,
    amended blocks, re-quantized keys) exactly as in vanilla. -> (bytes, changed block indices)"""
    vs, ps, qs = block_spans(vanilla), block_spans(plain), block_spans(posed)
    if len(ps) != len(qs) or len(ps) < len(vs):
        raise SystemExit("af: block lists do not line up")
    changed = [i for i in range(len(ps)) if plain[ps[i][0]:ps[i][1]] != posed[qs[i][0]:qs[i][1]]]
    out = bytearray(vanilla)
    for i in sorted(changed, reverse=True):  # back to front: earlier offsets stay valid
        if i >= len(vs):
            raise SystemExit(f"af: changed block {i} is not in the vanilla file")
        new = bytearray(posed[qs[i][0]:qs[i][1]])
        old = vanilla[vs[i][0]:vs[i][1]]
        if len(new) != len(old):
            raise SystemExit(f"af: block {i} changed size ({len(old)} -> {len(new)}); alignment would shift")
        # The DLL writes bone priority 0 where vanilla has 1 (the priority entries are the block's last bytes, 1 each).
        # Priority 0 = the clip does not drive the bone: the arm fell to its rest pose, out of view, with the phone.
        n_pri = struct.unpack_from("<B", old, 5)[0]  # 6th counter (1-byte counters, checked by _flags)
        if n_pri:
            new[-n_pri:] = old[-n_pri:]
        out[vs[i][0]:vs[i][1]] = new
    return bytes(out), changed


def add_amended(data, hashes, blocks):
    """Return data (an .af without amended blocks) with the given amended hashes and blocks added."""
    c, k = _flags(data)
    atlas_n, amended, preamble = struct.unpack_from("<HHH", data, 0x2E)
    if amended or preamble:
        raise SystemExit("af: target already has amended blocks or a preamble")
    # the target must parse to its end, so the appended blocks land where the reader expects them
    read_amended(data)
    out = bytearray(data[:0x40]) + b"".join(hashes) + bytearray(data[0x40:])  # 4-byte hashes keep later alignment
    struct.pack_into("<H", out, 0x30, len(hashes))
    for b in blocks:
        _write_block(out, b, c, k)
    return bytes(out)
