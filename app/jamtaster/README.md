# JamTaster

JamTaster is Jam2's bundled native WAV-analysis engine. The public application
remains `jam2`; analysis is executed by the private `jamtaster-worker` helper so
a model/runtime failure cannot bring down a live Jam2 process.

The application release contains the worker and ONNX Runtime. Model weights are
distributed separately as `Jam2-models.zip`, containing just a `models/` folder
with weights, sidecars and model notices. Opening JamTaster checks the installed
weights against the pinned `models.json`. Missing or damaged models offer
**Download models**, showing the compressed size before approval, followed by
download, verification and installation progress. Metadata requests and downloads
are asynchronous; hashing and extraction use a low-priority worker thread.
Failures offer Retry; closing the dialog cancels setup and leaves the jam running.
An older ChordMini pack without Jiang offers **Update models**. Approval
downloads the full pinned pack. After verification and installation the
updater deletes only the retired graph and its JSON sidecar. A complete
Jiang installation works even if obsolete files remain.
Models are installed under `components/jamtaster/models/` on Windows and macOS.
One reusable `temp/jamtaster-models/` folder holds partial downloads and extraction
and is removed after completion, cancellation or failure. A lock protects setup
from another Jam2 instance. SHA-256 checks cover the ZIP and every weight; archive
entries are checked before extraction, and all weights verify before installation.
Manual installation can extract the pinned ZIP into `components/jamtaster/`.
Ordinary compiles and release packaging generate the same root `models.json`.
Analysis does not use Python, pip, PyTorch or CUDA.
Windows automatically tries DirectML using the system ONNX Runtime C API
(version 17 or later). The bundled ONNX Runtime remains the CPU path on every
platform. No GPU-specific toolkit is required. An unavailable provider, model
load failure, failed Demucs probe or failed inference selects CPU execution.
Existing cached results are reused unless the request forces a fresh analysis.

## Windows inference

The worker accepts optional `options.directml` (default true) and
`options.adapter` (DXGI index, default -1 for the hardware adapter with the
most dedicated video memory). Set `directml` to false for a CPU comparison.
The worker result and `analysis.json` include an `inference` object with the
selected adapter, runtime, loader thread count, model calls, timings and fallback
reasons. DirectML times include output validation. CPU stages and postprocessing
are included in the existing pipeline timings.

With at least 6 GiB of dedicated GPU memory and 6 GiB of available system RAM,
two loader threads prepare sessions in the background. Other adapters load on
demand. Each Demucs session runs a deterministic probe before its first audio
segment. Its four time-domain RMS values must match the CPU references within
2%. Regenerate those references in `Acceleration.cpp` if the checkpoints change.
The converted graphs use paired channel slices at the 48 gated linear units.
This avoids an observed DirectML fusion error that reused the second split for
both operands. The CPU and GPU use the same weights.

Beat This uses fixed 1,500-frame windows on DirectML and CPU for shorter
windows. Basic Pitch uses batches of eight windows and discards padding.
ADTOF uses the optional `adtof_cnn.onnx` GPU partition and `adtof_rnn.onnx`
CPU partition. The original `adtof.onnx` handles CPU fallback. Both threshold
passes reuse the same activations. The checkpoint converter emits all three.

## Runtime boundary

Jam2 writes a protocol-1 JSON request and starts one worker process. The worker
emits newline-delimited progress, result and error objects. Supported actions
are `detect_bpm`, `detect_chords`, `split_stems`, `analyze_all` and `convert_song`.

Find Chords uses Jiang on the original WAV. It caches timestamped
predictions and margins separately in `quick-chords.json` under the source
hash. The preview skips stem separation. Apply Found Chords copies the
displayed labels onto existing chord subdivisions, matching the saved
conversion by source hash and section IDs. In a jam with no matching
sections it places the preview from the start of the active section,
limited to its length. The button leaves timing and other lanes intact
and clears the full-analysis Chords selection. Apply Selected still uses
the converted result when that box is selected.

For recordings up to 30 seconds Find Chords defaults to
CPU inference to avoid GPU startup overhead. Explicit options take priority.
The JSON keeps the model label alongside the suggested voicing.

The internal command is:

```text
jamtaster-worker worker --request <request.json> --models <model-directory>
```

This command is an implementation boundary, not a second public Jam2 CLI.

## Song-local results

Results are keyed by the source WAV's SHA-256 and live with the owning song:

```text
<song>/analysis/index.json
<song>/analysis/sources/<sha256>/tempo.json
<song>/analysis/sources/<sha256>/quick-chords.json
<song>/analysis/sources/<sha256>/stems/
<song>/analysis/sources/<sha256>/analysis.json
<song>/analysis/sources/<sha256>/converted/<song>/
```

Deleting an unsaved song therefore deletes its analysis. Analysing is local and
does not send a peer command. Only applying results changes normal Jam2 project
state; existing Jam Sync and WAV-sharing settings then replicate those ordinary
tempo, section, note and imported-lane changes.

## Native pipeline

The worker runs the four-model HTDemucs FT ensemble, Beat This, Jiang,
Basic Pitch and ADTOF through ONNX Runtime. Native post-processing aligns the
grid, restores drum patterns and dynamics, uses bass/chord/groove context, finds
meaningful bar-aligned section changes, and exports up to twelve sections with
an enabled arrangement. Exported section WAVs use Signalsmith Stretch and live
under the JamJar's normal `imported/` directory.

Section inference does not assume that the input is a complete song and does
not use a separate song-form model. Sections use neutral names such as
`Section A` and are grouped from sustained tonal, groove and energy changes.
The change must stand out from the recording's usual variation. A bass
line following the chords counts as part of the harmony. A sustained
exchange between two instruments can mark a change even over a steady
groove. The worker does not assign verse or chorus roles.
Clips under 24 estimated bars stay together. For 24 to 32 bars only a
sustained timing change with strong rhythmic and harmonic contrast can
qualify. Musical cuts are at least eight bars and twelve seconds apart.
The 512-beat capacity of a bank can require extra physical splits.

Full analysis checks for returning passages in the instrument stems
without requiring a fixed beat count. Matches need sustained contrast
at the boundaries. This extra pass leaves the section decisions on
clips of 32 estimated bars or fewer to the short-clip rules above.
It does not assign a role to a returning passage.

After transcription, detected kicks, snares and bass attacks can
corroborate a different local pulse or bar grouping. This check runs
before drum repair. It requires a supported path across all candidate
spans. Either manual BPM or meter disables this timing pass. The full
worker saves the revised grid to both the analysis and tempo reports.
A standalone tempo request can reuse that result. A forced standalone
request runs the original rhythm analysis without transcription.

The chord pass compares pitch, bass and percussion across windows of
up to nine beats. It needs two other occurrences and local evidence to
change a weak chord while preserving its root. Quick Chords skips this
instrument comparison.

Both paths check for weak changes at the end of a chord in a repeated
phrase. Full analysis starts with the bass and other stems. A weak ending
or a repeated progression with conflicting chord qualities triggers a
second Jiang prediction on the intact WAV, using the same session. A
strong hold in that mix can overrule a short split. A major/minor change
needs agreement across three or more repetitions in the original and
at least two corroborating stem readings. These edits run after section
selection and do not feed the rhythm or structure detectors.

The report's `song_context` includes `original_chords_checked`,
`passing_chords_removed` and `triad_changes` alongside the rhythm and
section diagnostics. The optional `original_chord_check_seconds` is part
of `chord_seconds`. Export saves `source_beat_seconds` per section so
Find Chords can reuse the original audio mapping.

The tempo tooltip distinguishes the project grid from sustained changes in
the source recording. A recurring five- or seven-pulse accent pattern can
revise local bar starts without moving the detected beats. A change of
grouping does not require a section cut or establish the written note
value. When stretching is enabled without an explicit tempo or meter
override, the worker can use a local tempo and pulse count for complete,
well-supported bars. Ambiguous changes retain the base grid. The worker
counts pulses using the quarter-note convention. Check the written
denominator and accent grouping against the music. Each bank uses a
common timing map for notes, drums and audio. Check `complete_beat_anchors`
and `warp_anchor_count` in `analysis.json` when assessing variable tempo.
Incomplete beat coverage falls back to the interval endpoints for stretching.
For large JamJars the exporter removes JSON indentation if needed to fit the
existing 4 MiB limit. It never drops steps to meet the byte limit.

## Editing timing within a section

Stop playback and recording, select the active section, then open
**Timing map** in the metronome. Bar 1 uses the main controls. Choose
**Add change** to specify a later bar, BPM, beats, unit, units per pulse
and grouping. Each row applies until the next change. A passage in 7/8
can use 7 beats, unit 8, one unit per pulse and grouping `2+2+3`. In 6/8
at dotted-quarter BPM, use 3 units per pulse and grouping `3+3`. Add
another row to return to the opening meter. Use **Remove row** to clear a
change. Manual edits leave recorded samples in place.

Maps travel with the JamJar and the shared track. Use updated builds on
all peers for mapped songs. Projects without changes keep the existing
single-pattern format.

## Source layout

- `*.cpp` / `*.hpp`: native inference, DSP, post-processing and worker protocol.
- `third_party/demucs_onnx`: locally adapted MIT-licensed Demucs ONNX C++ code.
- `models`: production ONNX artifacts and provenance sidecars.
- `tests`: deterministic native DSP, export and post-processing tests.
- `tools/models`: one-off Python conversion tools; these are never shipped or
  invoked by Jam2.

Model and source licensing details are in `MODEL_NOTICES.md`. The ADTOF weight
redistribution terms still require resolution before publishing a release; its
two derivative partitions carry the same restriction.

## Validation

For beat, meter, chord, drum and section measurements, see the
[accuracy benchmark and baseline](../../tools/jamtaster/README.md).

The normal Jam2 build compiles the worker and stages it with the application.
Use the Release build and the JamTaster model, Demucs, pipeline and worker
protocol CTests. On a Windows DirectML test machine set
`JAM2_TEST_DIRECTML=1` for the model and Demucs tests to require successful
GPU execution and compare against CPU. Default tests also cover CPU-only
execution, missing adapters, the numerical guard and ADTOF partition parity.

Release validation should also submit a protocol-1 request to the staged worker
and verify that every `asset_path` in the generated JamJar names an existing,
valid WAV.
