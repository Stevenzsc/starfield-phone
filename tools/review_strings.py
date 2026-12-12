"""StarSpot (星点评) review translations.

The review files (Data\\SFSE\\Plugins\\PhoneTest\\reviews\\*.tsv) hold every text in Chinese and English. Another
language translates them in a file of its own, never in the review files:

    Data\\SFSE\\Plugins\\PhoneTest\\lang\\<code>\\<any name>.tsv        e.g. lang\\ru\\starspot.tsv

one line per text, the same format as the phone's language files (tools/lang_strings.py):

    <Chinese text> TAB <translation> TAB <English, for reference only>

A text with no Chinese is keyed by its English. The phone reads every file in lang\\<code>\\ after lang\\<code>.tsv
(the first translation of a text wins) and shows a text without a translation in English. Translations are found by
the source text, so they survive updates of the review files: a changed text shows in English until it is translated
again. Author names can be translated here too: the review files still know authors by their English name.

Usage:
    py -I tools/review_strings.py <reviews folder> <out.tsv>    create the file, or update it: new texts are added
                                                                 untranslated, translations are kept, texts that are
                                                                 gone move to the end ("# no longer used")
"""

import pathlib
import sys

# per line kind: the (Chinese, English) field pairs that are text shown to the player (0-based, kind letter = 0)
FIELDS = {
    "S": [(4, 5), (6, 7), (8, 9)],  # name, tags, blurb
    "R": [(4, 5), (6, 7)],          # author, review
    "A": [(2, 1), (3, 4), (5, 6)],  # author, title, bio
    "O": [(2, 3)],                  # owner
    "P": [(4, 3), (5, 6)],          # who (a reviewer; "owner" has no name), reply
    "T": [(4, 5), (6, 7)],          # author, template text
    "W": [(2, 3)],                  # phrase
}

HEADER = """# StarSpot review translations: <Chinese> TAB <translation> TAB <English, for reference only>
# Save it as a .tsv in Data\\SFSE\\Plugins\\PhoneTest\\lang\\<language code>\\ (e.g. lang\\ru\\starspot.tsv), UTF-8.
# Fill the second column only. An empty one shows the English text. Escapes: \\n \\t \\\\.
# Keep {shop} and {owner} as they are. Update after a phone update: py -I tools/review_strings.py <reviews> <this file>
"""


def field(parts, i):
    if i >= len(parts):
        return ""
    s = parts[i].strip()
    return "" if s == "-" else s


def escape(s):
    return s.replace("\\", "\\\\").replace("\t", "\\t").replace("\n", "\\n")


def unescape(s):
    out, i = [], 0
    while i < len(s):
        if s[i] == "\\" and i + 1 < len(s):
            i += 1
            out.append({"n": "\n", "t": "\t"}.get(s[i], s[i]))
        else:
            out.append(s[i])
        i += 1
    return "".join(out)


def texts(folder):
    """every (source, English, file) in file and line order, each source once"""
    seen, out = set(), []
    for path in sorted(pathlib.Path(folder).glob("*.tsv"), key=lambda p: p.name.lower()):
        for line in path.read_text(encoding="utf-8-sig").splitlines():
            if not line or line.startswith("#"):
                continue
            parts = line.split("\t")
            kind = parts[0].strip()
            for zh_i, en_i in FIELDS.get(kind, []):
                if kind == "P" and zh_i == 4 and field(parts, 3) == "owner":
                    continue
                zh, en = field(parts, zh_i), field(parts, en_i)
                key = zh or en
                if key and key not in seen:
                    seen.add(key)
                    out.append((key, en, path.name))
    return out


def read_existing(path):
    done = {}
    if not path.exists():
        return done
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        if line.startswith("# ") and "\t" in line:
            line = line[2:]  # a "no longer used" entry: kept for when its text comes back
        elif not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) >= 2 and parts[1]:
            done.setdefault(unescape(parts[0]), (unescape(parts[1]), unescape(parts[2]) if len(parts) > 2 else ""))
    return done


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    folder, out = sys.argv[1], pathlib.Path(sys.argv[2])
    current = texts(folder)
    if not current:
        print(f"no review texts in {folder}")
        return 1
    done = read_existing(out)
    lines, last_file, translated = [HEADER], None, 0
    for key, en, name in current:
        if name != last_file:
            lines.append(f"\n# == {name} ==\n")
            last_file = name
        tr = done.get(key, ("", ""))[0]
        translated += bool(tr)
        lines.append(f"{escape(key)}\t{escape(tr)}\t{escape(en)}\n")
    keys = {k for k, _, _ in current}
    gone = [(k, v) for k, v in done.items() if k not in keys]
    if gone:
        lines.append("\n# == no longer used (the review files changed; reuse or delete) ==\n")
        for k, (tr, en) in gone:
            lines.append(f"# {escape(k)}\t{escape(tr)}\t{escape(en)}\n")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("".join(lines), encoding="utf-8", newline="\n")
    print(f"{out.name}: {translated} of {len(current)} texts translated, {len(gone)} no longer used")
    return 0


if __name__ == "__main__":
    sys.exit(main())
