"""Generate isolated voicing checks with known chord tones and times."""
from pathlib import Path
import json
import hashlib
import sys
import numpy as np
import soundfile as sf

# Semitones relative to the lowest root, independent of the recognition code.
VOICINGS = {
    "": [0, 7, 12, 16, 19], "m": [0, 7, 12, 15, 19], "5": [0, 7, 12],
    "7": [0, 7, 10, 16], "m7": [0, 7, 10, 15], "maj7": [0, 7, 11, 16],
    "sus2": [0, 7, 12, 14, 19], "sus4": [0, 7, 12, 17, 19],
    "9": [0, 4, 10, 14, 19], "m9": [0, 3, 10, 14, 19],
    "maj9": [0, 4, 11, 14, 19], "add9": [0, 7, 12, 14, 16],
    "7sus4": [0, 7, 10, 17], "m7b5": [0, 6, 10, 15],
    "dim7": [0, 6, 9, 15], "7#9": [0, 4, 10, 15],
}
ROOTS = "C C# D D# E F F# G G# A A# B".split()


def generate(folder):
    folder.mkdir()
    references = []
    for variant in range(8):
        rng = np.random.default_rng(101+variant)
        rate = 48000 if variant >= 4 else 44100
        length = 2 if variant < 2 else 2.5
        samples = int(rate*length)
        audio = np.zeros(samples*8)
        chords = []
        for i, suffix in enumerate(list(VOICINGS)[8*(variant%2):8*(variant%2+1)]):
            root = 40+(i*5+variant*3+(1 if variant>=4 else 0))%12
            label = ROOTS[root%12]+suffix
            chords.append(dict(start=i*length, end=(i+1)*length, label=label))
            intervals = VOICINGS[suffix]
            if variant >= 4:
                # The later set varies string order, loudness and tuning.
                intervals = [intervals[0], *reversed(intervals[1:])]
            for j, interval in enumerate(intervals):
                offset = round(rate*j*(.012 if variant < 2 else .047))
                t = np.arange(samples-offset)/rate
                hz = 440*2**((root+interval-69+rng.uniform(-.025,.025))/12)
                env = (1-np.exp(-t*500))*np.exp(-t*(1.4 if variant < 2 else .7))
                env *= np.minimum(1., (len(t)-np.arange(len(t)))/(.03*rate))
                if variant >= 4:
                    hz *= 2**((.07 if variant < 6 else -.08)/12)
                    env *= rng.uniform(.8, 1.2)
                for k in range(1, 7):
                    tone = np.sin(2*np.pi*hz*k*t+rng.uniform(0, 2*np.pi))
                    audio[i*samples+offset:(i+1)*samples] += env*tone*np.exp(-.2*k*t)/k**1.3
        name = f"voicing-{variant}"
        wav = folder/(name+".wav")
        sf.write(wav, audio/np.max(np.abs(audio))*.8, rate)
        references.append(dict(id=name, audio=wav.name, sha256=hashlib.sha256(wav.read_bytes()).hexdigest(),
                               chords=chords))
    (folder/"reference.json").write_text(json.dumps(references, indent=2))


if __name__ == "__main__":
    generate(Path(sys.argv[1]))
