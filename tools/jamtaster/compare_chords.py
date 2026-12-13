"""Local research only. Run against the pinned source trees and five folds per family."""
import argparse
import ast
import hashlib
import json
import sys
import types
from pathlib import Path
from time import perf_counter as clock

import librosa
import numpy as np
import onnxruntime as ort
import soundfile as sf
import torch
from scipy.special import softmax

# These research repositories include training-only dependencies and set
# a hardcoded CUDA device at import. Load just the original inference classes.
SOURCES = {
    "jiang": ("chordnet_ismir_naive.py", "cee1234c989ca299294b8b014be579c98a61dc343af079007b6eea6c4c65dee1"),
    "chordformer": ("confor_head16.py", "08e58b8947e0935b2be92cc2256fe6bc2729a1ada4a50b799533e631816c5e9f"),
}
HEADS = ["triad", "bass", "seventh", "ninth", "eleventh", "thirteenth"]
FRAMES = 1000


def verified(path, digest):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"Unexpected research source {path}")
    return data


def decoder(root):
    # Identical complex_chord.py and extended dictionary. Use the version
    # of the shared HMM with the NumPy int alias fix.
    path = root / "chordformer"
    module = types.ModuleType("complex_chord")
    sys.modules[module.__name__] = module
    exec(verified(path / "complex_chord.py",
                  "c477bdc8e83f2ce8471be35bf673c10cd6082e88ee9a9dfd369682be5ff82bcf"), vars(module))
    hmm = types.ModuleType("xhmm")
    exec(verified(path / "extractors/xhmm_ismir.py",
                  "7d2590e9be95638d88de2151a2a62ae35148b6a93e94f5d77c2a278028e8db2f"), vars(hmm))
    template = path / "data/extended_chord_list.txt"
    verified(template, "56d5b023f8ac37fd4d43ef8effeb24ff47b6fa9c5e205643a8a8d50d71c0ed9e")
    return hmm.XHMMDecoder(template_file=str(template))


def networks(root, family):
    path = root / family
    filename, digest = SOURCES[family]
    tree = ast.parse(verified(path / filename, digest))
    classes = {"CNNFeatureExtractor", "ChordNet", "ConformerLayer", "ChordConformer",
               "_ConvolutionModule", "_FeedForwardModule"}
    tree.body = [n for n in tree.body if
                 (isinstance(n, ast.ImportFrom) and n.module in ("complex_chord", "typing")) or
                 isinstance(n, ast.Assign) or (isinstance(n, ast.ClassDef) and n.name in classes)]

    class Inference(torch.nn.Module):
        use_gpu = False

        def feed(self, x):
            return self(x)

    scope = dict(torch=torch, nn=torch.nn, F=torch.nn.functional, np=np, NetworkBehavior=Inference)
    exec(compile(tree, str(path / filename), "exec"), scope)
    files = sorted((path / "cache_data").glob("*.best.sdict"))
    if len(files) != 5:
        raise ValueError("Expected five checkpoints")
    for i, f in enumerate(files):
        if not f.name.endswith(f"_s{i}.best.sdict"):
            raise ValueError("Unexpected fold order")
        net = scope["ChordNet"](None)
        net.load_state_dict(torch.load(f, weights_only=True, map_location="cpu")["net"])
        yield net.eval(), hashlib.sha256(f.read_bytes()).hexdigest()


def features(wav):
    audio, rate = librosa.load(wav, sr=22050, mono=True)
    cqt = librosa.hybrid_cqt(audio, sr=rate, bins_per_octave=36, fmin=librosa.note_to_hz("F#0"),
                            n_bins=288, tuning=None, hop_length=512)
    return np.ascontiguousarray(abs(cqt.T), dtype=np.float32)


def export(net, path, cqt, profile):
    # Fixed batch and time match training windows and avoid shape-dependent
    # memory in DirectML. Whole-recording scores are measured separately.
    full = torch.from_numpy(np.resize(cqt, (FRAMES, 288)))
    x = full[:, 18:270].contiguous().unsqueeze(0)
    reference = net.inference(full)
    torch.onnx.export(net, x, str(path), dynamo=False, input_names=["cqt"], output_names=HEADS,
                      opset_version=17)
    result = dict(bytes=path.stat().st_size)
    for provider in ["CPUExecutionProvider", "DmlExecutionProvider"]:
        opts = ort.SessionOptions()
        opts.intra_op_num_threads = 4
        opts.enable_mem_pattern = False
        opts.enable_profiling = profile
        opts.profile_file_prefix = str(path.with_suffix("")) + provider
        start = clock()
        session = ort.InferenceSession(str(path), sess_options=opts, providers=[provider])
        loaded = clock() - start
        times = []
        for _ in range(4):
            start = clock()
            probs = [softmax(y, axis=1) for y in session.run(HEADS, {"cqt": x.numpy()})]
            times.append(clock() - start)
        error = max(float(np.max(abs(u-v))) for u, v in zip(probs, reference))
        info = dict(load=loaded, first=times[0], warm=float(np.median(times[1:])), max_error=error)
        if profile:
            events = json.loads(Path(session.end_profiling()).read_bytes())
            info["nodes"] = {p: sum(e.get("args", {}).get("provider") == p for e in events) // 4
                             for p in session.get_providers()}
        result[provider] = info
        info["verified"] = bool(np.isfinite(error) and error <= .001 and provider in session.get_providers())
        if not info["verified"] and provider == "CPUExecutionProvider":
            raise RuntimeError(f"ONNX verification failed {info}")
        del session
    return result


@torch.inference_mode()
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--upstream", type=Path, default=Path("artifacts/jamtasting/upstream"))
    parser.add_argument("--original", action="store_true", help="Use original audio instead of chord-source")
    parser.add_argument("--export", action="store_true")
    args = parser.parse_args()
    torch.set_num_threads(4)
    args.output.mkdir(parents=True, exist_ok=False)
    hmm = decoder(args.upstream)
    entry = types.SimpleNamespace(prop=types.SimpleNamespace(sr=22050, hop_length=512))
    refs = json.loads((args.run / "references.json").read_bytes())["cases"]
    inputs = []
    for case in refs:
        if "chords" not in case:
            continue
        audio = (Path(case["audio"]) if args.original else
                 args.run / "analysis/sources" / case["sha256"] / "chord-source.wav")
        digest = hashlib.sha256(audio.read_bytes()).hexdigest()
        if args.original and digest != case["sha256"]:
            raise ValueError("Wrong source recording")
        start = clock()
        x = features(audio)
        row = dict(id=case["id"], sha256=case["sha256"], input_sha256=digest,
                   frames=len(x), cqt_seconds=clock() - start, seconds=sf.info(audio).duration, predictions={})
        inputs.append((x, row))
    report = dict(original=args.original, cases=[row for _, row in inputs], models={},
                  torch=torch.__version__, ort=ort.__version__, librosa=librosa.__version__)
    for family in SOURCES:
        # The two upstream CQTV2 extractors differ here. ChordFormer uses
        # decibels relative to the recording peak, before the 252-bin crop.
        batches = [(librosa.amplitude_to_db(x, ref=np.max) if family == "chordformer" else x, row)
                   for x, row in inputs]
        nets = []
        report["models"][family] = []
        for i, (net, digest) in enumerate(networks(args.upstream, family)):
            nets.append(net)
            info = dict(sha256=digest)
            if args.export:
                info.update(export(net, args.output / f"{family}-{i}.onnx", batches[0][0], i == 0))
            print(family, i, info, flush=True)
            report["models"][family].append(info)
        for x, row in batches:
            case_duration = row["seconds"]
            outputs, elapsed = [], 0.
            for i, net in enumerate(nets, 1):
                start = clock()
                outputs.append(net.inference(torch.from_numpy(x)))
                elapsed += clock() - start
                if i not in (1, 3, 5):
                    continue
                start = clock()
                probs = [np.mean(group, axis=0) for group in zip(*outputs)]
                lab = hmm.decode_to_chordlab(entry, probs, False)
                row["predictions"][f"{family}-{i}"] = dict(
                    inference_seconds=elapsed, decode_seconds=clock() - start,
                    chords=[dict(start=s, end=min(e, case_duration), label=label)
                            for s, e, label in lab if s < case_duration])
            print(family, row["id"], elapsed, flush=True)
            (args.output / "predictions.json").write_text(json.dumps(report, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
