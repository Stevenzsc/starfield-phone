# Which mission board each mission quest belongs to, from the quests' keywords (KWDA) in Starfield.esm.
#   py -I tools/make_mission_table.py <Starfield.esm> <out.tsv>
# Output lines: quest form ID (hex) \t board (uc fc ri cf con) \t type (bounty cargo ...); quests without a faction
# keyword are not listed (they belong to the general board).
import struct, sys, zlib

esm, out = sys.argv[1], sys.argv[2]
d = open(esm, 'rb').read()
BOARDS = {0x003303A3: 'uc', 0x0014E960: 'fc', 0x0013F73A: 'ri', 0x001B39B8: 'cf', 0x0013757A: 'con'}
TYPES = {0x001E2671: 'bounty', 0x001E2670: 'cargo', 0x001E266D: 'passenger', 0x001E266E: 'survey', 0x001E266C: 'survey',
         0x001E266F: 'supply', 0x001B1DD2: 'smuggle', 0x001A6C4B: 'piracy', 0x00196523: 'steal', 0x0014C1B3: 'rescue',
         0x003514C4: 'hunt', 0x003514C2: 'local'}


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


rows = []


def walk(off, end):
    while off < end:
        t = d[off:off + 4]
        sz = struct.unpack_from('<I', d, off + 4)[0]
        if t == b'GRUP':
            walk(off + 24, off + sz)
            off += sz
            continue
        flags, fid = struct.unpack_from('<II', d, off + 8)
        if t == b'QUST':
            body = d[off + 24:off + 24 + sz]
            if flags & 0x40000:
                body = zlib.decompress(body[4:])
            for st, v in subs(body):
                if st == b'KWDA':
                    kws = struct.unpack('<%dI' % (len(v) // 4), v)
                    board = next((BOARDS[k] for k in kws if k in BOARDS), None)
                    if board:
                        kind = next((TYPES[k] for k in kws if k in TYPES), '')
                        rows.append('%08X\t%s\t%s' % (fid, board, kind))
        off += 24 + sz


walk(0, len(d))
open(out, 'w', encoding='utf-8', newline='\n').write('# mission quest \t board \t type, made by tools/make_mission_table.py\n' + '\n'.join(rows) + '\n')
from collections import Counter
print(len(rows), 'faction missions', Counter(r.split('\t')[1] for r in rows))
