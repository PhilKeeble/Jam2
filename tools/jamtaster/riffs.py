"""Local eight-bar riff controls. Labels describe harmony across a bar."""
import hashlib
import json
from pathlib import Path
import sys

import numpy as np
import soundfile as sf

ROOTS = "C C# D D# E F F# G G# A A# B".split()


def generate(folder, evaluation):
    folder.mkdir(exist_ok=False)
    cases = []
    # A repeated low pedal, a picked arpeggio, passing notes and an actual
    # change of quality on the same root. Never infer the reference from audio.
    for index, kind in enumerate(("fifths", "broken", "passing", "changing")):
        rate = 48000 if evaluation else 44100
        bpm = (156, 87, 110, 138)[index] if evaluation else (120, 96, 144, 108)[index]
        rng = np.random.default_rng(233 + index + 13 * evaluation)
        base = (35 if evaluation else 38) + (0 if index == 0 else 5)
        roots = [0, 3, 5, 7, 0, 3, 10, 5] if evaluation else [0, 5, 3, 10, 0, 5, 7, 3]
        bar = rate * 240 / bpm
        samples = np.zeros(round(8 * bar))
        chords = []
        for i, shift in enumerate(roots):
            root = base + (shift if kind != "changing" else 5 * (i // 4))
            minor = (i % 2 == 1) if kind == "changing" else shift in (0, 5, 7)
            third = 3 if minor else 4
            suffix = "5" if kind == "fifths" else ("m" if minor else "")
            chords.append(dict(start=i * bar / rate, end=(i + 1) * bar / rate, label=ROOTS[root % 12] + suffix))
            pattern = [[0, 7, 12], [0], [0], [7], [0, 7, 12], [0], [0], [12]]
            if kind == "broken":
                pattern = [[0], [7], [12], [12 + third], [7], [12], [12 + third], [19]]
            if kind in ("passing", "changing"):
                pattern = [[0, 7, 12 + third], [0], [12 + third], [14], [0, 7, 12 + third], [7], [12], [11]]
            for step, notes in enumerate(pattern):
                start = round((i + step / 8) * bar)
                stop = min(round((i + 1) * bar), start + round(bar * (.44 if kind == "broken" else .123)))
                t = np.arange(stop - start) / rate
                envelope = (1 - np.exp(-t * 900)) * np.exp(-t * (2 if kind == "broken" else 9))
                envelope *= np.minimum(1., (len(t) - np.arange(len(t))) / (.009 * rate))
                for note in notes:
                    hz = 440 * 2 ** ((root + note - 69 + rng.uniform(-.035, .035)) / 12)
                    for h in range(1, 8):
                        phase = 2 * np.pi * hz * h * t + rng.uniform(0, 2 * np.pi)
                        samples[start:stop] += envelope * np.sin(phase) / h ** 1.5
        if kind in ("passing", "fifths"):
            samples = np.tanh(samples * (1.6 if evaluation else 2.2))
        wav = folder / (kind + ".wav")
        sf.write(wav, .8 * samples / np.max(np.abs(samples)), rate)
        beats = [i * 60 / bpm for i in range(32)]
        cases.append(dict(id=kind, audio=wav.name, sha256=hashlib.sha256(wav.read_bytes()).hexdigest(),
                          bpm=bpm, beats=beats, downbeats=beats[::4], pulses=4, sections=[], chords=chords))
    (folder / "reference.json").write_text(json.dumps(cases, indent=2), encoding="utf-8")


if __name__ == "__main__":
    for group in ("development", "evaluation"):
        generate(Path(sys.argv[1]) / group, group == "evaluation")
