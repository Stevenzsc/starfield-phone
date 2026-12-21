"""SSNN news translations.

The news on the SolNet site is the game's own text. A language the game does not have (Russian, for example) translates
it in a file of its own:

    Data\\SFSE\\Plugins\\PhoneTest\\lang\\<code>\\ssnn.tsv        e.g. lang\\ru\\ssnn.tsv

one line per text, by the game's string ID:

    @ssnn:<string ID> TAB <translation> TAB <English, for reference only>

A line without a translation shows the game's text. The template holds the game's English text, so it is made from the
translator's own game and is not part of the repo or the mod.

Usage:
    py -I tools/ssnn_strings.py <Starfield>\\Data <out.tsv>    create the file, or update it: translations are kept (by
                                                               the English text if a game update changed the IDs), new
                                                               texts are added untranslated, texts that are gone move
                                                               to the end ("# no longer used")

The news table is defaults/web/ssnn.tsv of this repo, else the installed Data\\SFSE\\Plugins\\PhoneTest\\web\\ssnn.tsv.
"""

import pathlib
import struct
import sys
import zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from review_strings import escape, unescape  # noqa: E402

NAME = "strings/starfield_en.ilstrings"
HEADER = """# SSNN news translations: @ssnn:<string ID> <TAB> <translation> <TAB> <English, for reference only>
# Save it as Data\\SFSE\\Plugins\\PhoneTest\\lang\\<language code>\\ssnn.tsv (e.g. lang\\ru\\ssnn.tsv), UTF-8.
# Fill the second column only; do not change the first. An empty one shows the game's text. Escapes: \\n \\t \\\\.
# The first sentence of a story is its headline. The English text belongs to the game: do not publish this template.
""".replace(" <TAB> ", " TAB ")


def read_archive(path, name):
    """one file out of a GNRL .ba2 (zlib)"""
    with open(path, "rb") as f:
        magic, version, kind, count, names = struct.unpack("<4sI4sIQ", f.read(24))
        if magic != b"BTDX" or kind != b"GNRL":
            raise ValueError(f"{path} is not a GNRL archive")
        f.seek(24 + (8 if version >= 2 else 0) + (4 if version == 3 else 0))
        entries = [f.read(36) for _ in range(count)]
        f.seek(names)
        for entry in entries:
            size, = struct.unpack("<H", f.read(2))
            if f.read(size).decode("utf-8", "replace").replace("\\", "/").lower() != name:
                continue
            offset, packed, full = struct.unpack_from("<QII", entry, 16)
            f.seek(offset)
            data = f.read(packed or full)
            return zlib.decompress(data) if packed else data
    raise ValueError(f"{name} not found in {path}")


def read_strings(data):
    count, = struct.unpack_from("<I", data, 0)
    base, out = 8 + 8 * count, {}
    for i in range(count):
        sid, off = struct.unpack_from("<II", data, 8 + 8 * i)
        size, = struct.unpack_from("<I", data, base + off)
        out[sid] = data[base + off + 4:base + off + 4 + size].rstrip(b"\0").decode("utf-8", "replace")
    return out


def read_table(path):
    """[(section, [string IDs])], each ID once"""
    seen, out, intro = set(), [], []
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        parts = line.split("\t")
        if parts[0] == "S" and len(parts) >= 5:
            ids = [int(x, 16) for x in parts[4].split(",") if x]
            out.append((f"{parts[3]} ({parts[2]})", ids))
        elif parts[0] == "I" and len(parts) >= 2:
            intro.append(int(parts[1], 16))
    out.insert(0, ("station lines", intro))
    return [(name, [i for i in ids if not (i in seen or seen.add(i))]) for name, ids in out]


def read_existing(path):
    """key -> (translation, English)"""
    done = {}
    if not path.exists():
        return done
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        line = line.removeprefix("# ")  # a "no longer used" entry: kept for when its text comes back
        parts = line.split("\t")
        if parts[0].startswith("@ssnn:") and len(parts) >= 2 and parts[1]:
            done.setdefault(parts[0], (unescape(parts[1]), unescape(parts[2]) if len(parts) > 2 else ""))
    return done


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    data, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    table = pathlib.Path(__file__).resolve().parent.parent / "defaults/web/ssnn.tsv"
    if not table.exists():
        table = data / "SFSE/Plugins/PhoneTest/web/ssnn.tsv"
    # the archive only: a loose Data\Strings file may be a community translation, not the English reference
    strings = read_strings(read_archive(data / "Starfield - Localization.ba2", NAME))
    done = read_existing(out)
    by_english = {en: (key, tr) for key, (tr, en) in done.items() if en}
    lines, used, total, translated = [HEADER], set(), 0, 0
    for name, ids in read_table(table):
        rows = [(f"@ssnn:{i:08X}", strings[i]) for i in ids if strings.get(i)]
        if rows:
            lines.append(f"\n# == {name} ==\n")
        for key, en in rows:
            tr, old = done.get(key, ("", en))
            if tr and (not old or old == en):
                used.add(key)
            else:  # the ID is new, or has another text now
                source, tr = by_english.get(en, (None, ""))
                used.add(source)
            total += 1
            translated += bool(tr)
            lines.append(f"{key}\t{escape(tr)}\t{escape(en)}\n")
    gone = [(k, v) for k, v in done.items() if k not in used]
    if gone:
        lines.append("\n# == no longer used (the game's text changed; reuse or delete) ==\n")
        lines += [f"# {k}\t{escape(tr)}\t{escape(en)}\n" for k, (tr, en) in gone]
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("".join(lines), encoding="utf-8", newline="\n")
    print(f"{out.name}: {translated} of {total} texts translated, {len(gone)} no longer used")
    return 0


if __name__ == "__main__":
    sys.exit(main())
