"""Local full-analysis cases with measured joins, returns and negative controls."""
import argparse
import json
import wave
from pathlib import Path

from benchmark import ROOT, digest, guitar, jam2


def join(folder, name, parts):
    path = folder / (name + ".wav")
    item = dict(id=name, audio=str(path), sections=[], signature_changes=[],
                beats=[], downbeats=[], chords=[])
    with wave.open(str(path), "wb") as dest:
        for i, (family, part) in enumerate(parts):
            with wave.open(str(part["audio"])) as src:
                if not i:
                    dest.setparams(src.getparams())
                elif dest.getparams()[:3] != src.getparams()[:3]:
                    raise ValueError("Incompatible audio")
                start = dest.tell() / dest.getframerate()
                if i and family != parts[i-1][0]:
                    item["sections"].append(start)
                item["signature_changes"].append(dict(start=start, pulses=part["pulses"], bpm=part["bpm"]))
                for key in ("beats", "downbeats"):
                    item[key].extend(start+t for t in part[key])
                item["chords"].extend(dict(c, start=start+c["start"], end=start+c["end"])
                                      for c in part["chords"])
                dest.writeframes(src.readframes(src.getnframes()))
    if len({(r["bpm"], r["pulses"]) for r in item["signature_changes"]}) == 1:
        item.update(bpm=parts[0][1]["bpm"], pulses=parts[0][1]["pulses"])
    item["sha256"] = digest(path)
    return item


def cases(folder, reserved):
    root = ROOT / "artifacts/jamtasting" / ("r6-render" if reserved else "r5-render-dev")
    samples = json.loads((root / "full-form-corpus.json").read_bytes())["samples"]
    forms = {s["form_id"]: jam2(s, root) for s in samples if s["audio_mix"]}
    plans = ([
        ("rock-riff-16", "fusion-10", "rock-riff-16", "fusion-14", "rock-riff-16"),
        ("house-16", "techno-odd-15", "house-16", "country-waltz-24", "house-16"),
        ("funk-16", "boombap-odd-15", "funk-16"),
        ("modal-groove-10", "metal-contrast-18", "country-16"),
        ("soul-16",)*3,
    ] if reserved else [
        ("rock-riff-12", "fusion-10", "rock-riff-12", "jazz-waltz-24", "rock-riff-12"),
        ("house-16", "fusion-14", "house-16", "techno-odd-15", "house-16"),
        ("reggae-16", "boombap-odd-15", "reggae-16"),
        ("modal-groove-16", "country-waltz-24", "funk-16"),
        ("rock-riff-16",)*3,
    ])
    for i, plan in enumerate(plans):
        yield join(folder, "arrangement-"+str(i), [(f,forms[f]) for f in plan])
    # Real takes with different fingerings. A player switch on the same
    # backing is a negative control. Do not transfer the reference labels.
    pairs = [("BN3-119-G", "Rock2-142-D"), ("Jazz2-110-Bb", "Jazz2-110-Bb")]
    for i, (a,b) in enumerate(pairs):
        parts = [(f, guitar(f"{j:02}_{f}")) for f,j in zip([a,b,a], (3,4,5) if reserved else (0,1,2))]
        yield join(folder, "performances-"+str(i), parts)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("folder", type=Path)
    parser.add_argument("--reserved", action="store_true")
    args = parser.parse_args()
    folder = args.folder.resolve()
    folder.mkdir(exist_ok=False, parents=True)
    entries = list(cases(folder, args.reserved))
    (folder / "private.json").write_text(json.dumps(entries), encoding="utf8")
