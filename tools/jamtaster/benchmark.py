"""Prepare local references and run the staged worker. Native CTest scores the results."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import wave

ROOT = Path(__file__).resolve().parents[2]
DATA = ROOT / "datasets"
COMPONENT = ROOT / "release/components/jamtaster"
WORKER = (ROOT / "release/Jam2.app/Contents/Helpers/jamtaster-worker" if sys.platform == "darwin"
          else COMPONENT / "jamtaster-worker.exe")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def jam2(sample, corpus):
    recipe = sample["recipe"]
    audio = corpus / sample["audio_mix"]
    units = recipe["time"]["tempo_pulse_units"]
    n = recipe["beats_per_bar"]
    bpm = recipe["bpm"]
    if n % units:
        raise ValueError("Non-integral pulses per bar")
    pulses = n // units
    count = pulses * recipe["bars"]
    end = count * 60 / bpm
    with wave.open(str(audio)) as stream:
        if abs(stream.getnframes() / stream.getframerate() - end) > .001:
            raise ValueError(f"Truncated or mismatched render: {audio}")
    beats = [i * 60 / bpm for i in range(count)]
    changes = []
    for entry in recipe["progression"]["final_chord_plan"]:
        position, label = entry.split()
        bar, beat = map(int, position.split(":"))
        changes.append((((bar - 1) * n + beat - 1) * 60 / (units * bpm), label))
    if not changes or changes[0][0] != 0:
        raise ValueError(f"Incomplete chord plan: {audio}")
    chords = [{"start": t, "end": stop, "label": label}
              for (t, label), (stop, _) in zip(changes, changes[1:] + [(end, "")])]
    return dict(id=sample["id"], source="Jam2", audio=audio, bpm=bpm,
                signature=f"{n}/{recipe['time']['denominator']}", pulses=pulses,
                beats=beats, downbeats=beats[::pulses], chords=chords)


def arrangement(a, b, output):
    """Known splice boundaries between two different Jam2 grooves at the same tempo."""
    if (a["bpm"], a["signature"]) != (b["bpm"], b["signature"]):
        raise ValueError("Incompatible arrangement")
    audio = output / "pop-funk-pop.wav"
    result = dict(a, id=audio.stem, audio=audio, beats=[], downbeats=[], chords=[], sections=[])
    with wave.open(str(audio), "wb") as dest:
        for i, part in enumerate([a, b, a]):
            with wave.open(str(part["audio"])) as src:
                if i == 0:
                    dest.setparams(src.getparams())
                elif dest.getparams()[:3] != src.getparams()[:3]:
                    raise ValueError("Incompatible audio")
                offset = dest.tell() / dest.getframerate()
                if i:
                    result["sections"].append(offset)
                for key in ["beats", "downbeats"]:
                    result[key].extend(offset + t for t in part[key])
                result["chords"].extend(dict(c, start=c["start"] + offset, end=c["end"] + offset)
                                        for c in part["chords"])
                dest.writeframes(src.readframes(src.getnframes()))
    return result


def mdb(name):
    root = DATA / "mdb-drums/MDB Drums"
    track = "MusicDelta_" + name
    beats = (root / "annotations/beats" / (track + "_MIX.beats")).read_text().splitlines()
    events = [(float(t), int(pos)) for t, pos in map(str.split, beats)]
    hits = (root / "annotations/class" / (track + "_class.txt")).read_text().splitlines()
    drums = [(float(t), lane) for t, lane in map(str.split, hits)]
    return dict(id=track, source="MDB", audio=root / "audio/full_mix" / (track + "_MIX.wav"),
                beats=[t for t, _ in events], downbeats=[t for t, pos in events if pos == 1],
                kick=[t for t, lane in drums if lane == "KD"],
                snare=[t for t, lane in drums if lane == "SD"])


def guitar(track):
    root = DATA / "guitarset/extracted/GuitarSet"
    name = track + "_comp"
    annotations = json.loads((root / "annotation" / (name + ".jams")).read_bytes())["annotations"]
    beats, = [a["data"] for a in annotations if a["namespace"] == "beat_position"]
    tempo, = [a["data"][0]["value"] for a in annotations if a["namespace"] == "tempo"]
    played, = [a["data"] for a in annotations if a["namespace"] == "chord"
               and "manual verification" in a["annotation_metadata"]["data_source"]]
    chords = [dict(start=c["time"], end=c["time"] + c["duration"], label=c["value"])
              for c in played]
    return dict(id=name, source="GuitarSet", audio=root / "audio/audio_mic" / (name + "_mic.wav"),
                bpm=tempo, pulses=beats[0]["value"]["num_beats"],
                beats=[b["time"] for b in beats],
                downbeats=[b["time"] for b in beats if b["value"]["position"] == 1],
                chords=chords)


def references(args, output):
    if args.private:
        for item in json.loads(args.private.read_bytes()):
            audio = (args.private.parent / item["audio"]).resolve()
            if item["sha256"] != digest(audio):
                raise ValueError(f"Wrong recording for {item['id']}")
            yield dict(item, audio=audio, source="private")
        return
    samples = json.loads((args.corpus / "full-form-corpus.json").read_bytes())["samples"]
    renders = {s["form_id"]: s for s in samples if s["audio_mix"] and
               s["requested_complexity"] == 4 and s["sample_index"] == 0}

    def render(form):
        return jam2(renders[form], args.corpus)

    if args.holdout:
        yield render("fusion-14")
        yield render("country-waltz-24")
        yield mdb("SwingJazz")
        yield guitar("05_Funk3-112-C#")
        return
    for form in ["house-16", "pop-loop-6-8", "rock-riff-10", "jazz-waltz-24", "jazz-aaba-32"]:
        yield render(form)
    yield arrangement(render("pop-loop-16"), render("funk-8"), output)
    for name in ["Reggae", "BebopJazz", "FusionJazz"]:
        yield mdb(name)
    for track in ["00_Jazz2-110-Bb", "00_Jazz3-150-C", "00_BN1-129-Eb"]:
        yield guitar(track)


def analyse(output, tag, request):
    path = output / f"request-{tag}.json"
    path.write_text(json.dumps(request), encoding="utf-8")
    with (output / f"worker-{tag}.log").open("wb") as log:
        return subprocess.run([WORKER, "worker", "--request", path, "--models", COMPONENT / "models"],
                              stdout=log, stderr=subprocess.STDOUT).returncode


def retry_export(output, i):
    """Keep the original failure visible even when we recover analysis.json."""
    log = (output / f"worker-{i}.log").read_bytes()
    if b"phrase stretch beat boundary is unavailable" not in log:
        return False
    request = json.loads((output / f"request-{i}.json").read_bytes())
    request["options"]["no_time_stretch"] = True
    return analyse(output, f"{i}-unstretched", request) == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="New directory for this run")
    parser.add_argument("--corpus", type=Path, default=ROOT / "artifacts/articulation-all-profiles-audio")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--holdout", action="store_true")
    group.add_argument("--private", type=Path, help="Local aligned reference JSON")
    parser.add_argument("--cpu", action="store_true")
    parser.add_argument("--prepare-only", action="store_true")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    cases = list(references(args, output))
    if not cases or len({c["id"] for c in cases}) != len(cases):
        raise ValueError("Missing or duplicate cases")
    for case in cases:
        case["sha256"] = digest(case["audio"])
        case["audio"] = str(case["audio"].resolve())
    settings = dict(threads=4, directml=not args.cpu, seed=0)
    run = dict(cases=cases, options=settings, worker=digest(WORKER),
               models={f.name: digest(f) for f in sorted((COMPONENT / "models").glob("*.onnx"))})
    (output / "references.json").write_text(json.dumps(run, indent=2), encoding="utf-8")
    if args.prepare_only:
        return
    failed = []
    for i, case in enumerate(cases):
        print(i + 1, case["id"], flush=True)
        request = dict(protocol=1, action="analyze_all", project_root=str(output),
                       input_path=case["audio"], display_name="benchmark", force=True, options=settings)
        if analyse(output, i, request):
            failed.append(case["id"])
            if retry_export(output, i):
                print("Analysis recovered with time stretching disabled.", flush=True)
    if failed:
        raise SystemExit(f"Worker failed for {failed}. See worker logs.")


if __name__ == "__main__":
    main()
