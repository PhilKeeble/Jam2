"""Freeze rhythm references locally, independent of the selected decoder."""
import argparse
import json
import wave
from pathlib import Path

from benchmark import DATA, ROOT, arrangement, digest, eight_bars, guitar, jam2, mdb


def cases(output, evaluation):
    corpus = ROOT / "artifacts/jamtasting" / ("r5-render-eval" if evaluation else "r5-render-dev")
    samples = json.loads((corpus / "full-form-corpus.json").read_bytes())["samples"]
    renders = {s["form_id"]: s for s in samples if s["audio_mix"] and
               s["requested_complexity"] == 4 and s["sample_index"] == 0}

    def render(form):
        return jam2(renders[form], corpus)

    forms = (["modal-groove-10", "country-waltz-24", "metal-contrast-18", "punk-16",
              "minor-blues-12-8", "jazz-abac-32", "house-32", "country-12"] if evaluation else
             ["rock-riff-10", "jazz-waltz-24", "fusion-14", "punk-12",
              "rock-blues-12-8", "bebop-20", "house-16", "bossa-18"])
    pairs = ([("modal-groove-16", "rock-riff-10"), ("techno-32", "fusion-14"),
              ("country-16", "country-waltz-24"), ("reggae-steppers-12", "bossa-abac-32"),
              ("bebop-32", "bebop-20"), ("trap-16", "trap-16")] if evaluation else
             [("rock-riff-12", "fusion-10"), ("house-16", "fusion-14"),
              ("jazz-aaba-32", "jazz-waltz-24"), ("reggae-16", "boombap-odd-15"),
              ("jpop-idol-16", "jpop-rock-24"), ("funk-8", "funk-8")])
    for form in forms:
        yield render(form)
    for a, b in pairs:
        yield arrangement(render(a), render(b), output, a + "_" + b)
    for track in (["Rockabilly", "FreeJazz", "Zeppelin", "Disco", "Britpop"] if evaluation else
                  ["80sRock", "Hendrix", "FunkJazz", "Gospel", "ModalJazz"]):
        yield mdb(track)
    for track in (["03_BN3-154-E", "03_Funk3-112-C#", "03_Jazz1-130-D"] if evaluation else
                  ["02_BN2-166-Ab", "02_Funk1-114-Ab", "02_Jazz1-200-B"]):
        yield eight_bars(track, output)


def confirmation(output):
    corpus = ROOT / "artifacts/jamtasting/r5-render-confirm"
    samples = json.loads((corpus / "full-form-corpus.json").read_bytes())["samples"]
    renders = {s["form_id"]: jam2(s, corpus) for s in samples if s["audio_mix"]}
    yield from renders.values()
    for a, b in [("rock-riff-16", "fusion-10"), ("house-32", "techno-odd-15"),
                 ("pop-sectional-24", "country-waltz-24"), ("reggae-24", "funk-minor-10"),
                 ("metal-riff-12", "metal-contrast-18"), ("jazz-abac-32", "fusion-14"),
                 ("boombap-16", "boombap-16"), ("jpop-rock-24", "jpop-rock-24")]:
        yield arrangement(renders[a], renders[b], output, a + "_" + b)
    for track in ["Beatles", "Country1", "Rock", "Shadows"]:
        yield mdb(track)
    for track in [
        "00_BN3-119-G", "00_Rock1-90-C#", "00_SS1-100-C#", "00_SS3-84-Bb",
        "00_SS3-98-C", "01_BN3-154-E", "01_Jazz2-110-Bb", "01_Rock2-142-D",
        "01_Rock2-85-F", "02_Jazz2-187-F#", "02_Rock2-85-F", "03_Jazz3-137-Eb",
        "03_Rock1-130-A", "03_SS1-68-E", "04_Jazz2-187-F#", "04_Jazz3-150-C",
        "04_SS1-68-E", "05_SS1-68-E", "05_SS3-98-C",
    ]:
        yield eight_bars(track, output)


def last_eight(output):
    # Six performances were already scored in full in an earlier round.
    used = {"00_Jazz2-110-Bb", "00_Jazz3-150-C", "04_BN3-119-G",
            "04_Jazz3-137-Eb", "04_Rock2-142-D", "05_Funk3-112-C#"}
    annotations = DATA / "guitarset/extracted/GuitarSet/annotation"
    for path in sorted(annotations.glob("*_comp.jams")):
        name = path.stem.removesuffix("_comp")
        if name in used:
            continue
        item = guitar(name)
        if len(item["downbeats"]) != 16:
            continue
        offset = item["downbeats"][8]
        target = output / (path.stem + "-tail.wav")
        with wave.open(str(item["audio"])) as source, wave.open(str(target), "wb") as dest:
            start = round(offset * source.getframerate())
            source.setpos(start)
            dest.setparams(source.getparams())
            dest.writeframes(source.readframes(source.getnframes() - start))
        yield dict(id=target.stem, source=item["source"], audio=target,
                   bpm=item["bpm"], pulses=item["pulses"],
                   beats=[t - offset for t in item["beats"] if t >= offset],
                   downbeats=[t - offset for t in item["downbeats"][8:]])


def report(output):
    rows = json.loads((output / "rhythm.json").read_bytes())["cases"]
    print(f"{len(rows)} inputs, {sum(row['seconds'] for row in rows):.1f} s")
    for key in ("features", "beat", "explore", "decoding"):
        print(f"{key} {sum(row[key + '_seconds'] for row in rows):.3f} s")
    if "tried" in rows[0]:
        tried = [r for r in rows if r["tried"]]
        seconds = sum(row["explore_seconds"] for row in tried)
        print(f"Second grid checked on {len(tried)}, selected on {sum(r['selected'] for r in tried)}, "
              f"{seconds:.3f} s of measured Explore inference on those inputs")

    def events(data, name):
        return tuple(sum(item[name][k] for item in data if name in item)
                     for k in ("matched", "predicted", "expected"))

    def score(data, name):
        hit, predicted, expected = events(data, name)
        return f"{200*hit/(predicted+expected):.2f}" if predicted+expected else "-"

    print("method beat_F1 downbeat_F1 complete_bars_% BPM pulses changes_hit/predicted/expected")
    for key, value in rows[0].items():
        if not isinstance(value, dict) or "beats" not in value:
            continue
        data = [r[key] for r in rows]
        bars = sum(x["bars"] for x in data)
        complete = sum(x["complete"] for x in data)
        changes = "/".join(map(str, events(data, "region_changes")))
        counts = []
        for field, tolerance in (("bpm", 1), ("pulses", 0)):
            good = [abs(r[key]["detected_" + field] - r[field]) <= tolerance for r in rows if field in r]
            counts.append(f"{sum(good)}/{len(good)}")
        print(key, score(data, "beats"), score(data, "downbeats"),
              f"{100*complete/bars:.2f}" if bars else "-", *counts, changes)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--evaluation", action="store_true")
    group.add_argument("--confirmation", action="store_true")
    parser.add_argument("--scenario", action="store_true", help="Write the Jam2 render scenario to output")
    group.add_argument("--from-runs", type=Path, nargs="+")
    group.add_argument("--last-eight", action="store_true", help="Second halves of 16-bar accompaniments")
    parser.add_argument("--summary", action="store_true", help="Summarize an existing rhythm.json directory")
    args = parser.parse_args()
    output = args.output.resolve()
    if args.summary:
        report(output)
        return
    if args.scenario:
        split = "confirm" if args.confirmation else "eval" if args.evaluation else "dev"
        scenario = json.loads((ROOT / "tools/scenarios/jamtaster-reference-corpus.json").read_bytes())
        scenario.update(run_id="r5-" + split, artifacts={"root": "r5-render-" + split})
        with output.open("x", encoding="utf-8") as stream:
            json.dump(scenario, stream, indent=2)
        return
    output.mkdir(parents=True, exist_ok=False)
    items = []
    if args.from_runs:
        for run in args.from_runs:
            items.extend(json.loads((run / "references.json").read_bytes())["cases"])
    elif args.last_eight:
        items = list(last_eight(output))
    elif args.confirmation:
        items = list(confirmation(output))
    else:
        items = list(cases(output, args.evaluation))
    if not items:
        raise ValueError("No reference audio found")
    seen = set()
    for item in items:
        key = digest(Path(item["audio"]))
        if item.get("sha256", key) != key or key in seen:
            raise ValueError("Duplicate or mismatched audio " + item["id"])
        seen.add(key)
        item["sha256"] = key
    (output / "references.json").write_text(
        json.dumps(dict(cases=items), default=str, indent=2), encoding="utf-8")
    print(len(items), output)


if __name__ == "__main__":
    main()
