"""Voices of the dial pad's numbers (defaults/dial/dial.txt), recorded ahead of time: the mod ships only the recordings.

Every line somebody else says (n, a, r) becomes defaults/dial/voice/<key>_<hash>.ogg, spoken in English by the voice of
its N line. The hash covers voice, speed and text (plugin/src/dial.cpp works out the same name), so a changed line gets
a new file and only that one is recorded. Files no line uses are listed, not deleted.

Needs Kokoro (Apache 2.0): pip install kokoro-onnx, kokoro-v1.0.onnx and voices-v1.0.bin; and ffmpeg.

    python -X utf8 tools/make_dial_voices.py defaults/dial <folder of the model files>
    python -X utf8 tools/make_dial_voices.py defaults/dial <folder of the model files> <regex>   record matching lines again
    python -X utf8 tools/make_dial_voices.py defaults/dial --check      only compare lines and files (exit 1 if one is missing)
"""

import pathlib
import re
import subprocess
import sys

RATE = 24000
# how names and abbreviations are said
SAY = [(r"\bNAT\b", "nat"), (r"\bMAST\b", "mast"), (r"\bFE13\b", "F E thirteen"), (r"\bRE-939\b", "R E nine three nine")]


def fnv64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def lines(folder: pathlib.Path):
    """(file name, voice, speed, English text) of every spoken line"""
    key = voice = speed = ""
    for row in (folder / "dial.txt").read_text(encoding="utf-8").splitlines():
        if not row or row.startswith("#"):
            continue
        f = row.split("|")
        kind = f[0].split("?")[0]
        if kind == "N":
            key, voice, speed = f[1], f[4], f[5]
        elif kind in ("n", "a", "r"):
            yield f"{key}_{fnv64('|'.join((voice, speed, f[2])).encode()):016x}.ogg", voice, float(speed), f[2]


def main():
    folder = pathlib.Path(sys.argv[1])
    out = folder / "voice"
    todo = {name: rest for name, *rest in lines(folder)}
    have = {p.name for p in out.glob("*.ogg")}
    for name in sorted(have - todo.keys()):
        print("not used any more:", name)
    missing = [n for n in todo if n not in have]
    print(f"{len(todo)} lines, {len(missing)} without a recording")
    if sys.argv[2] == "--check":
        sys.exit(1 if missing else 0)

    if len(sys.argv) > 3:
        missing = [n for n in todo if re.search(sys.argv[3], todo[n][2])]

    import numpy as np
    from kokoro_onnx import Kokoro

    model = pathlib.Path(sys.argv[2])
    kokoro = Kokoro(str(model / "kokoro-v1.0.onnx"), str(model / "voices-v1.0.bin"))
    out.mkdir(exist_ok=True)
    seconds = 0.0
    for name in missing:
        voice, speed, text = todo[name]
        for pattern, said in SAY:
            text = re.sub(pattern, said, text)
        pcm, rate = kokoro.create(text, voice=voice, speed=speed, lang="en-gb" if voice[0] == "b" else "en-us")
        assert rate == RATE
        loud = pcm[np.abs(pcm) > 0.01]
        pcm = pcm * (0.11 / max(float(np.sqrt(np.mean(loud**2))), 1e-3))  # every line equally loud
        pcm = np.tanh(pcm * 1.1) / 1.1 if np.abs(pcm).max() > 0.9 else pcm
        seconds += len(pcm) / rate
        # a phone line: without the lowest and the highest tones
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "f32le", "-ar", str(RATE), "-ac", "1", "-i", "-", "-af", "highpass=f=170,lowpass=f=6000",
                        "-map_metadata", "-1", "-fflags", "+bitexact", "-flags:a", "+bitexact", "-c:a", "libvorbis", "-q:a", "3", str(out / name)],
                       input=pcm.astype("<f4").tobytes(), check=True)
        print(f"{name} {len(pcm) / rate:5.1f} s  {todo[name][2][:70]}", flush=True)
    print(f"recorded {seconds:.0f} s")


if __name__ == "__main__":
    main()
