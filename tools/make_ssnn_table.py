# Build the SolNet SSNN table from Starfield.esm: which news stories exist, their text as localized string IDs, and the
# quest stages that unlock them. No game text is written: the phone reads the text at runtime from the player's own
# Starfield - Localization.ba2 (strings/starfield_<lang>.ilstrings).
#
#   py -I tools/make_ssnn_table.py <Starfield.esm> <out.tsv>
#
# Where SSNN lives (Starfield 1.16.244):
#   quest DialgoueSSNNScenes (00184511, sic) owns the story scenes (SCEN PNAM = quest). A story scene's actions are
#   dialogue topics (action DATA = DIAL), each topic's INFO responses carry the text (NAM1 = string ID).
#   The SSNN kiosks start scene SSNN_00_StoryManager; its phases say topics whose INFOs start a story scene (TSCE)
#   when their conditions hold: GetStageDone (function 59) on a quest and stage, compared to 1 (done) or 0 (not
#   done). Those INFOs are the unlock rules; a scene with no rule is a default story.
#
# Output lines (tab separated):
#   S  scene  kind  edid  stringIDs      kind: story (has rules), default, sponsor; stringIDs comma separated, in order
#   I  stringID                          station identification lines ("You're listening to SSNN")
#   R  rule   scene                      an unlock rule for a scene (any rule of a scene unlocks it)
#   C  rule   quest  stage  done         a condition of a rule (all must hold); done 1 = stage done, 0 = not done
import struct, sys, zlib

esm, out = sys.argv[1], sys.argv[2]
d = open(esm, 'rb').read()
QUEST = 0x00184511
MANAGER_TOPICS = [0x003492EE, 0x00093F65, 0x000162B5, 0x00016290]
GET_STAGE_DONE = 59


def subs(b):
    i, big = 0, None
    while i + 6 <= len(b):
        t = b[i:i + 4].decode('latin1')
        sz = struct.unpack_from('<H', b, i + 4)[0]
        i += 6
        if t == 'XXXX':
            big = struct.unpack_from('<I', b, i)[0]
            i += sz
            continue
        if big is not None:
            sz, big = big, None
        yield t, b[i:i + sz]
        i += sz


scenes, infos, edid = {}, {}, {}  # scene id -> subrecords; topic id -> [(info id, subrecords)]


def walk(off, end, topic):
    while off < end:
        t = d[off:off + 4]
        sz = struct.unpack_from('<I', d, off + 4)[0]
        if t == b'GRUP':
            label, gtype = struct.unpack_from('<Ii', d, off + 8)
            walk(off + 24, off + sz, label if gtype == 7 else topic)
            off += sz
            continue
        flags, fid = struct.unpack_from('<II', d, off + 8)
        if t in (b'SCEN', b'INFO', b'QUST'):
            body = d[off + 24:off + 24 + sz]
            if flags & 0x40000:
                body = zlib.decompress(body[4:])
            s = list(subs(body))
            for st, v in s:
                if st == 'EDID':
                    edid[fid] = v.rstrip(b'\0').decode()
            if t == b'SCEN':
                scenes[fid] = s
            elif t == b'INFO':
                infos.setdefault(topic, []).append((fid, s))
        off += 24 + sz


walk(0, len(d), 0)


def u32(v):
    return struct.unpack_from('<I', v)[0]


def scene_topics(s):
    return [u32(v) for st, v in s if st == 'DATA' and len(v) == 4]


def info_strings(s):
    return ['%08X' % u32(v) for st, v in s if st == 'NAM1' and len(v) == 4]


def topic_strings(topic):
    # several INFOs of one topic are alternatives (the game picks one): take the first with text
    for fid, s in infos.get(topic, []):
        ids = info_strings(s)
        if ids:
            return ids
    return []


story = {k: s for k, s in scenes.items() if any(st == 'PNAM' and len(v) == 4 and u32(v) == QUEST for st, v in s)}
# topics shared by many story scenes are the station frame (intro / outro), not story text
use = {}
for sid, s in story.items():
    for tp in set(scene_topics(s)):
        use[tp] = use.get(tp, 0) + 1
frame = {tp for tp, n in use.items() if n >= 4}

rules, ruled = [], set()
for tp in MANAGER_TOPICS:
    for fid, s in infos.get(tp, []):
        target = next((u32(v) for st, v in s if st == 'TSCE'), None)
        if target is None or target not in story:
            continue
        conds, ok = [], True
        for st, v in s:
            if st != 'CTDA':
                continue
            val = struct.unpack_from('<f', v, 4)[0]
            fn = struct.unpack_from('<H', v, 8)[0]
            if fn != GET_STAGE_DONE or (v[0] >> 5) != 0:  # only "GetStageDone == x" is understood
                ok = False
                break
            conds.append((u32(v[12:16]), u32(v[16:20]), 1 if val >= 0.5 else 0))
        if ok and conds:
            rules.append((target, conds))
            ruled.add(target)

lines, intro = [], []
for tp in sorted(frame):
    intro += topic_strings(tp)
for tp in MANAGER_TOPICS:  # the manager's lines that start no story: station identification
    for fid, s in infos.get(tp, []):
        if not any(st == 'TSCE' for st, v in s):
            intro += info_strings(s)
for sid in sorted(story):
    name = edid.get(sid, '')
    if name.startswith('zz') or sid in (0x00349302,):
        continue
    ids = []
    for tp in scene_topics(story[sid]):
        if tp not in frame:
            ids += topic_strings(tp)
    if not ids:
        continue
    kind = 'story' if sid in ruled else ('sponsor' if 'Sponsor' in name else 'default')
    if kind == 'default' and 'Reactivity' in name:
        continue  # a quest story without an understood rule: never shown rather than shown too early
    lines.append('S\t%08X\t%s\t%s\t%s' % (sid, kind, name, ','.join(ids)))
for sid_str in list(dict.fromkeys(intro)):
    lines.append('I\t' + sid_str)
for n, (target, conds) in enumerate(rules, 1):
    lines.append('R\t%d\t%08X' % (n, target))
    for q, stage, done in conds:
        lines.append('C\t%d\t%08X\t%d\t%d' % (n, q, stage, done))
open(out, 'w', encoding='utf-8', newline='\n').write('# SolNet SSNN table, made by tools/make_ssnn_table.py from Starfield.esm\n' + '\n'.join(lines) + '\n')
kinds = [l.split('\t')[2] for l in lines if l.startswith('S')]
print('scenes:', len(kinds), {k: kinds.count(k) for k in set(kinds)}, 'rules:', len(rules), 'intro lines:', len(set(intro)), 'frame topics:', len(frame))
