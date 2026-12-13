# JamTaster third-party and model notices

JamTaster bundles a native ONNX pipeline. Python conversion sources under
`tools/models` are development tools and are not part of the application
runtime or release package.

| Component | Pinned version/revision | Licence | Use |
| --- | --- | --- | --- |
| ONNX Runtime | 1.23.2 | MIT | Native CPU inference runtime |
| sevagh/demucs.onnx | `81fa192e6fcc88e35e887f6e6ccce91227f4e6f5` | MIT | Adapted HTDemucs ONNX inference and native STFT code |
| facebookresearch/demucs | checkpoint/conversion source | MIT | HTDemucs FT model definitions and four source checkpoints |
| Eigen | 3.4.0 | MPL-2.0 | Tensor/matrix support in the Demucs adapter |
| mosynthkey/beat_this_cpp | `07ab790a9ec2eda8093d52d249e3ec4f0510ee72` | MIT | Native preprocessing parity reference |
| CPJKU/beat_this | `final0` | MIT code and published weights | Beat/downbeat model |
| CPJKU/explore_this | `final0` at `066c36ea8c82661b77938ee88e3e0a10070ce494` | MIT | Second rhythm interpretation, static ONNX export and native decoding |
| Spotify Basic Pitch | 0.4.0 | Apache-2.0 | Bass-note ONNX model |
| music-x-lab/ISMIR2019-Large-Vocabulary-Chord-Recognition | `481f4ce703f8822b99f4037e9104ba1760e21ea3` | MIT repository | Jiang chord recognition |
| ADTOF-pytorch / original ADTOF | pinned converted checkpoint | Redistribution unresolved; original material is CC BY-NC-SA 4.0 | Drum transcription model |

The two ADTOF partitions are derived from the same checkpoint as the complete
model. The four HTDemucs graphs use equivalent channel slices in place of split
operators. The native Demucs adapter supports optional external tensor execution
with CPU retry. The Windows DirectML path uses system libraries.

Project sources:

- <https://github.com/microsoft/onnxruntime>
- <https://github.com/sevagh/demucs.onnx>
- <https://github.com/facebookresearch/demucs>
- <https://gitlab.com/libeigen/eigen>
- <https://github.com/mosynthkey/beat_this_cpp>
- <https://github.com/CPJKU/beat_this>
- <https://github.com/spotify/basic-pitch>
- <https://github.com/music-x-lab/ISMIR2019-Large-Vocabulary-Chord-Recognition>
- <https://github.com/xavriley/ADTOF-pytorch>
- <https://github.com/MZehren/ADTOF>

The bundled `third_party/demucs_onnx` tree is JamTaster's adapted version of
the pinned upstream revision. Segment context/padding, reflection padding and
half-spectrum handling are corrected; model loading avoids a redundant memory
copy; random shifts are reproducibly seeded; and library console output is
removed. Its original MIT licence remains beside the source.

The conversion-only Demucs fork lives under
`tools/models/third_party/jamtaster_demucs_onnx`. It is trimmed to the modules
required to load and convert the pinned checkpoints, and retains its MIT
licence and copyright notice.

The ADTOF ONNX artifact is intentionally ignored by Git until its model-weight
redistribution terms are resolved. Local builds can use the validated artifact,
but a public Jam2 package must not include it without completing that review or
replacing it with a redistributable drum model.

## Music X Lab chord recognition

Jam2 exports the five upstream checkpoints into one ONNX graph, averaging
the six probability heads over fixed windows. The native implementation
adapts the chord dictionary and sequence decoder with contextual costs,
named inversions and a native audio front end. See `jiang.onnx.json` for
checkpoint and graph hashes.

MIT License

Copyright (c) 2023 Music X Lab

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

## Explore This

MIT License

Copyright (c) 2024 Institute of Computational Perception, JKU Linz, Austria

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
