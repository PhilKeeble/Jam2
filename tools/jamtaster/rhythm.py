"""Freeze rhythm references locally, independent of the selected decoder."""
import argparse
import json
from pathlib import Path

from benchmark import ROOT, arrangement, digest, eight_bars, jam2, mdb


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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    parser.add_argument("--evaluation", action="store_true")
    parser.add_argument("--scenario", action="store_true", help="Write the Jam2 render scenario to output")
    parser.add_argument("--from-runs", type=Path, nargs="+")
    args = parser.parse_args()
    output = args.output.resolve()
    if args.scenario:
        split = "eval" if args.evaluation else "dev"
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
    else:
        items = list(cases(output, args.evaluation))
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
