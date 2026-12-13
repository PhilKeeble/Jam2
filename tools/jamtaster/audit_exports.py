"""Check exported JamJar timelines independently of the native timing code."""
import argparse
import json
import math
from pathlib import Path
import wave


def expected_seconds(timing, beats):
    elapsed, bar, beat = 0.0, 1, 0
    for change in timing.get("meter_changes", []):
        count = (change["bar"] - bar) * timing["beats_per_bar"]
        if count <= 0 or beat + count >= beats:
            raise ValueError("Change outside section or out of order")
        elapsed += count * 60 / timing["bpm"] / timing["tempo_pulse_units"]
        beat += count
        bar, timing = change["bar"], change
    return elapsed + (beats - beat) * 60 / timing["bpm"] / timing["tempo_pulse_units"]


def audit(run):
    sections = changes = lanes = aligned = 0
    cases = json.loads((run / "references.json").read_bytes())["cases"]
    for case in cases:
        folder = run / "analysis/sources" / case["sha256"]
        analysis = json.loads((folder / "analysis.json").read_bytes())
        source = analysis["input"]
        if case["sha256"] != source["sha256"]:
            raise ValueError(f"{folder}: mismatched input")
        project, = (folder / "converted").rglob("*.jamjar")
        song = json.loads(project.read_bytes())
        banks = song["looper"]["banks"]
        cursor = 0
        for i, section in enumerate(analysis["selected_sections"]):
            if section["start"] != cursor or section["end"] <= cursor:
                raise ValueError(f"{folder}: source gap, overlap or empty section at {i}")
            cursor = section["end"]
            sections += 1
            beats = song["sections"][i]["beats"]
            bank = banks[i]
            if beats != section["beats"] or not bank["lanes"]:
                raise ValueError(f"{project}: incorrect beat count or missing lanes at {i}")
            timing = bank["timing"]
            if timing["inherits_bank_a"]:
                timing = banks[0]["timing"]
            changes += len(timing.get("meter_changes", []))
            seconds = expected_seconds(timing, beats)
            stretched = analysis["quantization"][bank["id"]]["time_stretch_enabled"]
            for lane in bank["lanes"]:
                path = project.parent / lane["asset_path"]
                with wave.open(str(path), "rb") as audio:
                    actual = audio.getnframes()
                    if actual != int(lane["source_frames"]):
                        raise ValueError(f"{path}: header disagrees with JamJar")
                    lanes += 1
                    if stretched:
                        expected = math.floor(seconds * audio.getframerate() + .5)
                        if actual != expected:
                            raise ValueError(f"{path}: expected {expected} frames, got {actual}")
                        aligned += 1
        if abs(cursor - source["duration_seconds"]) * source["sample_rate"] > .5:
            raise ValueError(f"{folder}: last section misses source end")
    return dict(run=run.name, cases=len(cases), sections=sections, changes=changes,
                lanes=lanes, grid_checked=aligned, unstretched=lanes-aligned)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", nargs="+", type=Path)
    for directory in parser.parse_args().runs:
        print(json.dumps(audit(directory)))
