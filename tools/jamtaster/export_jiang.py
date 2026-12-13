"""Export the five pinned Jiang folds into one fixed-window JamTaster graph."""
import argparse
import hashlib
import json
from pathlib import Path

import numpy as np
import onnxruntime as ort
import torch

from compare_chords import decoder, networks, FRAMES


class Jiang(torch.nn.Module):
    def __init__(self, folds):
        super().__init__()
        self.folds = torch.nn.ModuleList(folds)

    def forward(self, cqt):
        # Average probabilities independently for each of the six heads.
        return sum(torch.cat([torch.softmax(head, dim=1) for head in model(cqt)], dim=1)
                   for model in self.folds) / len(self.folds)


@torch.inference_mode()
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("upstream", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    torch.set_num_threads(4)
    decoder(args.upstream)
    folds, hashes = zip(*networks(args.upstream))
    model = Jiang(folds).eval()
    torch.manual_seed(101)
    full = torch.rand((FRAMES, 288)) ** 6
    x = full[:, 18:270].contiguous().unsqueeze(0)
    expected = np.mean([np.concatenate(f.inference(full), axis=1) for f in folds], axis=0)
    path = args.destination / "jiang.onnx"
    torch.onnx.export(model, x, str(path), dynamo=False, input_names=["cqt"],
                      output_names=["probabilities"], opset_version=17)
    options = ort.SessionOptions()
    options.intra_op_num_threads = 4
    options.enable_mem_pattern = False
    errors = {}
    for provider in ("CPUExecutionProvider", "DmlExecutionProvider"):
        if provider not in ort.get_available_providers():
            continue
        session = ort.InferenceSession(str(path), sess_options=options, providers=[provider])
        actual, = session.run(None, {"cqt": x.numpy()})
        error = float(np.max(np.abs(actual - expected)))
        if provider not in session.get_providers() or not error <= .001:
            raise RuntimeError(f"{provider} failed parity check {error}")
        errors[provider] = error
    info = dict(format="jamtaster-native-export-v1", model=path.name, bytes=path.stat().st_size,
                sha256=hashlib.sha256(path.read_bytes()).hexdigest(), source=dict(
                    repository="https://github.com/music-x-lab/ISMIR2019-Large-Vocabulary-Chord-Recognition",
                    revision="481f4ce703f8822b99f4037e9104ba1760e21ea3", fold_sha256=hashes),
                parity=errors, torch=torch.__version__, onnxruntime=ort.__version__)
    path.with_suffix(".onnx.json").write_text(json.dumps(info, indent=2) + "\n")
    print(info)


if __name__ == "__main__":
    main()
