"""Prepare local references and run the staged worker. Native CTest scores the results."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time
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


def arrangement(a, b, output, name="pop-funk-pop"):
    """Concatenate complete Jam2 renders with sample-accurate change times."""
    audio = output / (name + ".wav")
    result = dict(a, id=audio.stem, audio=audio, beats=[], downbeats=[], chords=[], sections=[])
    if (a["bpm"], a["signature"]) != (b["bpm"], b["signature"]):
        for key in ("bpm", "signature", "pulses"):
            del result[key]
        result["signature_changes"] = []
    with wave.open(str(audio), "wb") as dest:
        for i, part in enumerate([a, b, a]):
            with wave.open(str(part["audio"])) as src:
                if i == 0:
                    dest.setparams(src.getparams())
                elif dest.getparams()[:3] != src.getparams()[:3]:
                    raise ValueError("Incompatible audio")
                offset = dest.tell() / dest.getframerate()
                if "signature_changes" in result:
                    result["signature_changes"].append(dict(start=offset, pulses=part["pulses"],
                                                            bpm=part["bpm"], signature=part["signature"]))
                if i and a["id"] != b["id"]:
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


def eight_bars(track, output):
    """Crop by the accompaniment grid, never by predictions from the worker."""
    case = guitar(track)
    name = case["id"] + "-8bars"
    stop = case["downbeats"][8]
    audio = output / (name + ".wav")
    with wave.open(str(case["audio"])) as source, wave.open(str(audio), "wb") as dest:
        count = round(stop * source.getframerate())
        if case["beats"][0] != 0 or count > source.getnframes():
            raise ValueError(f"Invalid excerpt bounds for {track}")
        dest.setparams(source.getparams())
        dest.writeframes(source.readframes(count))
    return dict(case, id=name, audio=audio, sections=[],
                beats=[t for t in case["beats"] if t < stop],
                downbeats=case["downbeats"][:8],
                chords=[dict(c, end=min(c["end"], stop)) for c in case["chords"] if c["start"] < stop])


def references(args, output):
    if args.short:
        for track in ["01_Rock1-130-A", "02_SS1-68-E", "03_Funk2-108-Eb",
                      "04_Jazz1-130-D", "02_BN2-131-B", "01_Jazz2-187-F#"]:
            yield eight_bars(track, output)
        return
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

    if args.round4:
        evaluation = args.round4 == "evaluation"
        # Freeze these choices before inspecting scores. GuitarSet may repeat
        # compositions across performers, so count distinct recordings only.
        forms = (["punk-16", "jpop-rock-18", "bossa-abac-32", "minor-blues-12-8",
                  "jazz-blues-12", "country-pop-16"] if evaluation else
                 ["rock-blues-12-8", "punk-8", "country-12", "soul-12-8",
                  "bebop-blues-12", "modal-atmospheric-20"])
        pairs = ([("house-32", "country-16"), ("modal-atmospheric-12", "modal-atmospheric-16"),
                  ("trap-24", "trap-24")] if evaluation else
                 [("jpop-idol-16", "jpop-rock-24"), ("modal-groove-8", "bossa-aaba-32"),
                  ("boombap-12", "boombap-12")])
        for form in forms:
            yield render(form)
        for first, second in pairs:
            yield arrangement(render(first), render(second), output, first + "_" + second)
        for name in (["SpeedMetal", "CoolJazz"] if evaluation else ["Grunge", "LatinJazz"]):
            yield mdb(name)
        return
    if args.guitar4:
        tracks = (["04_SS3-84-Bb", "05_Funk3-98-A", "04_Rock3-117-Bb", "05_Jazz2-110-Bb",
                   "04_BN2-166-Ab", "05_Rock1-90-C#"] if args.guitar4 == "evaluation" else
                  ["00_Rock2-85-F", "01_Jazz3-137-Eb", "00_SS2-107-Ab", "01_BN1-147-Gb",
                   "00_Funk2-119-G", "01_Rock3-148-C"])
        for track in tracks:
            yield eight_bars(track, output)
        return
    if args.changes or args.unseen_changes:
        # The joins are changes of material, irrespective of song form.
        # Include a repeated performance with no change and a change of
        # groove at constant pulse. Use different renders on either split.
        pairs = ([("rock-riff-12", "fusion-10"), ("rock-riff-16", "metal-contrast-18"),
                  ("techno-16", "blues-12"), ("soul-16", "soul-16")]
                 if args.changes else
                 [("techno-32", "techno-odd-15"), ("reggae-16", "boombap-odd-15"),
                  ("boombap-16", "rnb-12-8"), ("blues-16", "blues-16")])
        for first, second in pairs:
            yield arrangement(render(first), render(second), output, first + "_" + second)
        if args.unseen_changes:
            for track in ["04_Rock2-142-D", "04_BN3-119-G", "04_Jazz3-137-Eb"]:
                yield guitar(track)
        return
    if args.transitions:
        yield arrangement(render("pop-loop-16"), render("jazz-waltz-24"), output, "pop-waltz-pop")
        yield arrangement(render("pop-loop-16"), render("pop-loop-16"), output, "pop-repeat")
        return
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


def reuse_stems(previous, output, run):
    old = json.loads((previous / "references.json").read_bytes())
    for index in range(4):
        key = f"htdemucs_ft_{index}.onnx"
        if old["models"][key] != run["models"][key]:
            raise ValueError(f"Changed separation model: {key}")
    for item in run["cases"]:
        path = Path("analysis/sources") / item["sha256"]
        info = json.loads((previous / path / "stems.json").read_bytes())
        if info["source_sha256"] != item["sha256"]:
            raise ValueError(f"Wrong stems for {item['id']}")
        dest = output / path / "stems"
        dest.mkdir(parents=True)
        for name in ["drums.wav", "bass.wav", "other.wav", "vocals.wav"]:
            shutil.copyfile(previous / path / "stems" / name, dest / name)
    run["options"]["reuse_stems"] = True
    run["stems_from"] = str(previous.resolve())


def isolated_stems(output, run):
    for case in run["cases"]:
        instrument = case.get("isolated")
        if instrument not in ("bass", "drums"):
            raise ValueError("Only isolated study recordings can bypass separation")
        dest = output / "analysis/sources" / case["sha256"] / "stems"
        dest.mkdir(parents=True)
        with wave.open(case["audio"]) as source:
            for lane in ["bass", "drums", "other", "vocals"]:
                path = dest / (lane + ".wav")
                if lane == instrument:
                    shutil.copyfile(case["audio"], path)
                else:
                    with wave.open(str(path), "wb") as silence:
                        silence.setparams(source.getparams())
                        silence.writeframes(bytes(source.getnframes() * source.getsampwidth() * source.getnchannels()))
    run["options"]["reuse_stems"] = True
    run["isolated"] = True


def quick_chords(output, previous, settings):
    """Produce a native scorer experiment using only the quick worker path."""
    source = json.loads((previous / "references.json").read_bytes())
    result = dict(original=True, cases=[], worker=digest(WORKER), options=settings)
    for i, item in enumerate(source["cases"]):
        if "chords" not in item:
            continue
        audio = Path(item["audio"])
        if digest(audio) != item["sha256"]:
            raise ValueError("Changed original WAV")
        request = dict(protocol=1, action="detect_chords", input_path=str(audio),
                       project_root=str(output), options=settings)
        times = []
        folder = output / "analysis/sources" / item["sha256"]
        for tag in [str(i), f"{i}-cached"]:
            start = time.perf_counter()
            if analyse(output, tag, request):
                raise RuntimeError(f"Quick worker failed on {item['id']}")
            times.append(time.perf_counter() - start)
        if (folder / "stems").exists() or (folder / "analysis.json").exists():
            raise RuntimeError("Unexpected full analysis during quick preview")
        quick = json.loads((folder / "quick-chords.json").read_bytes())
        if quick["source_sha256"] != item["sha256"]:
            raise ValueError("Mismatched quick result")
        result["cases"].append(dict(id=item["id"], input_sha256=item["sha256"],
            sha256=item["sha256"], cold=times[0], cached=times[1], predictions={"quick": quick}))
        print(item["id"], quick["device"], *times, flush=True)
    if not result["cases"]:
        raise ValueError("No chord references")
    (output / "predictions.json").write_text(json.dumps(result, indent=2), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="New directory for this run")
    parser.add_argument("--corpus", type=Path, default=ROOT / "artifacts/articulation-all-profiles-audio")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--holdout", action="store_true")
    group.add_argument("--changes", action="store_true", help="Abrupt musical contrast and repetition")
    group.add_argument("--unseen-changes", action="store_true", help="Reserved contrasts and guitar tracks")
    group.add_argument("--transitions", action="store_true", help="Meter change and no-change controls")
    group.add_argument("--round4", choices=("development", "evaluation"), help="Fresh arrangements and styles")
    group.add_argument("--guitar4", choices=("development", "evaluation"), help="Additional eight-bar performances")
    group.add_argument("--short", action="store_true", help="Eight-bar solo guitar excerpts")
    group.add_argument("--private", type=Path, help="Local aligned reference JSON")
    group.add_argument("--quick-from", type=Path, help="Measure quick chords against a scored run")
    device = parser.add_mutually_exclusive_group()
    device.add_argument("--cpu", action="store_true")
    device.add_argument("--defaults", action="store_true", help="Use app defaults for device and threads")
    parser.add_argument("--reuse-stems-from", type=Path, help="Copy matching separation outputs for iteration")
    parser.add_argument("--prepare-only", action="store_true")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    settings = {} if args.defaults else dict(threads=4, directml=not args.cpu, seed=0)
    if args.quick_from:
        quick_chords(output, args.quick_from, settings)
        return
    cases = list(references(args, output))
    if not cases or len({c["id"] for c in cases}) != len(cases):
        raise ValueError("Missing or duplicate cases")
    for case in cases:
        case["sha256"] = digest(case["audio"])
        case["audio"] = str(case["audio"].resolve())
    run = dict(cases=cases, options=settings, worker=digest(WORKER),
               models={f.name: digest(f) for f in sorted((COMPONENT / "models").glob("*.onnx"))})
    if any(case.get("isolated") for case in cases):
        isolated_stems(output, run)
    elif args.reuse_stems_from:
        reuse_stems(args.reuse_stems_from, output, run)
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
