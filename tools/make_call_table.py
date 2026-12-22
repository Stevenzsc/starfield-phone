# Build the phone call table from Starfield.esm: the conversations a companion or named crew member can have over the
# phone. They are the game's own: the menu conversations of the CREW_EliteCrew_* quests ("Do you mind if I ask you some
# personal questions?") and the companions' TopLevel_Personal scenes. No game text or audio is written, only IDs: the
# phone reads the text from the player's strings files and the voices from the player's Voices archives.
#
#   py -I tools/make_call_table.py <Starfield>\Data <out.tsv> [<report.txt>]
#
# How a conversation is stored (Starfield 1.16.244):
#   SCEN  phases (HNAM blocks) and actions. An action (ANAM type .. ANAM empty) runs from phase SNAM to ENAM and is
#         spoken by alias ALID (-2 = the player). Type 0 says the topic DATA; type 3 is the player's menu: pairs of
#         topics ESCE (what the player says) and ESCS (the answer).
#         A phase can have start conditions (CTDA between its NAM0 and first NEXT): without them it is skipped.
#   INFO  a line of a topic. TRDA + 4 = the voice file (sound/voice/starfield.esm/<voice type>/<8 hex>.wem),
#         NAM1 = string ID, one pair per sentence; CTDA = conditions; TSCE + INTV = continue in that scene at that
#         phase; ENAM: 0x40 = ends the scene. Several INFOs of a topic are alternatives; those with GNAM belong to a
#         group INFO, whose conditions hold for all of them.
#
# Left out: trading (its scene is SQ_Followers' own and is not reachable from here), choices with a tag ("[Attack]",
# "[Persuade]"), lines whose scripts change the game, and every choice that depends on something the phone cannot check.
#
# Output lines (tab separated); states are numbers, -1 = the call ends:
#   A  npc  voicetype  root  name           npc = base form ID, root = the state after the greeting
#   H  npc  conds  lines                    a greeting; lines = string:voice,string:voice.. (0 = no voice file)
#   B  npc  conds  lines                    a goodbye
#   W  npc  conds  lines                    a companion who waits to talk in person says so
#   S  state  next                          a state that says one of its V lines, then goes on to next
#   V  state  who  conds  lines  goto       who: n = the person called, r = the same, one of several to pick at random,
#                                           p = the player; goto "" = the state's next
#   M  state                                a menu
#   O  state  conds  lines  goto            a choice
# conds, separated by ";" (all must hold; "|" joins alternatives):
#   s<quest>:<stage>=<0|1>  q<quest>=<0|1> (completed)  a<actor value><op><number or D>  D = days passed
import collections, pathlib, re, struct, sys, zlib

data, out = pathlib.Path(sys.argv[1]), sys.argv[2]
report = open(sys.argv[3], 'w', encoding='utf-8') if len(sys.argv) > 3 else None
d = (data / 'Starfield.esm').read_bytes()
KEEP = {b'SCEN', b'INFO', b'QUST', b'NPC_', b'CNDF', b'GLOB', b'VTYP', b'DIAL', b'AVIF'}
GAME_DAYS = 0x00000039
PLAYER = 0xFFFFFFFE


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


recs = {}  # form ID -> (type, parent, subrecords)
infos = collections.defaultdict(list)


def walk(off, end, parent):
    while off < end:
        t = d[off:off + 4]
        sz = struct.unpack_from('<I', d, off + 4)[0]
        if t == b'GRUP':
            label, gtype = struct.unpack_from('<Ii', d, off + 8)
            if gtype != 0 or d[off + 8:off + 12] in KEEP:
                walk(off + 24, off + sz, label if gtype in (7, 10) else parent)
            off += sz
            continue
        flags, fid = struct.unpack_from('<II', d, off + 8)
        if t in KEEP:
            body = d[off + 24:off + 24 + sz]
            if flags & 0x40000:
                body = zlib.decompress(body[4:])
            recs[fid] = (t.decode(), parent, list(subs(body)))
            if t == b'INFO':
                infos[parent].append(fid)
        off += 24 + sz


walk(0, len(d), 0)


def u32(v, o=0):
    return struct.unpack_from('<I', v, o)[0]


def first(fid, t):
    return next((v for st, v in recs[fid][2] if st == t), None)


def edid(fid):
    v = first(fid, 'EDID') if fid in recs else None
    return v.rstrip(b'\0').decode('latin1') if v else '%08X' % fid


def read_archive_index(path):
    with open(path, 'rb') as f:
        magic, version, kind, count, names = struct.unpack('<4sI4sIQ', f.read(24))
        f.seek(names)
        b, o = f.read(), 0
    for _ in range(count):
        n, = struct.unpack_from('<H', b, o)
        yield b[o + 2:o + 2 + n].decode('latin1').replace('\\', '/').lower()
        o += 2 + n


voices = set()
for name in ('Starfield - Voices01.ba2', 'Starfield - Voices02.ba2', 'Starfield - VoicesPatch.ba2'):
    voices.update(read_archive_index(data / name))


class Unknown(Exception):
    """a condition the phone cannot check"""


ANGER = 0x0002DA12  # COM_AngerLevel
anywhere = False
person = 0  # base form of the person whose conversation is being read
OPS = ['=', '!', '>', '}', '<', '{']  # } is >=, { is <=
FLIP = {'=': '!', '!': '=', '>': '{', '}': '<', '<': '}', '{': '>'}


def one(v, depth=0):
    """a CTDA as a list of terms that must all hold"""
    op = OPS[v[0] >> 5]
    use_global = v[0] & 4
    fn, = struct.unpack_from('<H', v, 8)
    p1, p2, run = u32(v, 12), u32(v, 16), u32(v, 20)
    if use_global:
        g = u32(v, 4)
        val = 'D' if g == GAME_DAYS or edid(g) == 'GameDaysPassed' else '%g' % struct.unpack('<f', first(g, 'FLTV'))[0]
    else:
        val = '%g' % struct.unpack_from('<f', v, 4)[0]
    if fn in (59, 543, 837):
        if op not in '=!' or val not in '01':
            raise Unknown('op')
        want = (val == '1') == (op == '=')
        if fn == 59:
            return ['s%08X:%d=%d' % (p1, p2, want)]
        if fn == 543:
            return ['q%08X=%d' % (p1, want)]
        if edid(p1) == 'COM_CND_WantsToTalk_AnnounceFriendly' and want:
            return ['a%08X<2' % ANGER]  # a story step or an event to talk about; the other lines are for an angry companion
        if depth > 4:
            raise Unknown('depth')
        inner = conds(p1, depth + 1)
        if want:
            return inner
        if len(inner) != 1 or '|' in inner[0]:
            raise Unknown('not')
        t = inner[0]
        if t[0] in 'sq':
            return [t[:-1] + ('0' if t[-1] == '1' else '1')]
        return [t[:9] + FLIP[t[9]] + t[10:]]
    if fn == 14 and run in (0, 5):
        return ['a%08X%s%s' % (p1, op, val)]
    if fn == 71 and edid(p1) in ('AvailableCompanionFaction', '%08X' % 0x0000D875):
        return []  # an available companion: only those are in the phone's contacts
    if fn == 566 and (op, val) == ('=', '1'):
        return []  # IsInDialogueWithPlayer: a call is one
    if fn == 72 and (op, val) == ('=', '1') and p1 == person:
        return []  # GetIsID: the person called
    if fn in (562, 934) and anywhere:
        return []  # said in a settlement or out of one: the caller does not know where the player is
    if fn == 74 and edid(p1) == 'TrueGlobal' and (op, val) == ('=', '1'):
        return []
    raise Unknown('f%d %s run%d' % (fn, edid(p1), run))


def conds(fid, depth=0):
    """the conditions of a record"""
    return combine([v for st, v in recs[fid][2] if st == 'CTDA'], depth)


def combine(ctdas, depth=0):
    """OR-ed neighbours form a group, groups are AND-ed"""
    terms, group = [], []
    for v in ctdas:
        group.append(one(v, depth))
        if not v[0] & 1:
            terms += join(group)
            group = []
    if group:
        terms += join(group)
    return list(dict.fromkeys(terms))


def join(group):
    if len(group) == 1:
        return group[0]
    if any(not g for g in group):
        return []
    if any(len(g) != 1 for g in group):
        raise Unknown('or of ands')
    return ['|'.join(dict.fromkeys(g[0] for g in group))]


def say(*a):
    if report:
        print(*a, file=report)


class Info:
    pass


def topic(fid, voice):
    """the usable lines of a topic"""
    res = []
    for i in infos.get(fid, []):
        s = recs[i][2]
        x = Info()
        x.id = i
        x.flags = u32(first(i, 'ENAM')) if first(i, 'ENAM') else 0
        x.script = any(st == 'VMAD' for st, v in s)
        x.jump = None
        x.lines = []
        wem = 0
        for st, v in s:
            if st == 'TRDA':
                wem = u32(v, 4)
            elif st == 'NAM1' and len(v) == 4 and u32(v):
                has = 'sound/voice/starfield.esm/%s/%08x.wem' % (voice, wem) in voices
                x.lines.append((u32(v), wem if has else 0))
            elif st == 'TSCE':
                x.jump = (u32(v), 0)
            elif st == 'INTV' and x.jump:
                x.jump = (x.jump[0], u32(v))
        group = first(i, 'GNAM')
        if not x.lines:
            if not x.jump:
                continue  # a group's head, or an empty line
        try:
            x.conds = conds(i) + (conds(u32(group)) if group and u32(group) in recs else [])
        except Unknown as e:
            say('   unknown condition', '%08X' % i, e)
            continue
        res.append(x)
    return res


class Scene:
    def __init__(self, fid):
        self.actions, cur, self.phases = [], None, 0
        s = recs[fid][2]
        hnam = sum(st == 'NAM0' for st, v in s)
        for st, v in s:
            if st == 'ANAM':
                if len(v) == 2:
                    cur = {'type': struct.unpack('<H', v)[0], 'pairs': [], 'topic': None, 'alias': 0, 'from': 0, 'to': 0}
                else:
                    if cur:
                        self.actions.append(cur)
                    cur = None
            elif cur is None:
                continue
            elif st == 'ALID':
                cur['alias'] = u32(v)
            elif st == 'SNAM' and len(v) == 4:
                cur['from'] = u32(v)
            elif st == 'ENAM' and len(v) == 4:
                cur['to'] = u32(v)
            elif st == 'DATA' and len(v) == 4:
                cur['topic'] = u32(v)
            elif st == 'ESCE':
                cur['pairs'].append([u32(v), None])
            elif st == 'ESCS' and cur['pairs']:
                cur['pairs'][-1][1] = u32(v)
        self.phases = max([a['to'] for a in self.actions], default=-1) + 1
        self.gates, n, start = {}, -1, False  # phase -> the terms it starts with
        for st, v in s:
            if st == 'ANAM':
                break
            if st in ('NAM0', 'NEXT'):
                n, start = n + (st == 'NAM0'), st == 'NAM0'
            elif st == 'CTDA' and start:
                self.gates.setdefault(n, []).append(v)
        for n, ctdas in self.gates.items():
            try:
                self.gates[n] = combine(ctdas)
            except Unknown as e:  # cannot be checked: the phase is left out
                say('   unknown phase condition', edid(fid), n, e)
                self.gates[n] = None


# companion quest -> the scene with their personal questions (the other TopLevel scenes change the relationship)
MAIN = {'com_companion_sarahmorgan': 'com_sarahmorgan_toplevel_personal', 'com_companion_samcoe': 'com_samcoe_toplevel_personal',
        'com_companion_andreja': 'com_andreja_toplevel_personal', 'com_companion_barrett': 'com_barrett_toplevel_personal'}


class Graph:
    """the conversation of one person as states"""

    def __init__(self, voice, strings):
        self.voice, self.strings = voice, strings
        self.scenes, self.states, self.at = {}, [], {}

    def add(self, kind):
        self.states.append({'kind': kind, 'rows': [], 'next': -1})
        return len(self.states) - 1

    def phase(self, scene, n):
        """the state in which a phase of a scene begins"""
        key = (scene, n)
        if key in self.at:
            return self.at[key]
        if scene not in recs or recs[scene][0] != 'SCEN':
            return None
        if scene not in self.scenes:
            self.scenes[scene] = Scene(scene)
        sc = self.scenes[scene]
        if n >= sc.phases:
            return -1
        acts = [a for a in sc.actions if a['from'] == n and a['type'] in (0, 3)]
        if not acts:
            r = self.phase(scene, n + 1)
            self.at[key] = r
            return r
        ids = [self.add('M' if a['type'] == 3 else 'S') for a in acts]
        self.at[key] = ids[0]
        if n in sc.gates and sc.gates[n] is None:
            self.at[key] = self.phase(scene, n + 1)
        elif sc.gates.get(n):  # a state that says nothing: into the phase if it starts, else past it
            gate = self.add('S')
            self.at[key] = gate
            self.states[gate]['name'] = '%s/%d starts' % (edid(scene), n)
            row = dict(who='n', random=False, lines=[], script=False, id=scene)
            self.states[gate]['rows'] = [dict(row, conds=sc.gates[n], to=ids[0]), dict(row, conds=[], to=self.phase(scene, n + 1))]
        after = self.phase(scene, max(a['to'] for a in acts) + 1)
        for k, a in enumerate(acts):
            st = self.states[ids[k]]
            st['name'] = '%s/%d' % (edid(scene), n)
            follow = ids[k + 1] if k + 1 < len(ids) else after
            st['next'] = follow
            if a['type'] == 0:
                self.fill(st, a['topic'], 'p' if a['alias'] == PLAYER else 'n')
                continue
            for ask, answer in a['pairs']:
                for x in topic(ask, self.voice)[:]:
                    text = ' '.join(self.strings.get(l[0], '') for l in x.lines)
                    if not x.lines or text.startswith('['):
                        say('   dropped choice', '%08X' % x.id, text)
                        continue
                    if x.jump:
                        to = self.phase(*x.jump)
                    elif x.flags & 0x40:
                        to = -1
                    else:
                        rows = topic(answer, self.voice) if answer else []
                        if rows:
                            to = self.add('S')
                            self.states[to]['next'] = follow
                            self.states[to]['name'] = 'answer %08X' % answer
                            self.fill(self.states[to], answer, 'n')
                        elif answer and infos.get(answer):
                            to = None
                        else:
                            to = follow
                    st['rows'].append(dict(conds=x.conds, lines=x.lines, to=to, script=x.script, id=x.id))
        return self.at[key]

    def fill(self, st, fid, who):
        for x in topic(fid, self.voice):
            to = self.phase(*x.jump) if x.jump else (-1 if x.flags & 0x40 else '')
            st['rows'].append(dict(who=who, random=bool(x.flags & 2), conds=x.conds, lines=x.lines, to=to, script=x.script, id=x.id))

    def prune(self):
        """remove what leads nowhere: a state without lines, a menu without choices"""
        while True:
            dead = {i for i, s in enumerate(self.states) if not s['rows']}
            changed = False
            for s in self.states:
                keep = [r for r in s['rows'] if r['to'] is not None and r['to'] not in dead and not (r['to'] == '' and s['next'] in dead)]
                changed |= len(keep) != len(s['rows'])
                s['rows'] = keep
            if not changed:
                return


def read_strings(path_name):
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
    import ssnn_strings
    b = ssnn_strings.read_archive(data / 'Starfield - Localization.ba2', path_name)
    n, res = u32(b), {}
    il = path_name.endswith('ilstrings') or path_name.endswith('dlstrings')
    for i in range(n):
        k, o = struct.unpack_from('<II', b, 8 + 8 * i)
        o += 8 + 8 * n
        if il:
            ln = u32(b, o)
            res[k] = b[o + 4:o + 4 + ln].rstrip(b'\0').decode('utf-8', 'replace')
        else:
            res[k] = b[o:b.index(b'\0', o)].decode('utf-8', 'replace')
    return res


strings = read_strings('strings/starfield_en.ilstrings')
quests = {f: edid(f) for f, r in recs.items() if r[0] == 'QUST'}
scenes_of = collections.defaultdict(list)
for f, r in recs.items():
    if r[0] == 'SCEN':
        for q in {u32(v) for st, v in r[2] if st == 'PNAM' and len(v) == 4}:  # a phase or an action can have a PNAM too
            scenes_of[q].append(f)
topics_of = collections.defaultdict(list)
for f, r in recs.items():
    if r[0] == 'DIAL':
        q = first(f, 'QNAM')
        topics_of[u32(q) if q and len(q) == 4 else r[1]].append(f)
npcs = {edid(f): f for f, r in recs.items() if r[0] == 'NPC_'}


def small_talk(quest, subtype, voice):
    """the greetings (HELO) or goodbyes (GBYE) of a person's quest that can be said over the phone"""
    return [x for t in topics_of[quest] if first(t, 'SNAM') == subtype for x in topic(t, voice)
            if x.lines and not x.jump and not x.script and all(w for _, w in x.lines)]


def waiting(quest, voice):
    """what a companion says to announce that they want to talk in person (the scene their quest starts then)"""
    global anywhere
    res, anywhere = {}, True
    for s in scenes_of[quest]:
        if re.search(r'_system_wantstotalk(_announce)?$', edid(s).lower()):  # not .._NotHere: said face to face
            for a in Scene(s).actions:
                if a['type'] == 0 and a['topic'] in recs and a['alias'] != PLAYER:
                    res.update((x.id, x) for x in topic(a['topic'], voice) if x.lines and not x.script and all(w for _, w in x.lines))
    anywhere = False
    return list(res.values())


if __name__ == '__main__':
    lines = []
    fmt = lambda ls: ','.join('%08X:%08X' % l for l in ls)
    people = []
    by_name = {n.lower(): f for n, f in npcs.items()}
    for q, name in sorted(quests.items(), key=lambda x: x[1].lower()):
        low = name.lower()
        if low in MAIN:
            root = [s for s in scenes_of[q] if edid(s).lower() == MAIN[low]]
            who = [low.replace('com_', '', 1)]
        elif low.startswith('crew_elitecrew_'):
            root = [s for s in scenes_of[q] if edid(s).endswith('_MasterTopLevel')]
            who = [low.replace('elitecrew', 'elite')]
            if low.endswith('_otherplayer'):  # one of three, by the body the player did not choose
                who = [who[0] + k + '_noappearancedata' for k in ('female', 'male', 'nonbinary')]
        else:
            continue
        who = [by_name[w] for w in who if w in by_name]
        if not who or not root:
            print('skipped', name, who, root)
        people += [(q, name, npc, root[0]) for npc in who if root]
    for q, name, npc, root in people:
        person = npc
        vt = first(npc, 'VTCK')
        voice = edid(u32(vt)).lower() if vt else ''
        say('####', name, '%08X' % npc, voice)
        g = Graph(voice, strings)
        start = g.phase(root, 0)
        g.prune()
        hello, bye = small_talk(q, b'HELO', voice), small_talk(q, b'GBYE', voice)
        # number the states that can be reached from the start
        order, queue = {}, [start]
        while queue:
            i = queue.pop(0)
            if i in order or i == -1:
                continue
            order[i] = len(order)
            queue += [r['to'] for r in g.states[i]['rows'] if r['to'] not in ('', -1)] + [g.states[i]['next']]
        num = lambda i: '' if i == '' else '-1' if i == -1 else str(order[i])
        lines.append('A\t%08X\t%s\t%s\t%s' % (npc, voice, num(start), name))
        for k, rows in (('H', hello), ('B', bye), ('W', waiting(q, voice))):
            for x in rows:
                lines.append('%s\t%08X\t%s\t%s' % (k, npc, ';'.join(x.conds), fmt(x.lines)))
                say(' ', k, ';'.join(x.conds), '|', ' '.join(strings.get(l[0], '?') for l in x.lines))
        silent = 0
        for i, n in order.items():
            s = g.states[i]
            say(' state', n, s['kind'], s['name'], 'next', num(s['next']))
            lines.append('S\t%d\t%s' % (n, num(s['next'])) if s['kind'] == 'S' else 'M\t%d' % n)
            for r in s['rows']:
                if s['kind'] == 'S':
                    lines.append('V\t%d\t%s\t%s\t%s\t%s' % (n, 'r' if r['who'] == 'n' and r['random'] else r['who'], ';'.join(r['conds']), fmt(r['lines']), num(r['to'])))
                    silent += sum(not w for _, w in r['lines']) if r['who'] == 'n' else 0
                else:
                    lines.append('O\t%d\t%s\t%s\t%s' % (n, ';'.join(r['conds']), fmt(r['lines']), num(r['to'])))
                say('   ', '%08X' % r['id'], 'SCRIPT' if r['script'] else '', r.get('who', '>'), ';'.join(r['conds']), '->', num(r['to']),
                    '|', ' '.join(strings.get(l[0], '?') for l in r['lines']))
        print('%-44s %08X %-24s hello %2d bye %2d states %3d silent %d' % (name, npc, voice, len(hello), len(bye), len(order), silent))
    pathlib.Path(out).write_text('# Phone call table, made by tools/make_call_table.py from Starfield.esm\n' + '\n'.join(lines) + '\n',
                                 encoding='utf-8', newline='\n')
