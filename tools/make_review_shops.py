# Where each shop of the StarSpot reviews app is, from Starfield.esm: the merchants' placed references, the cells they
# stand in, the vendor chest (credits) and the location of the shop's cell. The app recognises the shop the player
# is in from these (plugin/src/shops.cpp).
#
#   py -I tools/make_review_shops.py <Starfield.esm> <reviews folder with the shops' S lines> <out.tsv>
#
# Only shops that have an S line in some *.tsv of the reviews folder are written (excluded shops have none).
# Output lines (tab separated), see defaults/reviews/README.txt:
#   M  key  merchant refs  cells  chest ref  location
# Every ID is a Starfield.esm form ID (8 hex digits); lists are comma separated, "-" = none.
#
# Starfield.esm records used:
#   FACT  VENC = vendor chest reference (first u32)
#   NPC_  SNAM = faction membership (u32 faction, rank)
#   ACHR  NAME = base NPC; the cell is the label of the enclosing cell-children GRUP (type 6)
#   CELL  XLCN = location (the phone walks its parents in game to find the settlement)
import glob, os, struct, sys, zlib

esm, folder, out = sys.argv[1], sys.argv[2], sys.argv[3]
d = open(esm, 'rb').read()
# a second faction of the same shop: its merchants count for the first
ALIAS = {0x002066E6: 0x002066E9}


def subs(b):
    i, big = 0, None
    while i + 6 <= len(b):
        t = b[i:i + 4]
        sz = struct.unpack_from('<H', b, i + 4)[0]
        i += 6
        if t == b'XXXX':
            big = struct.unpack_from('<I', b, i)[0]
            i += sz
            continue
        if big is not None:
            sz, big = big, None
        yield t, b[i:i + sz]
        i += sz


venc, members, achr, cell_loc = {}, {}, {}, {}


def walk(off, end, cell):
    while off < end:
        t = d[off:off + 4]
        sz = struct.unpack_from('<I', d, off + 4)[0]
        if t == b'GRUP':
            label, gtype = struct.unpack_from('<Ii', d, off + 8)
            walk(off + 24, off + sz, label if gtype == 6 else cell)
            off += sz
            continue
        flags, fid = struct.unpack_from('<II', d, off + 8)
        if t in (b'FACT', b'NPC_', b'ACHR', b'CELL'):
            body = d[off + 24:off + 24 + sz]
            if flags & 0x40000:
                body = zlib.decompress(body[4:])
            for st, v in subs(body):
                if t == b'FACT' and st == b'VENC' and len(v) >= 4:
                    venc[fid] = struct.unpack_from('<I', v)[0]
                elif t == b'NPC_' and st == b'SNAM' and len(v) >= 4:
                    members.setdefault(struct.unpack_from('<I', v)[0], set()).add(fid)
                elif t == b'ACHR' and st == b'NAME':
                    achr[fid] = (struct.unpack_from('<I', v)[0], cell)
                elif t == b'CELL' and st == b'XLCN':
                    cell_loc[fid] = struct.unpack_from('<I', v)[0]
        off += 24 + sz


walk(0, len(d), 0)


keys = []
for f in sorted(glob.glob(os.path.join(folder, '*.tsv'))):
    for line in open(f, encoding='utf-8'):
        p = line.rstrip('\n').split('\t')
        if p[0] == 'S' and len(p) > 1 and p[1] not in keys:
            keys.append(p[1])

rows = []
for key in keys:
    try:
        fact = int(key, 16)
    except ValueError:
        continue  # not a Starfield.esm faction
    facts = [fact] + [a for a, b in ALIAS.items() if b == fact]
    npcs = set().union(*(members.get(x, set()) for x in facts))
    refs = sorted(r for r, (base, _) in achr.items() if base in npcs)
    cells = sorted({achr[r][1] for r in refs if achr[r][1]})
    locs = [cell_loc[c] for c in cells if cell_loc.get(c)]
    loc = max(set(locs), key=locs.count) if locs else 0
    hexes = lambda xs: ','.join('%08X' % x for x in xs) or '-'
    rows.append('\t'.join(['M', key, hexes(refs), hexes(cells), '%08X' % venc[fact] if venc.get(fact) else '-', '%08X' % loc if loc else '-']))
    if not refs:
        print('warning: no merchant references for', key)

head = '# StarSpot shop locations, made by tools/make_review_shops.py from Starfield.esm. M key refs cells chest location\n'
open(out, 'w', encoding='utf-8', newline='\n').write(head + '\n'.join(rows) + '\n')
print(len(rows), 'shops,', sum(1 for r in rows if r.split('\t')[2] != '-'), 'with merchants')
