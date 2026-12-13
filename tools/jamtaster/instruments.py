"""Stage isolated study stems for benchmark.py. Requires mido and soundfile."""
import argparse
import hashlib
import json
from pathlib import Path

import mido
import soundfile as sf

DATA = Path(__file__).resolve().parents[2] / "datasets"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def events(file, duration):
    t = 0
    for event in mido.MidiFile(file):
        t += event.time
        if t >= duration:
            break
        if event.type == "note_on" and event.velocity:
            yield dict(start=t, midi=event.note, velocity=event.velocity)


def render(folder, source, midi, name, instrument, limit=None):
    samples, sr = sf.read(source, frames=limit or -1, dtype="float32")
    if sr != 44100:
        raise ValueError("Expected 44.1 kHz source")
    wav = folder / (name + ".wav")
    sf.write(wav, samples, sr, subtype="PCM_16")
    duration = len(samples) / sr
    item = dict(id=name, audio=wav.name, sha256=digest(wav), isolated=instrument,
                midi_sha256=digest(midi), original_sha256=digest(source))
    return item, list(events(midi, duration)), duration


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    split = parser.add_mutually_exclusive_group()
    split.add_argument("--holdout", action="store_true")
    split.add_argument("--round4", choices=("development", "evaluation"))
    args = parser.parse_args()
    args.folder.mkdir(parents=True, exist_ok=False)
    items = []
    filo = DATA / "filobass/extracted/FiloBass ISMIR Publication"
    songs = ["All-the-Things-You-Are"] if args.holdout else ["Autumn-Leaves", "C-Jam-Blues", "Four"]
    if args.round4:
        songs = (["Doxy", "Invitation"] if args.round4 == "development" else
                 ["Alone-Together", "Oleo"])
    for song in songs:
        grid = json.loads((filo / "syncpoints" / (song + ".json")).read_bytes())
        end = round(grid[16][1] * 44100)
        item, notes, duration = render(args.folder, filo / "audio_bass_stems" / (song + ".mp3"),
            filo / "midi_fully_aligned" / (song + ".mid"), song, "bass", end)
        # Syncpoints are bar positions only. Interpolating a quarter-note
        # reference here would incorrectly penalize performed timing.
        item.update(bass=notes, downbeats=[time for _, time in grid[:16] if 0 <= time < duration])
        items.append(item)

    groove = DATA / "groove-v1.0.0/groove"
    recordings = (["drummer7/session2/63_soul-motown_148"] if args.holdout else [
            "drummer10/session1/6_jazz-swing_215", "drummer3/session1/4_rock_105",
            "drummer4/session1/4_latin-brazilian_92", "drummer7/session2/79_funk_100"])
    if args.round4:
        recordings = (["drummer1/eval_session/1_funk-groove1_138",
                       "drummer5/eval_session/4_soul-groove4_80"] if args.round4 == "development" else
                      ["drummer8/eval_session/6_hiphop-groove6_87",
                       "drummer8/eval_session/10_soul-groove10_102"])
    for source in recordings:
        wav = groove / (source + "_beat_4-4.wav")
        item, notes, duration = render(args.folder, wav, wav.with_suffix(".mid"), wav.stem, "drums")
        bpm = int(source.split("_")[-1])
        beats = [i * 60 / bpm for i in range(round(duration * bpm / 60))]
        item.update(beats=beats, downbeats=beats[::4], bpm=bpm, signature="4/4", pulses=4,
                    percussion=notes)
        items.append(item)
    if args.round4:
        from benchmark import mdb
        for name in (["Grunge", "LatinJazz"] if args.round4 == "development" else ["SpeedMetal", "CoolJazz"]):
            case = mdb(name)
            audio = case["audio"].parent.parent / "drum_only" / (case["id"] + "_Drum.wav")
            samples, sr = sf.read(audio, dtype="float32")
            if sr != 44100 or len(samples) != sf.info(case["audio"]).frames:
                raise ValueError("Unmatched MDB recording")
            out = args.folder / audio.name
            sf.write(out, samples, sr, subtype="PCM_16")
            items.append(dict(case, audio=out.name, isolated="drums", sha256=digest(out),
                              original_sha256=digest(audio), mix_sha256=digest(case["audio"])))
    (args.folder / "instruments.json").write_text(json.dumps(items, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
