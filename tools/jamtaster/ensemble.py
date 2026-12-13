"""Offline comparison of three decoded chord streams. No reference labels are used."""
import argparse
from bisect import bisect_right
from collections import Counter
from functools import lru_cache
import hashlib
import json
from pathlib import Path
import time


@lru_cache(None)
def harmony(label):
    if label in ("-", "N", "X"):
        return -1, ""
    name = label.split("/")[0]
    accidental = int(len(name) > 1 and name[1] in "b#")
    key = name[:1+accidental]
    root = ("C D EF G A B".index(key[0]) + key.count("#") - key.count("b")) % 12
    suffix = name[len(key):].lstrip(":")
    return root, {"maj": "", "min": "m", "min7": "m7", "min6": "m6", "maj6": "6",
                  "hdim7": "m7b5", "min9": "m9", "minmaj7": "mMaj7"}.get(suffix, suffix)


def lookup(rows):
    starts = [r["start"] for r in rows]
    if starts != sorted(starts):
        raise ValueError("Unordered evidence")

    def at(t):
        i = bisect_right(starts, t) - 1
        return rows[i] if i >= 0 and t < rows[i]["end"] else {}
    return at


def combine(report, predictions, folds, method):
    native = report["analysis"]
    streams = [native["chords"]] + [predictions[f"{name}-{folds}"]["chords"]
                                    for name in ("jiang", "chordformer")]
    reads = [lookup(stream) for stream in streams]
    chroma = lookup(report["chroma_chords"])
    bass = lookup(native["bass"])
    beats = native["beats"]
    duration = report["input"]["duration_seconds"]
    times = sorted({0., duration} | {t for stream in streams for row in stream
                                     for t in (row["start"], row["end"]) if 0 < t < duration})
    # Each layer holds only labels actually proposed in this interval.
    # Backtrack a short list of alternatives instead of smoothing over a
    # genuine change where all three systems agree.
    layers = []
    previous = {None: 0.}
    for start, end in zip(times, times[1:]):
        mid = (start + end) / 2
        source = [read(mid) for read in reads]
        labels = [row.get("label", "N") for row in source]
        keys = list(map(harmony, labels))
        votes = Counter(keys)
        values = dict(votes)
        if method != "vote" and len(votes) > 1:
            # The two research decoders share a dictionary and sequence prior.
            # Their agreement is useful but not two independent observations.
            confidence = min(1., max(0., source[0].get("confidence", 0.) / 2))
            weights = [1 + .65 * confidence, .75, .75] if method == "context" else [
                1 + .25 * confidence, .9, .9]
            row = chroma(mid)
            scores = {harmony(x["label"]): x["score"] for x in row.get("candidates", [])}
            low = bass(mid)

            def evidence(key):
                value = sum(w for w, k in zip(weights, keys) if k == key)
                if key[0] >= 0:
                    value += .15 * sum(k[0] == key[0] for k in keys)
                    value += max(-.35, min(.45, scores.get(key, 0.)))
                    if low and low["midi"] % 12 == key[0]:
                        value += .35 * low["confidence"]
                return value
            values = {key: evidence(key) for key in votes}
        i = bisect_right(beats, start)
        near = any(abs(t-start) < .06 for t in beats[max(0, i-1):i+1])
        penalty = (.055 if near else .12) if method == "sequence" else 0.
        scores, links = {}, {}
        for key, value in values.items():
            def carry(k):
                return previous[k] - (penalty if k != key else 0.)
            best = max(previous, key=carry)
            scores[key] = carry(best) + (end-start)*value
            links[key] = best, labels[keys.index(key)]
        layers.append(links)
        previous = scores
    winner = max(previous, key=previous.get)
    sequence = []
    for links in reversed(layers):
        winner, label = links[winner]
        sequence.append(label)
    spans = []
    for start, end, label in zip(times, times[1:], reversed(sequence)):
        if spans and spans[-1]["label"] == label:
            spans[-1]["end"] = end
        else:
            spans.append(dict(start=start, end=end, label=label))
    return spans


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("run", "research", "output"):
        parser.add_argument(key, type=Path)
    args = parser.parse_args()
    source = (args.research / "predictions.json").read_bytes()
    research = json.loads(source)
    if research["original"]:
        raise ValueError("Use the research run on the worker's chord-source mix")
    cases = []
    for sample in research["cases"]:
        folder = args.run / "analysis/sources" / sample["sha256"]
        report = json.loads((folder / "analysis.json").read_bytes())
        digest = hashlib.sha256((folder / "chord-source.wav").read_bytes()).hexdigest()
        if report["input"]["sha256"] != sample["sha256"] or digest != sample["input_sha256"]:
            raise ValueError("Different input to one of the three models")
        predictions = dict(sample["predictions"])
        predictions["native"] = dict(chords=report["analysis"]["chords"])
        for folds in (1, 3, 5):
            for name in ("vote", "context", "sequence"):
                t = time.perf_counter()
                chords = combine(report, predictions, folds, name)
                predictions[f"{name}-{folds}"] = dict(chords=chords, seconds=time.perf_counter()-t)
        cases.append(dict(sample, predictions=predictions))
    args.output.mkdir(parents=True, exist_ok=False)
    result = dict(original=False, research_sha256=hashlib.sha256(source).hexdigest(), cases=cases)
    (args.output / "predictions.json").write_text(json.dumps(result), encoding="utf-8")


if __name__ == "__main__":
    main()
