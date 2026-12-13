"""Convert the published CPJKU final0 checkpoint. No network requests."""
import argparse
import inspect
from pathlib import Path, PurePosixPath
import subprocess
import sys

import torch
from ConvertJamTasterCheckpoints import _export_metadata, _ort_parity, _sha256

COMMIT = "066c36ea8c82661b77938ee88e3e0a10070ce494"
DIGEST = "ca262c9848f0b8c232bc82eb22bf4f024011487c8155a0b716b98a1608438ed0"


class BatchedPool(torch.nn.MaxPool1d):
    # PyTorch accepts [channels, time]. ONNX MaxPool requires a batch axis.
    def forward(self, values):
        return super().forward(values.unsqueeze(1)).squeeze(1)


class Export(torch.nn.Module):
    def __init__(self, model):
        super().__init__()
        self.model = model

    def forward(self, spectrogram):
        result = self.model(spectrogram)
        return result.grid_mask.float(), result.subgrid_features


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path, help="Clean CPJKU/explore_this checkout")
    parser.add_argument("checkpoint", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=args.source, text=True).strip()
    if revision != COMMIT or _sha256(args.checkpoint) != DIGEST:
        raise ValueError("Unexpected Explore This revision or weights")
    sys.path.insert(0, str(args.source.resolve()))
    from explore_this.model.beat_tracker import ExploreThis

    with torch.serialization.safe_globals([(PurePosixPath, "pathlib.PosixPath")]):
        data = torch.load(args.checkpoint, map_location="cpu", weights_only=True)
    parameters = inspect.signature(ExploreThis).parameters
    model = ExploreThis(**{k: v for k, v in data["hyper_parameters"].items() if k in parameters})
    model.load_state_dict({k[6:]: v for k, v in data["state_dict"].items() if k.startswith("model.")})
    graph = Export(model).eval()
    torch.manual_seed(19)
    sample = torch.randn(1, 1500, 128)
    args.destination.mkdir(exist_ok=True, parents=True)
    target = args.destination / "explore_this.onnx"
    with torch.no_grad():
        expected = [x.numpy() for x in graph(sample)]
        model.grid_processor.max_pool = BatchedPool(9, 1, 4)
        torch.onnx.export(graph, sample, target, input_names=["input_spectrogram"],
                          output_names=["tatum", "states"], opset_version=17, dynamo=False)
    parity = _ort_parity(target, "input_spectrogram", sample.numpy(), expected)
    if not parity["maximum_absolute_error"] < .001:
        raise ValueError(f"Explore This export failed parity: {parity}")
    _export_metadata(target, dict(checkpoint="final0", sha256=DIGEST, revision=COMMIT),
                     parity, "Static 1500 frames, batched peak pooling, native subgrid decoding")
    print(target, target.stat().st_size, parity)


if __name__ == "__main__":
    main()
