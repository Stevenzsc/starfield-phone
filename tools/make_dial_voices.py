"""Voices of the dial pad's numbers (defaults/dial/dial.txt), recorded ahead of time: the mod ships only the recordings.

Every line somebody else says (n, a, r) becomes defaults/dial/voice/<key>_<hash>.ogg, spoken in English. The hash covers
voice, speed and text (plugin/src/dial.cpp works out the same name), so a changed line gets a new file and only that one
is recorded. Files no line uses are listed, not deleted. tools/dial_voices.txt describes each speaker and how every line
is said. The voice is made from that description each time, so several takes are made and the one that sounds most like
the speaker's other lines is kept.

Needs Qwen3-TTS (Apache 2.0): pip install qwen-tts (Python 3.12, PyTorch with CUDA), the model Qwen3-TTS-12Hz-1.7B-
VoiceDesign, about 6 GB of free video memory; and ffmpeg.

    python -X utf8 tools/make_dial_voices.py defaults/dial takes <model folder> <takes folder>   make the missing takes
    python -X utf8 tools/make_dial_voices.py defaults/dial pick <takes folder> [regex]           choose, write missing (or matching) lines
    ... takes <model folder> <takes folder> <list> <n>, then ... pick <takes folder> @<list>      lines that were not good
        enough ("key: English text"): n further takes, and a choice from those that sounds like the speaker's other lines
    python -X utf8 tools/make_dial_voices.py defaults/dial --check                               only compare lines and files (exit 1 if one is missing)
"""

import pathlib
import re
import subprocess
import sys

TAKES = 3
BATCH = 12
# how names and abbreviations are said
SAY = [(r"\bNAT\b", "nat"), (r"\bMAST\b", "mast"), (r"\bFE13\b", "F E thirteen"), (r"\bRE-939\b", "R E nine three nine")]


def fnv64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def lines(folder: pathlib.Path):
    """(file name, key, English text) of every spoken line"""
    key = voice = speed = ""
    for row in (folder / "dial.txt").read_text(encoding="utf-8").splitlines():
        if not row or row.startswith("#"):
            continue
        f = row.split("|")
        kind = f[0].split("?")[0]
        if kind == "N":
            key, voice, speed = f[1], f[4], f[5]
        elif kind in ("n", "a", "r"):
            yield f"{key}_{fnv64('|'.join((voice, speed, f[2])).encode()):016x}.ogg", key, f[2]


def directions():
    """{(key, text): the description for the model}"""
    out, key, who = {}, "", ""
    for row in pathlib.Path(__file__).with_name("dial_voices.txt").read_text(encoding="utf-8").splitlines():
        if row.startswith("V|"):
            _, key, who = row.split("|", 2)
        elif row and not row.startswith("#"):
            how, text = row.split("|", 1)
            out[key, text] = f"{who} {how}"
    return out


def listed(todo, path):
    rows = {tuple(r.split(": ", 1)) for r in pathlib.Path(path).read_text(encoding="utf-8").splitlines() if r}
    names = [n for n in todo if todo[n] in rows]
    assert len(names) == len(rows), "a line of the list is not in dial.txt"
    return names


def make_takes(todo, model, takes, numbers=range(1, TAKES + 1)):
    import soundfile as sf
    import torch
    from qwen_tts import Qwen3TTSModel

    how = directions()
    jobs = [(name, key, text, take) for name, (key, text) in todo.items() for take in numbers
            if not (takes / f"{name[:-4]}_{take}.wav").exists()]
    jobs.sort(key=lambda j: len(j[2]))  # a batch runs as long as its longest line
    print(len(jobs), "takes to make", flush=True)
    takes.mkdir(parents=True, exist_ok=True)
    tts = Qwen3TTSModel.from_pretrained(model, device_map="cuda:0", dtype=torch.bfloat16, attn_implementation="sdpa")
    for i in range(0, len(jobs), BATCH):
        part = jobs[i:i + BATCH]
        texts = []
        for _, _, text, _ in part:
            for pattern, said in SAY:
                text = re.sub(pattern, said, text)
            texts.append(text)
        torch.manual_seed(fnv64("".join(f"{j[0]}{j[3]}" for j in part).encode()) & 0x7FFFFFFF)
        # 12 steps a second: room for slow speech, and an end for a take that never stops
        wavs, rate = tts.generate_voice_design(text=texts, language=["English"] * len(part), instruct=[how[j[1], j[2]] for j in part],
                                               max_new_tokens=int(12.5 * (5 + max(map(len, texts)) / 6)))
        for (name, _, _, take), wav in zip(part, wavs):
            sf.write(takes / f"{name[:-4]}_{take}.wav", wav, rate)
        print(f"{i + len(part)}/{len(jobs)}", flush=True)


def look(path):
    """a take without the silence around it, its pitch and timbre, and its longest pause"""
    import librosa
    import numpy as np

    pcm, rate = librosa.load(path, sr=None, mono=True)
    pcm, _ = librosa.effects.trim(pcm, top_db=38)
    loud = librosa.feature.rms(y=pcm, frame_length=1024, hop_length=256)[0]
    on = loud > loud.max() * 0.05
    pause = max((len(run) for run in "".join("x" if o else "." for o in on).split("x")), default=0) * 256 / rate
    f0 = librosa.yin(pcm, fmin=60, fmax=450, sr=rate, frame_length=2048, hop_length=512)
    n = min(len(f0), len(on[::2]))
    f0 = f0[:n][on[::2][:n]]
    mfcc = librosa.feature.mfcc(y=pcm, sr=rate, n_mfcc=16, hop_length=256)[1:, :len(on)][:, on]
    return {"seconds": len(pcm) / rate, "pause": pause, "pitch": float(np.median(f0)), "timbre": np.append(mfcc.mean(axis=1), 12 * np.log2(np.median(f0)))}


def write(take, target):
    import librosa
    import numpy as np

    pcm, rate = librosa.load(take, sr=None, mono=True)
    pcm, _ = librosa.effects.trim(pcm, top_db=38)
    loud = pcm[np.abs(pcm) > 0.01]
    pcm = pcm * (0.11 / max(float(np.sqrt(np.mean(loud**2))), 1e-3))  # every line equally loud
    pcm = np.where(np.abs(pcm) > 0.55, np.sign(pcm) * (0.55 + 0.3 * np.tanh((np.abs(pcm) - 0.55) / 0.3)), pcm)
    # a good phone line: only the lowest and the highest tones are gone
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "f32le", "-ar", str(rate), "-ac", "1", "-i", "-", "-af", "highpass=f=120,lowpass=f=9500",
                    "-map_metadata", "-1", "-fflags", "+bitexact", "-flags:a", "+bitexact", "-c:a", "libvorbis", "-q:a", "3", str(target)],
                   input=pcm.astype("<f4").tobytes(), check=True)


def pick(todo, names, takes, out, again=()):
    from concurrent.futures import ProcessPoolExecutor

    import librosa
    import numpy as np

    every = {n: [takes / f"{n[:-4]}_{t}.wav" for t in (range(TAKES + 1, 100) if n in again else range(1, TAKES + 1))] for n in todo}
    every = {n: [p for p in ps if p.exists()] for n, ps in every.items()}
    if again:
        every = {n: ps for n, ps in every.items() if todo[n][0] in {todo[a][0] for a in again}}
    flat = [p for ps in every.values() for p in ps]
    with ProcessPoolExecutor(6) as pool:
        seen = dict(zip(flat, pool.map(look, flat, chunksize=16)))
    chosen = {}
    for key in dict.fromkeys(k for k, _ in (todo[n] for n in every)):
        mine = [n for n in every if todo[n][0] == key]
        all_ = np.array([seen[p]["timbre"] for n in mine if n not in again for p in every[n]])
        mid, spread = np.median(all_, axis=0), all_.std(axis=0) + 1e-6

        def score(n, p):
            s, pace = seen[p], len(todo[n][1]) / seen[p]["seconds"]
            far = float(np.sqrt(np.mean(((s["timbre"] - mid) / spread) ** 2)))
            return far + 10 * (pace < 5.5 or pace > 24) + 3 * (s["pause"] > 2.2)

        for n in mine:
            chosen[n] = min(every[n], key=lambda p: score(n, p))
            if n in again:
                print(f"{key}: {score(n, chosen[n]):.2f} of {[round(score(n, p), 2) for p in sorted(every[n], key=lambda p: score(n, p))]}  {todo[n][1][:50]}")
            if score(n, chosen[n]) > 1.8:
                print(f"listen: {score(n, chosen[n]):.1f}  {seen[chosen[n]]['pitch']:.0f} Hz (speaker {2 ** (mid[-1] / 12):.0f}) "
                      f"{seen[chosen[n]]['seconds']:.1f} s  {key}: {todo[n][1][:70]}")
        st = [12 * np.log2(seen[chosen[n]]["pitch"]) for n in mine]
        print(f"{key}: pitch {2 ** (np.median(st) / 12):.0f} Hz, spread {np.std(st):.1f} semitones, of all takes {all_[:, -1].std():.1f}")

    out.mkdir(exist_ok=True)
    for n in names:
        write(chosen[n], out / n)
    print("wrote", len(names))


def main():
    folder, what = pathlib.Path(sys.argv[1]), sys.argv[2]
    out = folder / "voice"
    todo = {name: (key, text) for name, key, text in lines(folder)}
    have = {p.name for p in out.glob("*.ogg")}
    unused = sorted(have - todo.keys())
    missing = [n for n in todo if n not in have]
    print(f"{len(todo)} lines, {len(missing)} without a recording, {len(unused)} files not used any more")
    how = directions()
    silent = [t for t in todo.values() if t not in how]
    for key, text in silent:
        print("no direction in dial_voices.txt:", key, text)
    if what == "--check":
        sys.exit(1 if missing or silent else 0)
    if what == "takes":
        again = len(sys.argv) > 6
        make_takes({n: todo[n] for n in listed(todo, sys.argv[5])} if again else todo, sys.argv[3], pathlib.Path(sys.argv[4]),
                   range(TAKES + 1, TAKES + 1 + int(sys.argv[6])) if again else range(1, TAKES + 1))
    elif what == "pick":
        what = sys.argv[4] if len(sys.argv) > 4 else ""
        again = listed(todo, what[1:]) if what.startswith("@") else []
        names = again or ([n for n in todo if re.search(what, todo[n][1])] if what else missing)
        pick(todo, names, pathlib.Path(sys.argv[3]), out, again)


if __name__ == "__main__":
    main()
