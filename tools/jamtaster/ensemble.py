"""Offline Jiang decoder experiments. Only model outputs go into decoding."""
import argparse
import json
from pathlib import Path

import numpy as np
from numba import njit

HOP = 512 / 22050
NAMES = "C C# D D# E F F# G G# A A# B".split()


def vocabulary():
    # Preserve the pinned upstream dictionary order and map to Jam2 names.
    from compare_chords import decoder
    states = decoder(Path("artifacts/jamtasting/upstream")).known_chord_array
    indices = np.array([row for row, _ in states]) + [0, 74, 86, 90, 94, 97]
    names = ["N"]
    aliases = {"min": "m", "maj": "", "maj6": "6", "min6": "m6", "min7": "m7",
               "min9": "m9", "hdim7": "m7b5", "sus4(b7)": "7sus4"}
    for (triad, bass, *_), label in states[1:]:
        root = (triad - 1) % 12
        quality = label.split(":")[1].split("/")[0]
        names.append(NAMES[root] + aliases.get(quality, quality) +
                     ("/" + NAMES[bass] if bass != root else ""))
    return indices, names


@njit(cache=True)
def path(scores, costs):
    n, states = scores.shape
    prev = np.zeros(states, dtype=np.float32)
    stay = np.empty_like(scores, dtype=np.bool_)
    best = np.zeros(n, dtype=np.int32)
    high = 0.
    for t in range(n):
        for k in range(states):
            v = prev[k] - high
            stay[t, k] = v > -costs[t]
            prev[k] = max(v, -costs[t]) + scores[t, k]
        best[t] = prev.argmax()
        high = prev[best[t]]
    for t in range(n-1, 0, -1):
        if stay[t, best[t]]:
            best[t-1] = best[t]
    return best


def experiment(folder, item, indices, names, cases):
    probs = np.fromfile(folder / (item["input_sha256"] + ".f32"), dtype=np.float32).reshape(-1, 100)
    p = np.log(np.maximum(1.e-12, probs))
    triad, bass, seventh, ninth, eleventh, thirteenth = indices.T
    extensions = p[:, seventh] + p[:, ninth] + p[:, eleventh] + p[:, thirteenth]
    extensions[:, 0] = 0
    triads = p[:, triad]
    bass_scores = p[:, bass]
    # Support the actual ChordMini quality, giving partial credit for its root.
    roots = (triad-1) % 12
    roots[0] = -1
    support = np.zeros_like(triads)
    confidence = np.zeros((len(p), 1), dtype=np.float32)
    labels = np.array([name.split("/")[0] for name in names])
    for chord in item["predictions"]["btc"]["chords"]:
        raw = chord["label"]
        note, _, q = raw.partition(":")
        if note not in NAMES:
            continue
        quality = {"min": "m", "min7": "m7", "maj6": "6", "min6": "m6",
                   "hdim7": "m7b5"}.get(q, q)
        span = slice(round(chord["start"]/HOP), round(chord["end"]/HOP))
        confidence[span] = min(1., max(0., chord["margin"]/2))
        support[span] = .35*(roots == NAMES.index(note)) + .65*(labels == note+quality)

    for name, config in cases.items():
        cost = config.get("cost", 30.)
        scores = triads + config.get("bass", 1.)*bass_scores + config.get("suffix", 1.)*extensions
        scores[:, 0] -= config.get("silence", 0.)
        scores[:, seventh > 86] += config.get("seventh", 0.)
        if "btc" in config:
            scores += config["btc"] * support * (confidence if config.get("gate") else 1.)
        if "prior" in config:
            # Soft recording-level support for recurring triads.
            prior = np.log(.01 + probs[:, :73].mean(axis=0))
            scores[:, 1:] += config["prior"] * (prior[triad[1:]] - prior.max())
        if "uncertain" in config:
            scores += config["uncertain"]*support*confidence*(1.-probs[:, :73].max(1,keepdims=True))
        if "adaptive" in config:
            # Learn a bounded preference for sevenths from voiced frames.
            voiced = 1. - probs[:, 0]
            amount = np.dot(voiced, 1.-probs[:,86]) / max(1., voiced.sum())
            scores[:, seventh>86] += np.clip((amount-.35)*config["adaptive"], -.45, 1.2)
        if "voicing" in config:
            tri = probs[:, :73]
            prior = (tri.T @ probs[:,86:90]+1)/(tri.sum(0)[:,None]+4)
            scores[:,1:] += config["voicing"]*np.log(prior[triad[1:], seventh[1:]-86])
        if "dynamic" in config:
            cost = np.clip(2.*(probs[:, :73].max(1).mean()-.25), .35, 1.25)*config["dynamic"]
        if "backoff" in config:
            scores[:,0] -= config["backoff"]*(probs[:,0]<.95)
        if "root" in config:
            scores[:,1:] += config["root"] * p[:,74+roots[1:]]
        best = path(np.ascontiguousarray(scores, dtype=np.float32), np.full(len(p), cost, dtype=np.float32))
        changes = np.r_[0, np.where(np.diff(best))[0]+1, len(best)]
        duration = item["duration"]
        yield name, dict(chords=[dict(start=i*HOP, end=duration if j == len(best) else min(j*HOP, duration),
                                     label=names[best[i]])
                                 for i, j in zip(changes, changes[1:]) if i*HOP < duration])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("config", type=Path, help="JSON mapping experiment names to decoder parameters")
    parser.add_argument("prefix", help="Output directory prefix beside each capture")
    parser.add_argument("captures", nargs="+", type=Path)
    args = parser.parse_args()
    cases = json.loads(args.config.read_bytes())
    indices, names = vocabulary()
    for folder in args.captures:
        result = json.loads((folder / "predictions.json").read_bytes())
        for item in result["cases"]:
            item["predictions"].update(experiment(folder, item, indices, names, cases))
        out = folder.with_name(args.prefix + folder.name)
        out.mkdir()
        result["experiments"] = cases
        (out / "predictions.json").write_text(json.dumps(result))
        print(out, flush=True)


if __name__ == "__main__":
    main()
