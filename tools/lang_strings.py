"""Phone UI translation catalog.

The phone's strings are written in Chinese in the source (Tr("..."), Lang::Pick("zh", "en"), { "zh", "en" } tables,
"zh"/"en" pairs in the built-in SolNet JSON). Chinese and English are compiled in; every other language is a file
Data\\SFSE\\Plugins\\PhoneTest\\lang\\<code>.tsv (repo defaults/lang/), one line per string:

    <Chinese source text> TAB <translation> TAB <English, for reference only>

Lines starting with '#' are comments; "@name" holds the language's own name, "@month1".."@month12",
"@mon1".."@mon12", "@wd0".."@wd6" (Sunday first), "@wdlong0".."@wdlong6" and "@date", "@monthday", "@year" (with
{d} {m} {mon} {month} {y}) the calendar words. \\n, \\t and \\\\ are escapes. An empty translation falls back to English.

Usage:
    py -I tools/lang_strings.py plugin/src defaults/lang/ru.tsv           update the file: add new strings, keep the rest
    py -I tools/lang_strings.py plugin/src defaults/lang/ru.tsv --check   only report (exit 1 if a string is missing)
    py -I tools/lang_strings.py plugin/src                                 list Chinese strings that have no English
"""

import json
import pathlib
import re
import sys

HAN = re.compile(r"[\u3400-\u9fff\uff00-\uffef\u3000-\u303f]")
KANA_HAN = re.compile(r"[　-ヿ㐀-鿿＀-￯]")  # kana, CJK and their punctuation
C_STR = r'"((?:[^"\\\n]|\\.)*)"'
PAIR = re.compile(C_STR + r"\s*,\s*" + C_STR)
JSON_PAIR = re.compile(r'"zh"\s*:\s*' + C_STR + r'\s*,\s*"en"\s*:\s*' + C_STR)
TR = re.compile(r"\bTr\(\s*" + C_STR + r"\s*\)")
ANY = re.compile(C_STR)
RAW = re.compile(r'R"([^(\s]*)\((.*?)\)\1"', re.S)

CALENDAR_KEYS = (["@name", "@date", "@monthday", "@year"] + [f"@month{i}" for i in range(1, 13)] +
                 [f"@mon{i}" for i in range(1, 13)] + [f"@wd{i}" for i in range(7)] + [f"@wdlong{i}" for i in range(7)])


def c_unescape(s):
    out, i = [], 0
    simple = {"n": "\n", "t": "\t", "\\": "\\", '"': '"', "'": "'", "r": "\r", "0": "\0"}
    while i < len(s):
        ch = s[i]
        if ch == "\\" and i + 1 < len(s):
            nxt = s[i + 1]
            if nxt == "x":
                m = re.match(r"[0-9A-Fa-f]+", s[i + 2:])
                out.append(chr(int(m.group(0), 16)))  # only ASCII-range escapes are used next to Chinese text
                i += 2 + len(m.group(0))
                continue
            out.append(simple.get(nxt, nxt))
            i += 2
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def json_unescape(s):
    return json.loads('"' + s + '"')


def tsv_escape(s):
    return s.replace("\\", "\\\\").replace("\t", "\\t").replace("\n", "\\n").replace("\r", "")


def tsv_unescape(s):
    out, i = [], 0
    while i < len(s):
        if s[i] == "\\" and i + 1 < len(s):
            out.append({"n": "\n", "t": "\t", "\\": "\\"}.get(s[i + 1], s[i + 1]))
            i += 2
        else:
            out.append(s[i])
            i += 1
    return "".join(out)


def scan(src):
    """-> (pairs {zh: en}, order [zh], unpaired {zh: file})"""
    pairs, order, unpaired = {}, [], {}

    def add(zh, en, where):
        if not HAN.search(zh):
            return
        if zh not in pairs:
            order.append(zh)
            pairs[zh] = en
        elif not pairs[zh] and en:
            pairs[zh] = en
        unpaired.pop(zh, None)

    for path in sorted(pathlib.Path(src).rglob("*")):
        if path.suffix not in (".cpp", ".h"):
            continue
        text = path.read_text(encoding="utf-8")
        # code with the raw strings (JSON sites) cut out, so C pairs are not found inside JSON
        code = RAW.sub(lambda m: " " * len(m.group(0)), text)
        for m in RAW.finditer(text):
            for j in JSON_PAIR.finditer(m.group(2)):
                add(json_unescape(j.group(1)), json_unescape(j.group(2)), path)
        # comments out
        code = re.sub(r"//[^\n]*", "", code)
        for m in PAIR.finditer(code):
            zh, en = c_unescape(m.group(1)), c_unescape(m.group(2))
            if HAN.search(zh) and not HAN.search(en):
                add(zh, en, path)
        for m in TR.finditer(code):
            zh = c_unescape(m.group(1))
            if HAN.search(zh) and zh not in pairs:
                add(zh, "", path)
        for m in ANY.finditer(code):
            zh = c_unescape(m.group(1))
            if HAN.search(zh) and zh not in pairs:
                unpaired.setdefault(zh, path.name)
    return pairs, order, unpaired


def read_tsv(path):
    entries = {}
    if not path.exists():
        return entries
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) >= 2:
            entries[tsv_unescape(cols[0])] = tsv_unescape(cols[1])
        else:
            entries[tsv_unescape(cols[0])] = ""
    return entries


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    check = "--check" in sys.argv
    if not args:
        print(__doc__)
        return 2
    pairs, order, unpaired = scan(args[0])
    no_en = [z for z in order if not pairs[z]]
    print(f"{len(order)} strings, {len(no_en)} without English, {len(unpaired)} Chinese literals outside the catalog")
    if len(args) == 1:
        for z in no_en:
            print("no English:", z.replace("\n", "\\n"))
        for z, f in unpaired.items():
            print(f"outside ({f}):", z.replace("\n", "\\n"))
        return 0
    path = pathlib.Path(args[1])
    old = read_tsv(path)
    missing = [z for z in order if not old.get(z) and pairs[z]]
    # placeholders ({name}, %d, %.1f, %%) must match the English
    ph = re.compile(r"\{[a-z]+\}|%[-.0-9]*[a-z%]+")
    bad = [z for z in order if old.get(z) and sorted(ph.findall(old[z])) != sorted(ph.findall(pairs[z]))]
    # so do leading / trailing spaces (the strings are joined with game text); a language written without spaces
    # (Japanese) follows the Chinese source there, not the English
    def edges(s):
        return s[:1] == " ", s[-1:] == " "

    def spaced(z):
        return z if KANA_HAN.search(old[z]) else pairs[z]

    bad += [z for z in order if old.get(z) and pairs[z] and edges(spaced(z)) != edges(old[z])]
    for z in bad:
        print("placeholders or edge spaces differ:", repr(pairs[z]), "|", repr(old[z]))
    stale = [z for z in old if not z.startswith("@") and z not in pairs]
    cal_missing = [k for k in CALENDAR_KEYS if not old.get(k)]
    print(f"{path.name}: {len(order) - len(missing)} of {len(order)} translated, {len(stale)} no longer used,"
          f" calendar keys missing: {', '.join(cal_missing) or 'none'}")
    if check:
        return 1 if missing or cal_missing or bad else 0
    # keep the header comments, then calendar keys, then strings in source order, then stale ones
    header = []
    if path.exists():
        for line in path.read_text(encoding="utf-8-sig").splitlines():
            if line.startswith("#"):
                header.append(line)
            elif line:
                break
    lines = header or ["# StarPhone translation, see tools/lang_strings.py. Columns: Chinese source, translation, English."]
    for k in CALENDAR_KEYS:
        lines.append(f"{k}\t{tsv_escape(old.get(k, ''))}")
    for z in order:
        lines.append(f"{tsv_escape(z)}\t{tsv_escape(old.get(z, ''))}\t{tsv_escape(pairs[z])}")
    if stale:
        lines.append("# no longer used by the phone")
        for z in stale:
            lines.append(f"{tsv_escape(z)}\t{tsv_escape(old[z])}")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print("written", path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
