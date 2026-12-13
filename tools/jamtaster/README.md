# JamTaster accuracy benchmark

Use this benchmark before changing inference, post-processing or export. It runs
the staged Release worker on real WAVs. Python 3.11+ handles corpus formats and
job submission. The native CTest computes the scores. Neither step trains a
model or sends data to a service.

## Reproduce a run on Windows

Run from the repository root in PowerShell. The first command builds the
staged worker. The second builds the native scorer and checks its metrics.

```powershell
cmd.exe /d /c "call compile.cmd --in-dev-shell"
cmd.exe /d /c "call compile.cmd --in-dev-shell --tests unit --test-name jamtaster_accuracy_metrics"
python tools/jamtaster/benchmark.py artifacts/jamtasting/run-01
$env:JAM2_TASTE_RUN = (Resolve-Path artifacts/jamtasting/run-01).Path
$ctest = (Select-String -Path build/CMakeCache.txt -Pattern '^CMAKE_CTEST_COMMAND:INTERNAL=').Line.Split('=')[1]
& $ctest --test-dir build -C Release --output-on-failure --no-tests=error -R '^jamtaster_accuracy_corpus$'
Remove-Item Env:JAM2_TASTE_RUN
```

Use a new output directory each time. The runner pins input, worker and model
SHA-256s in `references.json`, forces a fresh analysis and saves each request,
worker log, stem set and report locally. The scorer writes `scores.json`.
An unset run directory skips the optional corpus CTest. A pass means the
measurements completed. No minimum musical accuracy is asserted.

Use `--short` for six eight-bar GuitarSet excerpts. Pass
`--reuse-stems-from artifacts/jamtasting/run-01` to reuse the four stem
WAVs of a previous run for the same corpus. The script checks the input
hash in the stem manifest and separation model hashes first. Compare
downstream times separately from full cold runs.

Use `--transitions` to join Jam2 pop, waltz and pop with two known changes,
plus a second example containing the same pop repeated without changes.
Optional private `signature_changes` entries contain `start` in seconds,
`bpm` and `pulses` per bar, starting with the initial region. The scorer
matches changes within 500 ms, reports the fraction of annotated time
with matching grouping and BPM within 4%, and separates half/double time.
Missing regions earn no duration credit. Check beat and downbeat F1 as
well, since matching grouping alone does not verify the phase. Written
note units are independent. Keep reference files and all audio local.

Use `--changes` for same-tempo changes of grouping or groove, a change
to compound meter and repeated material that should stay together. The
targets are the exact joins between different renders. Use
`--unseen-changes` for the reserved group of four other arrangements and
three GuitarSet recordings. Neither suite expects conventional song parts.
Check both `structures` and `selected_sections` since physical bank limits
may divide a single passage. A change from 4/4 to 12/8 with four pulses at
the same tempo is a musical join but **no change** in pulse grouping.

## Optional chord experiments

Use the same scored run for input to each experiment. For a quick preview
measurement use the following commands after the normal benchmark setup.
The native scorer verifies both input hashes and writes `scores.json` inside the experiment. It reports
inversions separately on explicitly inverted intervals. Chord qualities
outside the original BTC vocabulary have their own accuracy measure.

```powershell
python tools/jamtaster/benchmark.py artifacts/jamtasting/quick --quick-from $env:JAM2_TASTE_RUN --defaults
$env:JAM2_TASTE_EXPERIMENT = (Resolve-Path artifacts/jamtasting/quick).Path
& $ctest --test-dir build -C Release --output-on-failure --no-tests=error -R '^jamtaster_accuracy_corpus$'
Remove-Item Env:JAM2_TASTE_EXPERIMENT
```

To compare research checkpoints locally, replace the first command with
the following and set the experiment folder to `research`. Omit `--original`
to use the worker's saved PCM16 chord-source mix. The optional `--export`
compares fixed-window graph probabilities with PyTorch and records timing
and provider profiles. Musical scores always use whole-recording PyTorch.
Keep input length bounded when using the whole-recording Python baseline.

```powershell
artifacts\jamtasting\venv\Scripts\python.exe tools/jamtaster/compare_chords.py $env:JAM2_TASTE_RUN artifacts/jamtasting/research --original --export
```

The research helper performs no downloads. Place the pinned
[Jiang repository](https://github.com/music-x-lab/ISMIR2019-Large-Vocabulary-Chord-Recognition/tree/481f4ce703f8822b99f4037e9104ba1760e21ea3)
under `artifacts/jamtasting/upstream/jiang` with the five original best
checkpoints under `cache_data`. The helper verifies source hashes before
loading inference definitions. Tested with Python 3.10, torch 2.8.0,
librosa 0.11.0, numpy 1.26.4, scipy 1.15.3, soundfile 0.13.1, onnx 1.17.0
and onnxruntime-directml 1.22.0. The offline experiments also use numba.
Only the averaged Jiang graph, its metadata and native code are needed
to run this recognizer in Jam2.

## Native Jiang decoder trials

Use a fresh destination for each run. Export only when rebuilding the
graph. Check the recorded CPU and DirectML probability errors and graph
hash before staging it. The exporter uses the same pinned source tree.

```powershell
$py = 'artifacts/jamtasting/venv/Scripts/python.exe'
& $py tools/jamtaster/export_jiang.py artifacts/jamtasting/upstream app/jamtaster/models
```

The optional capture mode of the Release corpus test runs Jiang
with four CPU threads. It records cold adapter time,
chord events and six Jiang probability distributions per frame. Set
`JAM2_TASTE_ORIGINAL=1` for original WAVs. By default the test reads
the saved PCM16 other + bass mix. Use the same `JAM2_TASTE_RUN` throughout.

```powershell
$cap = 'artifacts/jamtasting/capture'
$env:JAM2_TASTE_CAPTURE = (New-Item -ItemType Directory $cap).FullName
& $ctest --test-dir build -C Release --output-on-failure --no-tests=error -R '^jamtaster_accuracy_corpus$'
Remove-Item Env:JAM2_TASTE_CAPTURE
& $py tools/jamtaster/ensemble.py tools/jamtaster/chord_experiments.json trials- $cap
$env:JAM2_TASTE_EXPERIMENT = (Resolve-Path artifacts/jamtasting/trials-capture).Path
& $ctest --test-dir build -C Release --output-on-failure --no-tests=error -R '^jamtaster_accuracy_corpus$'
Remove-Item Env:JAM2_TASTE_EXPERIMENT
```

`fixed` uses the original constant change cost of 30. `sequence` adds
adaptive change costs and reduces the preference for ambiguous silence.
`solo` adds the recording-level seventh preference. Compare it to the
native `jiang` capture before later voicing, beat and bass processing.
The decoder reads no reference labels. The C++ scorer checks input hashes.
Keep all WAVs, captures and predictions in ignored local storage.

## Voicing controls

Use these alongside the recorded guitar tests. The first four clips use
controlled decays. The last four vary tuning, string order, level, root
and sample rate. Each has eight known voicings. Do not pool their scores
with real recordings.

```powershell
& $py tools/jamtaster/voicings.py artifacts/jamtasting/voice-refs
python tools/jamtaster/benchmark.py artifacts/jamtasting/voices --private artifacts/jamtasting/voice-refs/reference.json --prepare-only
```

Set `JAM2_TASTE_RUN` to the prepared folder and use the quick preview
commands above. Use different output folders on subsequent passes.

## Round four

Use `--round4 development` or `--round4 evaluation` on benchmark.py for
the matched Jam2 and MDB runs, and `--guitar4` with the same split names
for short recordings. Run instruments.py with the same `--round4` choice
to prepare separate FiloBass, Groove and drum-only MDB controls. Use the
resulting instruments.json with `--private`. Match MDB pairs by id and
verify that the mix digest matches the isolated case's `mix_sha256`.
Keep the evaluation results sealed during tuning.

Run `tools/jamtaster/riffs.py` in the research environment with a new
empty directory. It writes development and evaluation subdirectories.
Use each reference.json with `--private` and `--prepare-only`, then the
quick preview workflow. These are controlled picked and distorted tones,
not performed guitar references. Measure root, quality and extra chord
changes separately. Include the same-root major/minor change control.
Set `JAM2_TASTE_SPECTRUM=1` only during capture to also save each input's
144-column log spectrum (native float32, 2048-sample hop at 22,050 Hz)
as `<input hash>.chroma.f32`. Keep these audio features local.

## Instrument studies

Use the research environment above with mido 1.3.3 to prepare the following
fixtures. The recorded track is the known bass or drum stem. The runner
supplies silence in the three unused lanes and bypasses separation. These
fixtures isolate pitch, onset, lane and post-processing errors. Full mixes
remain separate. The optional `--holdout` selects a different preparation set.

```powershell
artifacts\jamtasting\venv\Scripts\python.exe tools/jamtaster/instruments.py artifacts/jamtasting/studies
python tools/jamtaster/benchmark.py artifacts/jamtasting/instruments --private artifacts/jamtasting/studies/instruments.json --cpu
```

Run the normal corpus CTest on the second folder. Use 50 ms one-to-one
onset matching within exact MIDI pitch or drum family. The scorer replays
the CPU adapter and separately measures final events. Groove drum families
follow the [dataset's kit mapping](https://magenta.tensorflow.org/datasets/groove)
with grouped hats, cymbals and toms. Snare velocity error uses the nearest
unused MIDI snare within 50 ms. FiloBass supplies fully aligned MIDI notes
and bar syncpoints. No quarter-note timestamps are inferred from those bars.

The runner reports any worker failure as a nonzero exit. On the specific
missing beat boundary error during phrase stretching it also retries once
without stretching. If that succeeds, score the run as usual and inspect
`retried_without_stretch`. Count this as a failed normal export. Other missing
reports fail scoring. Keep the worker logs.

Use `--cpu` to disable DirectML or `--prepare-only` to inspect references
without inference. Use `--holdout` only after fixing the approach and
thresholds. This reserves a fusion track, a country waltz, a swing recording
and a different guitarist playing funk. These are held out from Jam2 tuning.
We cannot establish what the pretrained models saw during training.

## Local inputs

* The frozen Jam2 renders come from
  `artifacts/articulation-all-profiles-audio/full-form-corpus.json` and its WAVs.
  Use the recipe's final chord plan, including substitutions. A bar has
  `beats_per_bar / tempo_pulse_units` tempo pulses. Check the computed length
  against the rendered audio. For the 40-bar section test, concatenate
  16 bars of pop, 8 of funk and the pop again at 102 BPM. Score only the two
  splice positions. Other changes inside each render may also be audible.
* [MDB Drums](https://github.com/CarlSouthall/MDBDrums) under
  `datasets/mdb-drums/MDB Drums` supplies full mixes, beat positions and
  kick/snare onsets. Preserve the dataset's attribution and terms.
* [GuitarSet](https://guitarset.weebly.com/) under
  `datasets/guitarset/extracted/GuitarSet` supplies microphone recordings of
  accompaniment, beat positions and the manually verified performed chord
  annotation. Nominal grid times can differ from a player's attack times.

To generate a separate Jam2 corpus on a new checkout, run
`release\jam2.exe debug run tools\scenarios\jamtaster-reference-corpus.json`
and wait for the completed `artifacts/jamtasting/generated/native-manifest.json`.
Pass `--corpus artifacts/jamtasting/generated` to the runner. The scenario
uses the historical seed namespace. Renderer changes can change the audio.
Check the hashes before comparing two runs. Keep one render set fixed for
each experiment.

### Private recordings

Use `--private path/to/reference.json` with a local JSON array. Each entry
requires a unique `id`, an `audio` WAV path relative to the JSON, its
`sha256`, and increasing `beats` and `downbeats` arrays in seconds. Optional
fields are `bpm`, `signature`, `pulses` per bar, `sections` (internal transition
times only), `kick`, `snare` and `chords` (objects with `start`, `end` and
`label`). Omit a single BPM or pulse count on changing material. Omit any
unverified annotations. Keep purchased sources, conversions, references and
results in local ignored directories.

For a score, expand repeats, alternate endings and jumps, then apply the
tempo and meter map. Check alignment against transients and printed time
markers near both ends and after tempo changes, independently of JamTaster.
A guitar part alone rarely establishes the full harmony. Keep score-based
boundaries separate from hand-verified audio boundaries. For commercial
recordings even two masters of the same song can differ in offset and speed.

## Interpreting scores

* Event matching maximizes one-to-one matches and then minimizes absolute
  timing error. Tolerances are 70 ms for beats and downbeats, 50 ms for kicks
  and snares, 200 ms for chord changes and 500 ms for section boundaries.
  F1 is twice the matches divided by reference plus predicted count. Mean
  absolute error covers matched events only. Missing annotations are unscored.
* BPM uses the unrounded estimate. Pulse count tests bar grouping. It cannot
  distinguish a written 6/8 from 2/4 on pulse count alone.
* Chord scores measure the fraction of labelled seconds with the correct root
  and with both root and quality. Gaps count as misses. Enharmonic spellings
  and common quality aliases are equivalent. Ignore inversions for these two
  metrics. Preserve other extensions and alterations literally. This strict
  score penalizes unsupported labels and some equivalent voicings. Exclude
  no-chord and unknown reference spans. Chord changes ignore inversions.
* `btc_vocabulary_fraction` reports the share of reference time whose literal
  quality matches one of the original 14 BTC qualities after alias handling.
  `btc_vocabulary_accuracy` measures root and quality over just that subset.
  The vocabulary stays fixed when comparing a future model.
* Replay the production Jiang adapter on the saved other + bass stems
  on CPU, including sequence decoding. Compare with the worker's final
  labels after all context and grid processing. Replaying with changed code
  can change the adapter result, so save each run's scores before editing.
* Compare inferred structures and exported section starts separately. Ignore
  the first section start and the end of the file. This test measures boundary
  placement only. It does not grade section names or repeated-section identity.

## First development baseline (historical, before the Jiang migration)

Release at `70a0911`, DirectML on RTX 4090, four worker threads, seed 0.
Both chord passes used DirectML. Values below are percentages except BPM.
The final two columns measure root and quality together.

| Input | Reference → detected BPM | Beat F1 | Downbeat F1 | ChordMini | Final |
|---|---:|---:|---:|---:|---:|
| Jam2 house | 128 → 130.43 | 99.2 | 97.0 | 84.0 | 82.9 |
| Jam2 pop 6/8 | 88 → 250.00 | 59.3 | 94.1 | 94.2 | 93.4 |
| Jam2 riff 5/4 | 132 → 130.43 | 99.0 | 32.4 | 57.0 | 31.9 |
| Jam2 jazz waltz | 82 → 81.08 | 98.0 | 88.9 | 76.6 | 80.3 |
| Jam2 jazz AABA | 110 → 111.11 | 99.6 | 98.5 | 70.2 | 68.6 |
| Jam2 pop–funk–pop | 102 → 103.45 | 100.0 | 98.8 | 64.6 | 63.6 |
| MDB reggae | — → 111.11 | 100.0 | 100.0 | — | — |
| MDB bebop | — → 111.11 | 68.3 | 85.9 | — | — |
| MDB fusion | — → 111.11 | 98.2 | 95.1 | — | — |
| GuitarSet Jazz2 110 | 110 → 111.11 | 99.2 | 97.0 | 34.4 | 23.4 |
| GuitarSet Jazz3 150 | 150 → 150.00 | 99.2 | 97.0 | 26.9 | 26.7 |
| GuitarSet BN1 129 | 129 → 130.43 | 90.9 | 96.0 | 19.8 | 18.7 |

Eleven of twelve normal exports completed. The 6/8 case required the
unstretched retry. The 40-bar arrangement produced seven internal boundaries,
one of which matched the two known splices. Treat this small development set
as a collection of failure cases. It cannot establish accuracy across genres.

All six generated chord plans fit the original quality vocabulary after
ignoring inversions. Only 60.7% of the annotated seconds in the three guitar
performances fit. An omitted fifth or an added colour tone can put a label
outside the strict vocabulary even if a simpler chord is musically useful.
On GuitarSet Jazz2, the adapter matched 55.0% of the supported seconds and the
final analysis matched 37.5%. Both vocabulary and downstream choices matter.

## Material for further comparisons

The local [Harmonix Set](https://github.com/urinieto/harmonixset) contains
beat, downbeat and section annotations for 912 songs. Rush's Limelight and
The Camera Eye are useful changing-meter candidates once matching recordings
are aligned. [Isophonics](https://isophonics.net/content/reference-annotations-beatles)
offers chord, beat and structure references for the Beatles. Check the issue
and annotation confidence on each track. The local
[FiloBass study](https://zenodo.org/records/10265335/files/000059.pdf)
includes score and performance timing material for a separate bass test.

For larger chord vocabularies, trial the pretrained
[Jiang et al. model](https://github.com/music-x-lab/ISMIR2019-Large-Vocabulary-Chord-Recognition)
with an explicit extended chord dictionary and compare it with
[ChordFormer](https://github.com/mwaseemrandhawa/ChordFormer).
Both represent chord components. Check the decoder vocabulary, inversion
handling, size, latency, weight redistribution terms and ONNX compatibility
separately before considering integration. The baseline uses neither model.

## Export audit

After the native scoring run, pass one or more full analysis directories
to `python tools/jamtaster/audit_exports.py`. This independent read-only
check compares selected intervals against source duration and each WAV
header against its JamJar. For stretched banks it also calculates the
expected endpoint from the saved bar map. Unstretched banks are reported
separately. Frame counts cannot establish whether a musical beat was
detected at the right instant. Use the native corpus and callback tests
for beat matching and click phase.

## Explore This rhythm comparison

Use the official CPJKU/explore_this checkout at
`066c36ea8c82661b77938ee88e3e0a10070ce494` and its single final0
checkpoint. The one-time conversion uses torch 2.8.0, einops 0.8.2,
rotary-embedding-torch 0.8.9, onnx 1.17.0 and ONNX Runtime 1.22.
To regenerate the bundled graph, run
`python tools/models/ConvertExploreThis.py CHECKOUT final0 DESTINATION`.
This writes the fixed-window graph and metadata. The model is never
downloaded by this script. Use the same 128-bin frontend as Beat This.

To freeze two local reference sets use the commands below. Keep the
run IDs distinct since they seed the Jam2 generator. For evaluation use
`--evaluation` on both Python commands, a different scenario file and a
fresh output directory. For regression checks use `--from-runs` and
existing benchmark directories instead of generating audio.

```powershell
python tools/jamtaster/rhythm.py artifacts/jamtasting/r5-dev.json --scenario
release\jam2.exe debug run artifacts\jamtasting\r5-dev.json
python tools/jamtaster/rhythm.py artifacts/jamtasting/r5-dev1
$env:JAM2_TASTE_RUN = (Resolve-Path artifacts/jamtasting/r5-dev1).Path
$env:JAM2_TASTE_RHYTHM = (New-Item -ItemType Directory artifacts/jamtasting/r5-d0).FullName
$env:JAM2_TEST_DIRECTML = "1"
& $ctest --test-dir build -C Release --output-on-failure --no-tests=error -R '^jamtaster_accuracy_corpus$'
python tools/jamtaster/rhythm.py artifacts/jamtasting/r5-d0 --summary
Remove-Item Env:JAM2_TASTE_RHYTHM, Env:JAM2_TEST_DIRECTML
```

This mode of the native scorer reads each hash-checked WAV once and runs
both networks on the same log mel data. Set JAM2_TEST_DIRECTML to 0 for
CPU. Compare matched counts in rhythm.json after the same pulse repairs.
Use the device field for each case. Feature extraction, session setup,
inference and subdivision decoding are measured separately from separation.
The complete-bar count requires adjacent bar starts within 70 ms of both
labels, no intervening prediction and no extra assumed endpoint at EOF.

Use `--confirmation` in place of `--evaluation` for another render seed
and the additional pairings. To check final eight-bar performances, run
`python tools/jamtaster/rhythm.py artifacts/jamtasting/tails --last-eight`.
This crops the second half by the ninth annotated downbeat. These are
related performances when the first half has already been measured.

Compare `baseline` (Beat This), `threshold` and `sequence` (Explore This),
`single` (Beat This plus meter repair), and `combined` (gated selection
and repair). The product runs Explore This only if `tried` is true.
`selected` records a whole-grid replacement. Independent evidence can
also support an inner meter change. Benchmark times reuse sessions
and deliberately measure both models. For standalone CPU comparisons
set JAM2_TEST_DIRECTML to 0. A production worker uses CPU for both short
windows. For cold costs inspect explore_seconds in its tempo.json.


### Whole-song comparisons

Use the local r5-render-dev audio above and the GuitarSet annotations.
The following commands use fresh paths. Omit the render steps when
the same scenario is already available.

```powershell
python tools/jamtaster/song_context.py artifacts/jamtasting/r6-final.json --scenario
release\jam2.exe debug run artifacts\jamtasting\r6-final.json
python tools/jamtaster/song_context.py artifacts/jamtasting/r6-dev
python tools/jamtaster/song_context.py artifacts/jamtasting/r6-res --reserved
artifacts\jamtasting\venv\Scripts\python.exe tools/jamtaster/song_context.py artifacts/jamtasting/r6-riffs --riffs
python tools/jamtaster/benchmark.py artifacts/jamtasting/r6-before --private artifacts/jamtasting/r6-dev/private.json
```

Run the last command on the starting build. Score that directory with
the Release corpus CTest above. For repeated experiments the new native
scorer can read the original worker reports and stems directly.

```powershell
$env:JAM2_TASTE_RUN = (Resolve-Path artifacts/jamtasting/r6-before).Path
$env:JAM2_TASTE_CONTEXT = (New-Item -ItemType Directory artifacts/jamtasting/context-run).FullName
& $ctest --test-dir build -C Release --output-on-failure --no-tests=error -R '^jamtaster_accuracy_corpus$'
Remove-Item Env:JAM2_TASTE_CONTEXT
python tools/jamtaster/context_results.py artifacts/jamtasting/context-run
```

This leaves the stored chord windows, detected drum subset and existing
section decisions fixed before applying the new context pass. Recompute
the full decisions and JamJar on matched stems for the actual comparison.

```powershell
python tools/jamtaster/benchmark.py artifacts/jamtasting/r6-after --private artifacts/jamtasting/r6-dev/private.json --reuse-stems-from artifacts/jamtasting/r6-before
$env:JAM2_TASTE_RUN = (Resolve-Path artifacts/jamtasting/r6-after).Path
& $ctest --test-dir build -C Release --output-on-failure --no-tests=error -R '^jamtaster_accuracy_corpus$'
python tools/jamtaster/context_results.py artifacts/jamtasting/r6-before artifacts/jamtasting/r6-after
python tools/jamtaster/audit_exports.py artifacts/jamtasting/r6-after
Remove-Item Env:JAM2_TASTE_RUN
```

Repeat with the reserved and riff manifests in fresh folders after
selecting settings. Keep the local audio, annotations and logs private.
Event F1 pools counts. Harmony is weighted by labelled duration. Timing
coverage averages the per-recording fraction with the correct grouping
and tempo within 4%. Comparisons check the model pack, source hashes and
agreement of each saved grid with its full analysis. Separation is
included in total time. Compare its cost separately when stems are reused.
