"""One voice per person for the recordings of the dial pad (after make_dial_voices.py).

VoiceDesign makes a voice from a description, a slightly different one each time. Voice conversion (Chatterbox, MIT; it adds
an inaudible watermark) keeps how a line is spoken and gives it the voice of one sample, the same for all lines of a person.
dial_voice_takes.txt has the samples ("S|key|take") and the take used for each line (a take = <recording>_<number>).

    <python with chatterbox-tts> tools/unify_dial_voices.py defaults/dial <model folder> <takes folder> [regex of takes]
"""
import pathlib
import re
import sys
import tempfile

import make_dial_voices as voices


def main():
    import soundfile as sf
    import torch
    from chatterbox.vc import ChatterboxVC

    folder, model, takes = pathlib.Path(sys.argv[1]), sys.argv[2], pathlib.Path(sys.argv[3])
    rows = (pathlib.Path(__file__).parent / "dial_voice_takes.txt").read_text(encoding="utf-8").splitlines()
    samples = dict(r.split("|")[1:] for r in rows if r.startswith("S|"))
    take_of = {r.rsplit("_", 1)[0]: r for r in rows if r and r[0] != "#" and not r.startswith("S|")}
    vc = ChatterboxVC.from_local(model, "cuda")
    now = None
    for name, key, text in voices.lines(folder):
        take = take_of.get(name[:-4])
        if not take:
            sys.exit(f"no take chosen for {key}: {text}")
        if len(sys.argv) > 4 and not re.search(sys.argv[4], take):
            continue
        if key != now:
            vc.set_target_voice(str(takes / f"{samples[key]}.wav"))
            now = key
        torch.manual_seed(7)
        with tempfile.TemporaryDirectory() as t:
            wav = pathlib.Path(t) / "line.wav"
            sf.write(wav, vc.generate(str(takes / f"{take}.wav")).squeeze(0).numpy(), vc.sr)
            voices.write(wav, folder / "voice" / name)
        print(take, text, flush=True)


if __name__ == "__main__":
    main()
