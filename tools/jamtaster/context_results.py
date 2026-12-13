"""Pair native context replays or scored full-worker runs by source digest."""
import argparse
import json
from pathlib import Path
from statistics import mean


def read(folder, name):
    return json.loads((folder / name).read_bytes())


def scores(folder):
    data = read(folder, "scores.json")
    result = {}
    for row in data["cases"]:
        digest = row["sha256"]
        if digest in result:
            raise ValueError("Duplicate source")
        path = folder / "analysis/sources" / digest
        report = read(path, "analysis.json")
        tempo = read(path, "tempo.json")
        if report["input"]["sha256"] != digest or tempo["source_sha256"] != digest:
            raise ValueError("Mismatched source")
        for key in ("beats", "downbeats", "pulse_regions"):
            if report["analysis"][key] != tempo[key]:
                raise ValueError(f"Timing disagreement in {row['id']} {key}")
        timing = report["timings"]
        row["context_seconds"] = sum(timing.get(k, 0) for k in ("song_grid_seconds", "song_harmony_seconds"))
        row["separation_seconds"] = timing["separation_seconds"]
        result[digest] = row
    return result


def summarize(rows):
    result = dict(cases=len(rows))
    for key in ("beats", "downbeats", "region_changes", "structures", "selected_sections", "chord_changes"):
        values = ([r["final_chords"]["changes"] for r in rows if "final_chords" in r]
                  if key == "chord_changes" else [r[key] for r in rows if key in r])
        if not values:
            continue
        m, p, e = (sum(x[k] for x in values) for k in ("matched", "predicted", "expected"))
        result[key] = dict(matched=m, predicted=p, expected=e, f1=round(200*m/(p+e), 3) if p+e else None)
    regions = [r["region_changes"] for r in rows if "region_changes" in r]
    if regions:
        for key in ("grouping_fraction", "tempo_and_grouping_fraction", "half_or_double_fraction"):
            result[key] = round(100*mean(x[key] for x in regions), 3)
    chords = [r["final_chords"] for r in rows if "final_chords" in r]
    if chords:
        for key in ("root", "root_and_identity", "root_and_quality"):
            result[key] = round(100*sum(x["seconds"]*x[key] for x in chords)/sum(x["seconds"] for x in chords), 3)
    for key in ("complete", "bars", "pipeline_seconds", "context_seconds", "separation_seconds"):
        if key in rows[0]:
            result[key] = round(sum(r[key] for r in rows), 4)
    return result


def comparison(before, after=None):
    if after is None:
        rows = read(before, "context.json")["cases"]
        return {k: summarize([r[k] for r in rows]) for k in ("baseline", "review")}
    a, b = scores(before), scores(after)
    if not a or a.keys() != b.keys():
        raise ValueError("Different sets of recordings")
    if read(before, "scores.json")["models"] != read(after, "scores.json")["models"]:
        raise ValueError("Different model packs")
    return dict(baseline=summarize(list(a.values())), review=summarize(list(b.values())))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path, nargs="?")
    args = parser.parse_args()
    print(json.dumps(comparison(args.before, args.after), indent=2))
