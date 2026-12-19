# JamTaster model training plan

**Status — planned.** Start a separate offline research project when work
resumes. The proposed repository name is `JamTaster-Training`. This document
records the scope, experiments and handoff to Jam2. No training runs or model
changes are implied.

## Decisions

- **Keep HTDemucs FT fixed.** Use the same four checkpoints and separation
  settings as JamTaster. Exclude separator training, fine-tuning and replacement.
- **Start with bass, then drums.** Aim for fewer incorrect notes and more
  faithful timing and dynamics in the editable JamJar. Evaluate each model
  independently and keep the current implementation wherever it wins.
- Train in Python and PyTorch on the local RTX 4090 (24 GB). Export selected
  checkpoints to ONNX. Jam2 keeps its native C++ worker, ONNX Runtime CPU
  support and optional Windows DirectML acceleration. Training stays outside
  the application and the live audio path.
- Use existing Jam2 benchmarks and the Release worker as the reference. Keep
  the research project small. Build shared tools as the experiments need them.

## First working session

The first deliverable is a reproducible bass comparison on identical audio.
It should be possible to repeat the baseline before spending GPU time.

1. [ ] Create the separate repository. Pin the Python, PyTorch, CUDA and ONNX
   dependencies. Configure local paths for Jam2, datasets and run outputs.
   Keep audio, annotations, caches, checkpoints and generated models out of Git.
2. [ ] Record the Jam2 revision, worker and model hashes, provider, options
   and hardware. Follow the [benchmark instructions](tools/jamtaster/README.md)
   for the Release build, instrument studies and native corpus scorer.
3. [ ] Inventory FiloBass and any suitable paired mixes. Verify onset alignment,
   MIDI pitch, durations and permissions. Reserve unfamiliar performances
   before making clips. Mark previously inspected examples as regression data.
4. [ ] Run the existing Basic Pitch path on isolated bass and on fixed Demucs
   stems from labelled mixes. Save per-recording predictions, errors, timings
   and final exported notes. Report the two groups separately. If paired mixes
   are missing, record that gap and proceed with the isolated baseline.
5. [ ] Reproduce one example end to end in the training project. Check frame
   times, labels, leading silence and window boundaries against Jam2. Fit a
   tiny set of clips deliberately to expose alignment or training errors.
6. [ ] Time a few hundred updates after warm-up. Record peak VRAM, examples
   per second, data loading and validation time. Estimate a complete run from
   these measurements before scheduling longer experiments.

If labels drift or permissions are unclear, set the affected recordings
aside and continue with verified material. Resolve any discrepancies in the
baseline before comparing candidate scores.

## Training data

The local inventory at planning time is a starting point. Recheck files,
usable pairs and licences in the new project.

| Material | Available evidence | Intended use |
|---|---|---|
| FiloBass | 48 aligned pairs | Jazz bass pitch and onset studies. Add electric and other bass styles for broader claims. |
| Groove MIDI | 1,090 local audio/MIDI pairs, about 10.76 hours | Drum onsets, velocities and microtiming. Check the kit-specific MIDI mapping. |
| MDB Drums | 23 tracks with mixes and drum stems | Compare isolated and separated audio from the same performance. Review [dataset terms](https://github.com/CarlSouthall/MDBDrums) before use. |
| GuitarSet | 360 pairs | Performed harmony, notes, beats and short guitar clips. |
| Harmonix Set | Local annotations only | Rhythm and structure where matching authorised audio is available. |
| Jam2 renders | Deterministic arrangements and performance events | Controlled contrasts, uncommon meters, voicings and known timing. Verify rendered onset times against the event log. |
| [Expanded Groove MIDI](https://magenta.tensorflow.org/datasets/e-gmd) | Optional external data, about 444 hours across 43 kits | Test kit diversity. Many recordings share the same underlying performance. |

Record provenance, licence, attribution and allowed uses separately for
training, evaluation and distribution. Keep purchased recordings used in
earlier Jam2 research out of training. Check rights for rendered samples too.
The [model notices](app/jamtaster/MODEL_NOTICES.md) flag unresolved ADTOF
redistribution terms. Train the first drum candidate from random weights
using independently cleared data and labels.

### Keep comparisons independent

- Split by underlying song or performance before cropping, augmentation,
  rendering or separation. Keep all kits, stems, alternate mixes, transpositions
  and related renders together. Hold out players and kits where feasible.
  Check prior Jam2 benchmark IDs against dataset splits as well as WAV hashes.
- Use training data to update weights, validation data to select checkpoints
  and thresholds, and a sealed test set for the locked comparison. Once a test
  result guides changes, use fresh material for the next independent claim.
- Cache Demucs stems by source hash, separator hashes and settings. Verify
  sample alignment and duration. Compare clean stems with separated versions
  of the same performance where available. Keep original audio for rhythm
  and quick chord analysis.
- Compare real-only, generated-only and mixed training. Test synthetic
  pretraining followed by real audio separately. The [ADTOF study](https://www.mdpi.com/2624-6120/4/4/42)
  found that synthetic pretraining sometimes reduced generalisation.

## Experiment sequence

### 1. Bass transcription

The [FiloBass study, Table 5](https://archives.ismir.net/ismir2023/paper/000059.pdf)
reported onset F1 of 62.73% for Basic Pitch and 72.89% for CREPE Notes.
Basic Pitch precision was 51.40%. Recheck false positives on our own
processed output. Published results and Jam2's smaller historical studies
use different recordings and processing.

| Round | Change | Question |
|---|---|---|
| B0 | Freeze current Basic Pitch and native corrections. Compare CREPE Notes if available. | Which errors survive into the JamJar? |
| B1 | Train a small convolutional model with temporal context and separate onset and active-pitch outputs. | Does a bass specialist reduce invented notes and octave errors? |
| B2 | Compare clean training with training that includes fixed Demucs stems. | Does it handle leakage and missing fundamentals on unfamiliar mixes? |
| B3 | Add targeted examples of slides, muted attacks, repeated notes, sustain and different playing techniques. | Do improvements persist on ordinary passages and different players? |
| B4 | Lock settings, repeat promising runs with different seeds and export the best validated candidate. | Does the gain survive native decoding and JamJar export? |

The [current bass adapter](app/jamtaster/BasicPitch.cpp) uses 22,050 Hz mono,
43,844-sample windows and 172 frames of 88 pitches per window for each of
the note and onset outputs. Check its overlap, cropping and time conversion.
Reuse that interface where practical. Document any new adapter requirements.

The **proposed first target** is a gain of five absolute percentage points in
final pitch-and-onset F1 over the current processed baseline on unseen separated
recordings. Agree on tolerable changes to timing, recall and runtime before
opening the test set.

### 2. Drum transcription

Earlier [Jam2 instrument studies](MODEL-IMPROVEMENT.md#instrument-error-review)
matched 20 of 59 quiet snare or rim hits below MIDI velocity 50 and 56 of 56
louder hits on two reserved Groove performances. Investigate this on a larger
set and measure false hits alongside recall.

1. [ ] Match the [five-family adapter](app/jamtaster/Adtof.cpp) first. Use
   [Jam2's filterbank](app/jamtaster/Dsp.cpp) at 44.1 kHz, 84 bands and
   100 frames per second. Predict independent kick, snare, tom, hi-hat and
   cymbal probabilities so simultaneous hits are possible.
2. [ ] Try a small convolutional network with temporal convolutions, eight-second
   crops and weighted binary cross-entropy. Compare a recurrent alternative
   under the same data split. Tune peak thresholds on validation recordings.
3. [ ] Compare clean and separated input, different kits and targeted quiet
   hits. Check flams, rolls, fills, cymbal bleed and false snares per minute.
4. [ ] Once competitive, add velocity and sub-frame timing for labelled hits.
   Expand towards Jam2's full kit only where labels distinguish articulations.
   Retain the grouped five-family comparison.

### 3. Harmony, rhythm and whole-song interpretation

| Stage | First experiment | Primary measurements |
|---|---|---|
| Chords | Compare Jiang with a specialist trained on performed and rendered voicings. Evaluate the original mix preview and full bass-plus-other path separately. | Duration-weighted root, root plus quality, inversion accuracy and change F1 |
| Rhythm | Keep Beat This and Explore This as a combined baseline. Test a complementary meter and bar model on short clips, half-time, compound and changing meters. | Beat and downbeat F1, complete bars, pulse counts and meter changes |
| Sections | Compare against existing native cuts on arrangements, short jams and unchanged controls. | Missed and extra cuts, boundary timing and false splits |
| Context | Test one interaction at a time, such as bass evidence for chord inversions. Keep raw detections separate from repaired events. | Corrected versus newly introduced errors in every affected lane |

Retain native rules where a learned component adds no reliable benefit.
Preserve short previews without separation and keep manual timing overrides.

## Run records and acceptance

Give each experiment a fresh directory. Save the hypothesis, code revision,
data manifest and split hashes, configuration, seed, learning curves, best
checkpoint, resume state, wall time, peak memory and per-recording results.
Log negative results. Change one factor at a time where possible.

- Score raw detections, native postprocessing and exported events separately.
  Use one-to-one matching within 50 ms for exact bass pitch or drum family.
  Also report 10/20/30 ms results, median and 95th-percentile absolute
  timing error, precision, recall, F1 and false events per minute. Measure
  velocity error on matched labelled hits.
- Report pooled counts and per-recording changes, split by real versus
  generated audio and clean versus separated input. Include failures and
  regressions. Check whether a few long tracks account for the gain.
- Measure cold load, inference, end-to-end time per minute of audio, model
  size and peak memory. Separate cached-stem timings from full cold runs.
  Compare CPU and DirectML independently and record actual provider fallback.
- Select on validation data. Freeze the model, decoder settings, metrics
  and regression limits before final evaluation. A passing corpus CTest
  confirms scoring completed. Inspect the scores to decide whether to adopt.

## Handoff to Jam2

1. Export the selected checkpoint as ONNX. Supply its SHA-256, source and
   training provenance, licences, input/output names, shapes, sample rates,
   preprocessing, thresholds, model revision and benchmark report.
2. Compare PyTorch and ONNX Runtime on identical features. Check numeric
   differences and decoded events on silence, short clips, window boundaries,
   partial batches and long songs. Verify CPU first, then DirectML and fallback.
3. Integrate a successful candidate in a separate Jam2 change. Review
   [model execution](app/jamtaster/OnnxModel.cpp), [pipeline stages](app/jamtaster/Pipeline.cpp),
   cache invalidation, model manifests and notices. Existing ADTOF GPU and
   CPU partitions are specific to that network.
4. Add relevant native C++ tests and run the affected Release CTests,
   including the [native accuracy scorer](tests/unit/jamtaster/AccuracyTests.cpp).
   Follow [Jam2 build rules](AGENTS.md). Verify the final JamJar and retain
   the previous model pack and configuration for rollback.

## Published compute references

These describe research runs. Measure local throughput before setting a budget.

| Research | Reported workload |
|---|---|
| [Basic Pitch](https://arxiv.org/pdf/2203.09893) | 16,782 parameters, two-second inputs, batches of 16. Original elapsed time unconfirmed. |
| [ADTOF](https://www.mdpi.com/2624-6120/4/4/42) | One hour to one day on a single A100 across architectures and datasets. |
| [Jiang](https://archives.ismir.net/ismir2019/paper/000078.pdf) | 1,217 songs, five folds, 23.2-second excerpts, adaptive stopping. Elapsed time unconfirmed. |
| [Beat This](https://arxiv.org/pdf/2407.21658) | 100 epochs, about eight hours on a 2080 Ti, six on an A40 or four on an A100. |
| [Explore This](https://arxiv.org/pdf/2610.14817) | Same training setup as Beat This, 100 epochs and batches of eight. Elapsed time unconfirmed. |
