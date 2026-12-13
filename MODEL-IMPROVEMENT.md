# JamTaster improvement plan and evidence log

Branch `jamtasting` · Jiang-only migration · Initial benchmark commit `f0a007c`

[Current work and measurements](#round-five---explore-this-and-rhythm-interpretation)

## Round two

Phil wants cuts at significant changes of musical material. A recording need
not have any conventional song form. Treat the first evaluation as historical
and use its old holdouts for development in this round.

- [x] Freeze comparison inputs on the previous worker at `89cbe93`. Check
  tempo and grouping separately from musical contrast. Compare sustained
  changes at the same pulse and repeated performances with no change.
- [x] Run three-model voting, local confidence weighting and sequence
  decoding on the same audio. Keep the preview and native path unchanged.
- [x] Test local odd groupings, relative contrast and false cuts. Preserve
  the shared grid and epoch behaviour.
- [x] Validate on new recordings, report negative results and check the
  relevant Release CTests and rendered arrangement lengths.

### Experiment design

* The `--changes` fixtures use complete Jam2 renders. Compare rock and
  fusion at 136 BPM with different groupings, rock and compound metal at
  different tempos, techno and blues at 140 BPM in four and repeated soul.
  The baseline got all six joins within 500 ms and left repeated soul
  intact. It missed both middle meter changes. The benchmark must retain
  these good cuts and avoid unnecessary ones elsewhere.
* Reserve `--unseen-changes` for validation with four different splice
  tests and three performances by guitarist 04. Also reserve three more
  purchased Abbey Road recordings against the local Isophonics annotations.
  Independently aligned 10 ms onset strength and checked chord root and
  fifth energy in thirds of the recording against adjacent shifts. Offsets
  and rates were −0.25 s and 1.0011 for Octopus's Garden, −0.33 s and
  1.0011 for Oh! Darling and −0.34 s and 1.0012 for Maxwell's Silver
  Hammer. Oh! Darling has less decisive onset alignment. Exclude form
  labels from this test. Never fit the models to the expected song order.
* `ensemble.py` takes the current native analysis and the local research
  decoder streams. It checks source and chord-mix hashes and never reads
  annotated labels. Each family has one vote, irrespective of folds. Join
  the observed time intervals, treat enharmonic equivalents consistently
  and compare plain voting with confidence, measured pitch and bass
  evidence. The sequence experiment uses a less aggressive native weight,
  backtracks over the proposed chords and penalizes very short changes
  away from a beat. It cannot invent an unproposed chord. The two research
  families share a decoder and can make correlated errors.
* On 27 development cases, strict agreement across labelled seconds was
  53.83% for the native result. Five-fold voting gave 59.72%. Strong native
  confidence weighting dropped that to 58.28%. In particular it retained
  misread sevenths on Come Together. Sequence decoding gave 60.15%, with
  root agreement of 72.25% and change F1 of 68.7% against 69.09% and
  65.1% native. One fold per research family scored 59.87% strict with
  69.6% change F1. Freeze the five-fold sequence method as the main
  comparison and the one-fold variant as the lower-cost alternative.
  Compare each cohort separately because duration weighting favours long
  songs. See the `ens-b-*` score files.

### Three-model results on new material

The comparison uses the frozen baseline worker, the same chord-source WAV
for each family and native CTest scoring. Each number below is a percentage
of annotated time with the correct root and quality, excluding inversion.
Five folds per research family. The native column includes JamTaster's own
context, so the comparison measures the improvement over what a user gets
today. None of these results require changes to the native model loader.

| Cases | Native | Jiang | ChordFormer | Vote | Sequence |
| --- | ---: | ---: | ---: | ---: | ---: |
| 27 development | 53.83 | 57.85 | 57.95 | 59.72 | 60.15 |
| 4 new Jam2 arrangements | 52.87 | 64.26 | 62.73 | 63.62 | 64.54 |
| 3 new GuitarSet performances | 48.98 | 66.08 | 68.10 | 64.68 | 65.00 |
| 3 new Abbey Road songs | 71.83 | 80.54 | 73.16 | 76.66 | 76.85 |
| 10 new cases together | 61.16 | 71.73 | 67.81 | 69.58 | 70.13 |

* On 1,277.94 new labelled seconds, the sequence method beat native in
  eight of ten cases. It beat all three individual paths on just one,
  GuitarSet Jazz3 at 137 BPM. Giving each recording equal weight instead
  of each second yielded 57.89% native, 69.73% Jiang and 68.34% sequence.
  Native and sequence root agreement was 76.85% and 82.19% respectively.
  Chord change F1 improved from 63.37% to 70.52%, versus 72.37% for Jiang.
  Inversion agreement remained below 1% for all five paths on these cases.
* With a single fold from each research family, sequence decoding reached
  66.40% and change F1 was 69.9%. Three-fold Jiang reached 71.91% strict
  agreement, close to five. Across all 37 development and validation cases
  together, sequence scored 64.07% versus 63.30% Jiang. That pooled figure
  includes tuning material. Prefer the independent comparison above.
* The median additional CPU work on the three new full songs was about
  15.1 s for five folds or 4.7 s for one. This sums shared feature extraction,
  both families' inference, the selected decoders and chord combination.
  Combining already decoded streams took under 3 ms at the median. These
  are local Python research measurements excluding model loading, with
  overlapping benchmark jobs. They do not predict native GPU performance.
* Keep this an experiment. The cost, inconsistency across cohorts and
  ChordFormer deployment issues make a default three-model path difficult
  to justify. Jiang remains the best next candidate for a native comparison.
  No weights, private recordings or annotations were added to Git.

### Local meter and section iterations

* Look for recurring bass accents and low versus high frequency contrast
  over overlapping six-bar windows. For local changes require at least
  seven bars on a stable pulse, consistent accent phase at both ends and
  support from existing bar boundaries in the interior of a recording.
  Preserve the original detected pulses. A first attempt bled into adjacent
  four-beat bars. Requiring actual accent support at the ends fixed both the
  five and seven pulse native regressions. Incremented tempo revision to
  7 and full analysis format to v8.
* Section scores must exceed the usual contrast of the recording using its
  median and median absolute deviation. Count a chord change and a bass
  following it as one source of evidence. Allow an exchange of instruments
  when one audible part enters and another leaves with sustained opposing
  changes of at least 12 dB. An overall volume change alone is insufficient.
  Irregular music, fills, repeated cycles, short recordings, an instrument
  exchange, changing chord roots and an actual contrasting return have
  targeted native tests. No labels for verses, choruses or soloists.
* `changes-r2` lost the exact blues-to-techno return, cutting a bar early.
  `blessed-r2` missed a strong bass return at 61.46 s. The final version
  accepts combined modest drum and energy evidence and uses a smaller
  relative margin for an independently corroborated instrument entry.
  `changes-r2f` recovered all six joins and left the soul repeat intact.
  `blessed-r2f` restored the five cuts including that return.
* A separate `meter-crops-r2` check ran BPM analysis on detected sections
  alone. In the compound metal passage it recovered 85.99 BPM against 86
  and about 99% beat F1, but called two pulses instead of three. In Genesis
  the opening still read 90 BPM and the closing group was still four.
  Electric Cross crops alternated among 65, 87, 126, 130 and 173 BPM.
  A blanket second pass on clips can discard useful surrounding context.
  Keep one pulse interpretation shared by BPM-only and full analysis.

### Round two meter and section results

| Test | Original | Revised |
| --- | ---: | ---: |
| 4/4 → 5/4 → 4/4 at 136 BPM, downbeat F1 | 73.24% | 98.55% |
| Same case, time with correct pulse grouping and tempo | 65.75% | 99.99% |
| Jam2 fusion 7/8, downbeat F1 | 33.33% | 86.67% |
| Reggae → odd boom bap → reggae, downbeat F1 | 63.24% | 70.87% |
| Same case, time with correct grouping and tempo | 31.25% | 61.74% |
| New techno → odd techno → techno, downbeat F1 | 83.13% | 83.13% |
| Rock → compound metal → rock, downbeat F1 | 66.67% | 66.67% |

* The 136 BPM transitions were within 4.11 ms on average. Fusion now
  reports seven pulses at 125.99 BPM instead of four. Two missing early
  beat detections still disrupt phase. The other 5/4 passages are harder.
  A five-pulse region emerged late on the reggae change and ended early.
  In techno, the five-beat pattern repeated but its strongest bass phase
  was only about 1.39 times the mean, below the 1.5 local requirement.
  The compound metal case still missed both grouping changes. These
  results do not establish reliable detection of written time signatures.
* On the four reserved Jam2 arrangements the six actual changes produced
  eleven proposals with five matches before and five proposals with four
  matches after. With a 500 ms tolerance, precision rose from 45.5% to
  80.0%, recall fell from 83.3% to 66.7%, F1 rose from 58.8% to 72.7%.
  Both techno and reggae changes and returns matched. The repeated blues
  still had one false cut instead of two. The two switches between boom
  bap and R&B did not stand out enough against this recording's variation.
  The written 4/4 and 12/8 both use four pulses at 74 BPM. Count those
  splices as musical changes only. Updated the native metric to exclude
  notation-only changes from pulse-region events.
* Giant Steps dropped from ten inferred cuts to four. Two additional bank
  boundaries were required by the 512-beat limit. The cuts still do not
  coincide with the four annotated solo changes. Playing God went from
  five musical cuts to four and Reverie from six to four. Electric Cross
  went from eight to five, including two of eleven formal markers versus
  four previously. Those markers and the preserved audio are useful for
  review. Matching every score label is not the target of this detector.
* Keep the conservative setting. For a later comparison, test phase
  support from other instruments when the loudest bass note falls off
  the downbeat, and examine local subdivision changes at a fixed pulse.
  Use new recordings before choosing thresholds. The three-model
  combination remains in the benchmark only.

### Round two verification

* Benchmark changes are in `f986b8f`, native implementation in `388bda9`.
  Release worker SHA-256 prefix `a9cfbbe47`. The final runs use suffix
  `-r2f` on changes, odd, transitions, dev, short, blessed, study, gp,
  real, mixed and rush, plus `unseen-r2` and `songs-r2`. Reused the
  previously separated stems after matching hashes. All thirteen native
  scoring runs and ten targeted Release CTests passed. These include
  exactly four peers for both jam sync and JamTaster sharing.
* On all 50 cases the measured beat timestamps, detected BPM and project
  BPM were unchanged. The downbeat lists changed on three cases, all
  improving against the references. The fusion example changed its
  inferred grid from four pulses to seven. The two other cases changed
  local groupings. The live clock, scheduling, epoch and sync code are
  unchanged. Genesis still has the half-time error and the Rush phase
  references remain provisional. Check the grid before applying a song.
* Musical cuts fell from 103 to 67. With the two required capacity cuts
  there were 119 banks. All 476 exported WAVs had matching frame counts
  within each bank. Maximum duration error was below half a sample.
  Zero source gaps, overlaps or unstretched retries. In 87 banks without
  complete beat anchors stretching used the endpoints. This audit does
  not establish internal bar alignment on those passages.
* Tom Sawyer dropped from nine cuts to four, retaining two marker matches.
  Come Together dropped from five to two with one match instead of four.
  Limelight went from seven to two with zero instead of four. This setting
  favours fewer, stronger breaks at the expense of some real transitions.
  Review the proposed cuts against the performance.
* Replayed all 333 combined predictions (37 tracks, three methods, three
  fold counts) and verified interval continuity and repeatability. The
  chord input hashes, contextual chord labels, bass and chroma evidence
  were unchanged on the final worker. No additional model downloads.

## First evaluation decisions

* Use **Find Chords** on a WAV for a timestamped, read-only preview.
  Twelve eight-bar clips took about 0.4 s each at the median, including
  startup. Expect better results on roots than on extensions or inversions.
* Keep the existing models. Neither additional chord system won consistently.
  Both remain local research comparisons. No training on purchased material.
* Prefer long sections and leave short recordings intact. Inspect the
  proposed boundaries before using a full arrangement, especially for solos.
* Keep live timing unchanged. Review inferred pulse groups and half-time
  readings before applying a conversion. Source regions do not switch banks
  or change the project meter automatically.
* See [final reruns](#final-development-reruns), [validation](#held-out-results)
  and [remaining limitations](#where-to-stop-and-what-to-investigate-next).

## Outcome

Make a short recording as useful as a complete song. A player should be able
to get chords quickly from eight bars of guitar, without having to separate
stems or create a new project. A full mix should produce a playable, editable
arrangement with reliable timing and a few meaningful musical sections.
Preserve the original performance and surface hard measurements.

## Boundaries and timing safety

* Work offline on the existing HTDemucs FT, Beat This, ChordMini BTC, Basic
  Pitch and ADTOF paths. The only additional model downloads authorised are
  Jiang (ISMIR 2019) and ChordFormer. Keep research weights local. Record
  limitations of other models for Phil to consider after this work.
* Keep inference out of callbacks and the network. Retain the native worker,
  ONNX Runtime, CPU fallback and DirectML. Neither a model experiment nor a
  benchmark should add a runtime Python dependency.
* Treat inferred musical time, written meter, project settings, and the live
  synchronized clock as distinct. Preserve source timestamps. Prefer current
  Jam2 section/bank timing facilities and explicit application of results.
  Trace the existing signature, serialization and transport paths before any
  project timing edit. Preserve the grid anchor, epoch identity, beat index,
  scheduling and peer convergence. No silent live tempo changes from analysis.
* If an actual timing or sync change proves necessary, isolate it, record why
  existing mechanisms cannot suffice and test it independently. Exercise
  exactly four peers with fake audio, ordering, loss, delay, recovery and
  late joins around transitions. Check bar phase, epoch and grid agreement,
  metronome accents, loop boundaries and rollback. Exercise sharing of
  converted results and legacy project round trips. No speculative protocol
  changes. Keep changes reversible.
* Follow AGENTS.md for Release builds, ownership and targeted native CTests.
  No full suite or coverage. Keep all recordings, score data, model weights,
  conversion environments and run folders local and out of Git.

## Work queue

Tick only after implementation, relevant native tests and measured checks.
Update the evidence log after each experiment, including rejected changes.

- [x] Establish baseline tooling and named development / held-out cases.
- [x] Expand the corpus with short solo recordings, contrast pairs, complete
  mixes and independent aligned references. Validate timestamps, duration,
  hash, repeat expansion, edits and annotation scope. Add missing metrics.
- [x] Compare ChordMini, Jiang and ChordFormer on identical inputs. Inspect
  sources, licenses, architecture and dictionaries, verify original versus
  exported output, benchmark one, three and five folds where feasible,
  CPU and DirectML, cold/warm latency, memory, size, and quality by chord
  family. Measure inversions separately. Document selection and fallback.
- [x] Improve offline BPM using multi-beat timing, robust estimation and
  local variation. Keep BPM-only and full analysis consistent. Invalidate
  stale caches. Measure half/double-time errors separately.
- [x] Reconstruct beats/downbeats using activations and supporting onsets
  while preserving expressive timing, breaks and pickups. Evaluate pulse,
  grouping, bar phase, compound and changing meters together. Test alternate
  stem inputs only where the measured benefits justify the time.
- [x] Fix harmonic label interpretation, preserve candidate strength and
  legitimate short or anticipated changes. Compare before/after context,
  including bass, inversions, key changes and repeated passages. Evaluate
  extensions and voicings independently of the project vocabulary.
- [x] Add a quick chord-only workflow through the real worker and GUI.
  Measure latency and chords for short guitar, arpeggios, silence, unmetered
  input and an incomplete last bar. Test cancellation and reuse without
  overwriting full analysis or changing a running session.
- [x] Improve bass note continuity, overlaps, walking lines and inversions.
  Evaluate ADTOF hits, quiet notes, dynamic range, tom/cymbal errors and
  fills before and after pattern repair. Keep genuine variations.
- [x] Make section splitting conservative. Keep short clips together. Prefer
  sustained changes of groove, harmony, instrumentation or vocal activity
  across phrases. Reject isolated fills, chord cycles and brief dropouts.
  Use repetition to corroborate boundaries and revisit uncertain decisions.
  Aim for intro, verse, bridge, chorus and outro scale. Avoid forced splits
  except for genuine format limits. Check false cuts, tiny sections, repeated
  returns and missed transitions rather than rewarding high section counts.
- [x] Check end-to-end conversion, grid mapping, bank timing, pickups, tails,
  stretch anchors, section continuity and arrangement. Reproduce the 6/8
  export failure. Audit what Jam2 can represent before extending it. Add
  only demonstrated gaps, with backwards compatibility and sync protection.
- [x] Compare optional extra passes, context and runtime costs. Keep the
  simplest reliable path. Re-run development and independent validation,
  report regressions, remaining model limits and follow-up choices.

## Evaluation

Use [the native benchmark](tools/jamtaster/README.md). Make comparisons on
the same audio SHA-256s, settings and annotation revision. Record the worker
and model identities, actual device and fallback, timings and failure counts.
A CTest pass checks the scoring process, not an accuracy threshold.

* Keep the original 12 cases and the private Blessed Be reference frozen.
  The 4 reserved cases in `--holdout` stay unseen until candidate selection.
  Keep additional performers, songs and complete arrangements outside tuning.
  Never use score identities, filenames or reference tempos in inference.
* Use `C:\Users\Phil\Documents\GuitarLessons` locally. Prioritise Genesis,
  Reverie, Playing God and the matching Spiritbox scores, including Electric
  Cross and The Mara Effect Pt. 3. Validate boundaries independently of model
  predictions. Guitar parts alone cannot establish a full chord chart.
  Check Rush against Harmonix, Abbey Road 2019 against Isophonics, and Giant
  Steps and Blues for Alice against JAAH. Keep questionable matches such as
  the 7:08 Watermelon Man unscored. Flag possible training overlap.
* Include Jam2 recipes and splices, GuitarSet played annotations, MDB mixes,
  Groove and FiloBass where the reference fits. Report simple and difficult
  cases separately. Track absolute tempo error, pulse factors, beat and
  downbeat precision/recall/F1 and timing error, bar and meter transitions,
  time-weighted root, quality and inversion, chord changes, bass pitch/onset,
  drum lane events, macro boundary precision/recall and export continuity.
  Include no-change examples and short clips where any cut is false.
* Iterate on failures, compare one change at a time where possible and keep
  negative results. Investigate material regressions before retaining changes.
  Stop tuning when plausible further changes give no reproducible useful gain
  across styles or exchange it for unacceptable regressions or runtime costs.
  Then run held-out checks once, document limits, and reserve fresh examples
  for any additional tuning cycle. No claim of a universal accuracy maximum.

## Evidence log

### Starting point

* Development reports in ignored `artifacts/jamtasting/dev-02` and
  `blessed-be-01`. 11/12 normal exports succeeded. The 6/8 case required
  retrying without stretch. A 128 BPM mix measured 130.43. On 5/4, beat F1
  was 99.0% and downbeat F1 32.4%. See the linked benchmark for all rows.
* Context reduced strict chord agreement on 8/9 annotated tracks. The BTC
  vocabulary covered 60.7% of annotated guitar seconds. Compare like for like.
* Pop–funk–pop produced 7 cuts, 1 matching 2 intended changes. Blessed Be
  produced 10 cuts, 1 matching 7 score markers, and 181 predicted downbeats
  against 105. These are separate reference types.
* First actions are to freeze short-clip references, stage the two permitted
  model families for local experiments and measure offline tempo and section
  changes. No changes to live timing are planned.

### Offline tempo and export, round 1

* Frozen six GuitarSet excerpts in `short-base`. One export also failed on
  these clips (SS1 at 68 BPM). Reused the original stems for `timing-01`,
  `short-01` and `blessed-02`. The native scorer passed on all three.
* Median local slopes over contiguous beats reduced the six generated
  absolute tempo errors to at most 0.031 BPM. House went from 130.43 to
  128.03 for 128. The 6/8 case had inconsistent subdivisions over stable
  bar and midpoint detections. Retaining those actual pulses changed 250
  to 87.97 for 88 and beat F1 from 59.3% to 97.0%. This does not establish
  the written denominator. Blessed Be now gives 105 for the main tempo
  instead of 107.14. Its downbeat F1 remains 63.6%.
* The 150 BPM guitar case moved from exact to 150.19. The 187 BPM excerpt
  remains at half tempo (93.53). The 5/4 example still infers two pulses.
  Both require additional evidence. Do not globally double slow pieces.
* 19/19 normal exports now complete. Where the chosen full sample lacks
  the required anchors, audio and note positions both use the two endpoints.
  Inspect `complete_beat_anchors` in quantization diagnostics. No live clock,
  epoch, transport or signature setting was changed. Release native,
  worker protocol, pipeline and exactly-four-peer JamTaster sharing checks
  passed.

### Local research inputs

* Staged only Jiang at `481f4ce703f8822b99f4037e9104ba1760e21ea3`
  and ChordFormer at `0d1071a130c3afbcc757d6d4b136d342d3746ea0`.
  Five checkpoint files total 28,730,939 and 368,264,190 bytes respectively.
  Checkpoint bytes include training state. Runtime sizes need separate
  measurement. Keep both local. No explicit ChordFormer redistribution
  license found at the tested revision.

### Pulse, section and source coverage experiments

* Compare four-bar phrases with up to four additional bars on either side.
  Require contrast in multiple features, discount repeated eight-bar patterns
  and use median stem levels. Default minimum spacing is eight bars, with a
  four-bar edge window. Clips of 32 detected bars or less remain intact.
  Tests cover brief fills, cyclic material and a contrasting passage and return.
* `splice-01` has 2 cuts instead of 7. One matches within 500 ms and the
  other is one bar early. `macro-01` reduced Blessed Be from 10 cuts to 4.
  Restricting RMS computation to each bar reduced structure time on that
  song from 13.82 s to 0.044 s on this machine.
* Inspection exposed independently snapped export intervals, including a
  17.7 s overlap in `macro-01` and lost final bars in two eight-bar clips.
  Share adjacent boundaries, retain both endpoints and use additional
  banks only at the physical size limit. In `timing-03`, `short-03` and
  `blessed-03` all 19 had zero measured source gaps and overlaps.
  Interval coverage does not verify rendered bar phase. Audit actual audio
  and drum positions especially on pickups, tails and local tempo changes.
* Repair isolated missing beats inside a stable pulse. Collapse subdivisions
  only when downbeat detections are also crowded. The first version improved
  waltz downbeat F1 from 88.9 to 98.0% but reduced bebop beat F1 from 68.3
  to 66.7%. Excluded two-pulse readings from subdivision suppression.
  In `timing-04` bebop recovered to 68.3% and the waltz gain held.
  In `blessed-04`, using the nearest observed main pulse and strongly
  supported bar phase gave 99.0% beat and 99.5% downbeat F1. The four cuts
  match only one of seven score markers within 0.5 s. Keep improving.

### Chord comparison, development only

All systems received the same WAV bytes for each comparison. The native
scorer measures seconds with both root and quality correct, ignoring
inversion in this column. One, three and five indicate the first N folds
averaged before the original HMM with the extended dictionary.

| Model | 9 annotated stem mixes | 6 original guitar excerpts | 6 guitar stem mixes |
| --- | ---: | ---: | ---: |
| ChordMini | 61.11% | 49.03% | 48.84% |
| Jiang 1 / 3 / 5 | 65.37 / 65.26 / 66.49% | 49.94 / 52.39 / 50.47% | 49.99 / 52.16 / 50.33% |
| ChordFormer 1 / 3 / 5 | 75.37 / 75.93 / 76.17% | 53.02 / 48.82 / 48.21% | 52.99 / 48.85 / 48.21% |

* Valid runs are `chords-d02`, `chords-s03` and `chords-m02`. Discarded
  earlier ChordFormer results after finding its CQTV2 converts magnitudes
  to relative dB before the crop. Jiang takes linear magnitudes.
* Five-fold ChordFormer matched 23.0% of 28.69 annotated inversion seconds
  on the nine tracks, Jiang 6.5%, BTC 0%. None matched any of 24.89
  inversion seconds on the short set. Exact quality agreement outside the
  BTC vocabulary was zero on short clips and at best 4.3% on the nine
  tracks (one-fold ChordFormer). Root-only accuracy obscures this gap.
* On short originals the median measured CPU analysis time excluding load
  was 191 ms for native BTC, 135/247/361 ms for Jiang and 111/182/254 ms
  for ChordFormer. The latter use Python with PyTorch and librosa and
  include feature extraction and decoding. These are exploratory timings.
* ONNX sizes per fold are 1,886,506 bytes for Jiang and 24,642,078 for
  ChordFormer. Current BTC is 13,073,924 bytes. For a fixed 1,000-frame
  input, CPU ONNX agreed with PyTorch for all ten folds (max probability
  difference below 0.000063). Median CPU session load and warm inference
  were 15/43 ms for Jiang and 72/59 ms for ChordFormer. Jiang DirectML
  agreed within 0.000003 with 865/30 ms median load/warm. ChordFormer
  DirectML failed parity on every fold (0.832 to 0.975 maximum absolute
  probability difference). Do not ship that path. These are graph checks,
  not whole-song deployment tests. Keep the original networks as references.

### Quick chords

* Added a read-only Find Chords preview on the original WAV, isolated
  `quick-chords.json`, source hash checks and cache reuse. Silence returns
  no chords. The action makes no edits to the track or jam.
* `quick-cpu-01` and `quick-dml-01` achieved identical 49.03% agreement
  across the six clips. Median wall time including process startup was
  409 ms CPU or 1,003 ms DirectML, cached 20–21 ms. Full analysis in
  `short-base` took a median 7.53 s before reporting. Default to CPU
  for previews up to 30 s, respecting explicit device and thread options.
* Release CTests passed for native, metrics, model, pipeline, protocol,
  service, dialog, model download fixtures and four-peer sharing. The
  protocol test also passed after changing the short default. A separate
  `quick-auto-01` run confirmed CPU selection and a 404 ms median.

### Chord frontend and context

* The former fixed-length FFT used a 1.49 s window for all frequencies.
  A native constant-Q filter bank now scales the window with pitch. A4
  sine response is checked against the expected gain and release time.
  The context pass reuses these features. Corrected a log inversion
  that was discarding magnitudes below one.
* Identical CPU replay, root and strict quality on the nine WAVs and six
  short originals respectively. `wave01` gave 64.62/51.19%. A shorter vote
  window in `wave02` fell to 64.21/50.73%. Restoring the nine-frame vote
  with a fixed gain of two in `wave03` gave 65.31/50.20%. Normalizing by
  bounded recording peak in `wave04` gave 65.40/51.35%. House recovered
  from 70 to 89%. Waltz dropped from the original 77 to 59%. The fast
  guitar jazz example also regressed. Additional context trials needed.
* `dev-ctx01` improved final agreement from 58.47% to 65.92% and root
  from 75.61% to 78.94%. `short-ctx01` improved 49.76 to 50.35%.
  Preserve the strongest alternative label, compare it with local harmonic
  and bass evidence, retain confident changes and apply context only once.
  Explicit slash notes and major sixths now survive normalization. Measure
  harmonic identity ignoring omitted roots/fifths separately from strict
  quality. Keep evaluating confidently misread sevenths and extensions.

### Meter and private reference checks

* `accents-01` tested the two duple readings. With a stable pulse, test
  whether the relative low/high attack levels repeat more consistently at
  five or seven beats, with a clearly accented bass phase. The 5/4 riff
  now reads five and downbeat F1 went from 32.4 to 95.2%. Bebop unchanged.
* `mixed-01` includes the 128 verified opening bars of Genesis. The score
  changes from 180 in 4/4 to 135 in 3/4 after 96 bars. Recording onset
  at 0.16846 s and 10 ms spectral flux checks confirmed alignment through
  the change. Exclude the mismatched final eight bars and recording tail.
  The detector starts at half tempo. Beat/downbeat F1 is 72.4/58.1%.
* Rush Limelight and Tom Sawyer required master offset and rate corrections.
  Independent onset checks on Limelight support a pulse grid, but adjacent
  whole-beat offsets have similar support. Its provisional 96.8/1.2%
  beat/downbeat scores must be interpreted separately. The bar phase
  is ambiguous and excluded from tuning. Keep the original annotation,
  record the ambiguity and do not shift it to fit model predictions.
  Tom Sawyer held back with a provisional alignment.

### Bass and percussion

* `instr-01` uses three 16-bar FiloBass excerpts and four Groove WAVs
  with their independent MIDI. Raw exact pitch plus onset F1 was 57.8%,
  final 59.2%. In `instr-02` local bass attack evidence brought that to
  74.0%, improving all three. In C-Jam-Blues matches rose from 38 to 60
  out of 70. Beat position previously overrode every 4/4 snare velocity.
  Using measured energy first lowered snare mean absolute velocity error
  from 43.9 to 33.5 on the MIDI scale.
* `instr-03` uses local beat positions for repair and guards against
  counting a weak second class on the same snare transient. Repaired
  hits cannot corroborate each other. Grouped drum F1 rose from 81.89%
  to 86.29%. Matches increased from 685 to 686 despite 83 fewer predicted
  hits. Matched tom count held on each clip. Foot hi-hats remain weak.

### Export alignment

* The old quantizers used elapsed seconds for drums and individual beat
  detections for notes. Audio could instead follow piecewise bar stretches.
  Use one source-time map for all three, with simple linear timing inside
  bars. A 45 ms deviation at a bar line triggers local stretching. Unstretched
  material uses the actual project pulse. Report anchor count, drum beat,
  step, original time and residual. Analysis format v6 invalidates old results.
* Release native tests placed a simultaneous kick, chord and bass at bar
  two on a warped recording, with four stems of exactly 32,000 frames.
  Tested unstretched timing, invalid bar order and missing anchors too.
  The exactly-four-peer jam sync integration passed. The existing bank
  switch path can stop track transport and reset the absolute beat if
  bank timing changes. Keep inferred local changes in source analysis.
  No edits to epochs, grid scheduling, bank switches or the wire protocol.

### Pulse and meter, rounds 5 and 6

* BPM-only and full analysis use the same pulse selection. Reuse the 50 Hz
  log-mel frontend for onset strength. For single missing beats, a local
  activation peak must support the timing. In `short-tempo05`, using the
  peak alone cost a match on SS1 at 68 BPM. Blending it with the neighbour
  midpoint restored that match in `short-tempo06`. The 187 BPM excerpt
  moved from 93.53 to 187.05 with beat/downbeat F1 from 65.3/61.5 to
  98.5/94.1%. Other short scores held. All six stayed together.
* For fast duple readings require an observed run of shorter intervals,
  consistent attacks and a recurring bar phase. At 85% required bar support
  bebop remained at half tempo with 82/97 votes. At 80% `bebop-06` gives
  220.08 BPM, 373/374 matched beats and 94/94 downbeats (previous F1
  68.3/85.9%). This threshold needs unseen music. Avoid collapsing noisy
  subdivisions across multiple stable groups. Blessed Be 99.0/99.5% held.
* `--transitions` joins complete Jam2 pop, waltz, pop renders with known
  tempo and grouping boundaries. Also repeat pop three times without a
  musical change. Keep this separate from the original frozen cases.
  In `transitions-01` the model took 22 s to settle into the waltz.
  Require four stable bars and at least twelve pulses for local timing.
  Extend a new tempo back across disorder only if the candidate bars fit
  a prior boundary and intervening attacks independently confirm the grid.
  `transitions-02` moved beat/downbeat F1 from 88.5/80.3 to 99.3/99.1%.
  Both meter boundaries matched with 8.53 ms mean absolute error. Neither
  region nor section cuts appeared on the repeated-pop control.
* The same analysis on Genesis in `mixed-02` still reports 90/4 followed
  by 135/4 at 138.8 s. This misses the written half-time relationship and
  late triple group. Do not force every 90 BPM performance into 180.
  Source pulse regions are diagnostic, with a warning on sustained change.
  Preserve the single project grid and distinguish source beats from written
  note values. Ten targeted Release checks including four-peer sharing and
  jam sync passed for the rhythm work.

### More independent reference material

* Matched the two purchased jazz masters against
  [JAAH](https://github.com/MTG/JAAH) and three Abbey Road 2019 tracks
  against [Isophonics](https://isophonics.net/content/reference-annotations-beatles).
  No additional inference models. Local reference manifests contain hashes
  of the recordings, decoded audio and annotations. For each file, map
  annotation time to seconds using offset plus rate times annotation time.
  Search independently with 10 ms spectral flux, check the first audible
  attack and consistency over the duration. Exclude out-of-file beats.
* Development `private/study-dev.json` uses Blues for Alice (−0.240 s,
  1.00090) and Come Together (−1.040 s, 1.00110). Frozen
  `private/study-holdout.json` holds Giant Steps (0, 1.0), Something
  (−0.340 s, 1.00090) and Here Comes the Sun (−0.300 s, 1.00100).
  The first Giant Steps attack at 0.227 s supports the first written beat
  at 0.250 s. Flux alone also supports adjacent whole beats. Treat those
  results as provisional. Exclude unlabelled JAAH tail bars from harmony
  scoring and combine consecutive solos by the same instrument for macro
  boundaries. These are annotated changes, not the complete played voicings.
  Some published recordings may have contributed to upstream model training.
* `real-01` beat/downbeat F1 was 99.78/100% on Blues for Alice and
  99.15/96.7% on Come Together. Two of five and four of five cuts
  respectively fell within 500 ms. `real-models-01` strict harmony
  agreement for BTC, five-fold Jiang and five-fold ChordFormer was
  14.9/27.8/30.8% on Blues for Alice and 49.7/90.0/87.8% on Come Together.
  Three-fold ChordFormer gave 90.8% on the latter. The original Isophonics
  label is D minor for significant stretches that BTC calls D minor 7.
* A fresh Windows process per graph, ONNX Runtime DirectML 1.22.0, four
  threads, one fold, three runs of zeros at each native graph shape.
  Process working set growth in MiB for BTC / Jiang / ChordFormer was
  37 / 43 / 137 CPU, 296 / 372 / 306 DirectML. These include runtime
  setup, exclude GPU-local memory and are not whole-song peaks. ChordFormer
  DirectML output is still unusable. Keep BTC as default, with Jiang the
  more practical alternative for a later native integration decision.
  It needs the right CQT, dictionary and sequence decoder. Neither neural
  graph alone produces the measured labels.

### Export and cache follow-through

* `transitions-03` exposed one extra attack in the middle of the waltz.
  Despite good F1 it broke the anchor count, causing duration-based export
  at 88 pulses. Reject a lone subdivision only with intact main pulses
  and consistent neighbouring bars. When the detected local count fits
  whole destination bars, supports a complete region and stays within 25%
  of the expected count, retain it for stretched audio. `transitions-04`
  now has 64 / 72 / 64 pulses and complete waltz anchors. This preserves
  the pulse count on the shared 102 BPM grid. Its accents remain project
  4/4, so the 24 waltz bars occupy 18 project bars. No-stretch keeps
  elapsed timing. No automatic bank timing switch.
* Cache validation checks the input hash and conversion settings, including
  requested meter, BPM and stretch. A stale mono report no longer masks
  stereo inference in the pipeline test. BPM-only results keep measured
  values independent of manual overrides.

### Voicings, repeats and very short previews

* Rejected a three-pass ChordMini vote with the original features and
  transpositions up and down two semitones. In the `shift01` trials strict
  agreement rose from 65.40 to 66.20% on nine stem mixes, fell from 51.35
  to 45.13% on six guitars and fell from 35.97 to 22.79% on two full songs.
* Instead reuse sustained pitch peaks between C2 and B5. Look for ninths
  and sharp ninths over a dominant seventh, or a strong fifth without a
  third. The latter needs 1.5 s of evidence. Shorter windows misread a
  one-second E major as E5. Rechecked E major at 1, 2, 3, 5 and 8 seconds.
  Keep the original model label alongside the preview label in the JSON.
* A weak triad can inherit a seventh from two independent occurrences
  in similar surroundings within 64 pulses. Respect confident disagreement.
  Strict agreement on the nine development mixes reached 66.45% with
  voicing alone and 66.85% with repeats in `dev-phrase01`. The waltz
  recovered to 61% from 58% but remains below the starting 80%.
  Count harmonic identity separately when a performance omits the root or
  fifth. Do not credit this as strict agreement.
* On the irregular 3.23 s arpeggio the preview initially found nothing.
  Reflect available features into padding for short single-window input.
  A minor now covers 0.19–3.16 s and 0.28–6.41 s when played twice.
  Silence, a single sine and a white-noise probe produced no chords.
  Worker and dialog tests exercise cancellation, invalid intervals, source
  identity and reuse. Preview format v3, analysis v7 and tempo v6.

### Macro sections, bar phase and quiet snares

* Require at least eight bars and twelve seconds between musical cuts.
  To favour the actual change, compare instrument entries and exits with
  sustained contrast on either side. Rewarding any two stems reduced Come
  Together from four of five matched cuts to three of six. Requiring a
  12 dB edge in bass or drums for the bonus restored four of five in
  `real-phrase02`. Blessed Be reached four of five against seven markers in
  `blessed-08`. These markers describe the score, not a mandatory cut list.
* Remove a handful of midpoint bar detections only in a continuous four-beat
  pattern with stable phase and timing. Come Together downbeat F1 rose
  from 96.70 to 99.44%. The dialog distinguishes the destination grid and
  measured source regions. Hover over the tempo for local times and pulses.
* Fast bebop exposed a regression from 160 to 144 snare matches out of
  413. Reconsider quiet detected attacks in active passages with recurring
  positions, rejecting close duplicates. `bebop-07` recovered 19 true hits
  for 163 matches in 263 predictions. F1 remains low at 48.2%. Speed metal,
  punk and Latin jazz held at 96.2, 85.3 and 80.3%. Grouped drum F1 on
  the four Groove clips ended at 86.63% in `instr-04`.
* Frozen after the ten targeted Release checks passed, including the
  native pipeline, worker and GUI boundaries and both exactly-four-peer
  checks. No tuning against the following validation cases.

### Independent Guitar Pro reference checks

* Used the purchased masters and scores locally. Expanded repeats, alternate
  endings, dotted notes and tuplets. Checked note pitches against recording
  chroma and onset strength in eight time ranges using a 1,024-sample Hann
  window and 220-sample hop. No JamTaster outputs were used for alignment.
  These references measure timing and marked boundaries only.
* Electric Cross has 175 expanded measures with 173 audible bar starts
  before the recording ends at 323.082 s. Start at +0.634 s. Tempo moves
  from 125 to 130 at bar 12. Include 5/4, 2/4, 9/8 and 7/8. Count quarters
  from each bar start including a partial final quarter on odd eighth bars.
  All eleven whole-second markers agreed after truncation. Pulse F1
  depends on this counting convention.
* Playing God uses the first 104 bars at 137 BPM from +0.065 s. Reverie
  uses the first 120 bars at 150 from +0.1155 s. Exclude unverified tails,
  including a roughly 0.8 s late disagreement on Reverie.

### Final development reruns

The analysis candidate is `5ab9ffb`, worker SHA-256 prefix `f60c66c7d`.
The following DirectML results reuse the original separated stems. F1
pools events with one-to-one matching at 70 ms for beats and 200 ms for
chord changes. Harmony percentages weight annotated seconds only. Strict
agreement requires both root and quality. It ignores inversion, scored
separately. Nine of the twelve base cases have chord references.

| Run | Beat F1 | Downbeat F1 | Root | Strict | Change F1 |
| --- | ---: | ---: | ---: | ---: | ---: |
| dev-02 | 90.57% | 89.83% | 75.43% | 58.29% | 56.67% |
| dev-final | 99.17% | 97.89% | 78.94% | 67.23% | 68.10% |
| short-base | 88.65% | 82.00% | 86.19% | 49.76% | 78.26% |
| short-final | 93.54% | 86.54% | 88.62% | 50.43% | 78.43% |

* Final inversion agreement was 17.37% on the nine and zero on the six.
  The six generated tempo errors were at most 0.031 BPM. The 68 BPM
  excerpt still scored only 52.6% downbeat F1. Half-time on Genesis
  remains unresolved. Limelight scored 95.5/1.2% with its uncertain phase.
* Both pop–funk–pop cuts matched, with 11.17 ms mean absolute error.
  Both pop–waltz–pop cuts and both local pulse changes matched with 8.53 ms
  error. No musical cuts on repeated pop. All twelve eight-bar clips across
  development and validation stayed whole. Blessed Be reached 99.05/99.52%
  for beats/downbeats with four of five cuts matching seven score markers
  within 500 ms, compared with one of ten originally.
* Blues for Alice and Come Together had 15.34% and 50.07% strict chord
  agreement after context. Two of five and four of five cuts respectively
  matched six and eight markers. Clear pulse tracking does not guarantee a
  reliable chord chart.

### Validation and export correction

* The first `study-holdout-01` pass failed export on Giant Steps. Its 1,384
  project beats across eleven banks exceeded 4 MiB with indentation. Only
  the serializer changed after opening validation. Retry compact JSON
  before enforcing the same limit, reserving the newline. No notes,
  patterns or arrangement steps removed. The rerun with the same stems
  wrote 1,881,959 bytes. Worker SHA-256 prefix `2c6f237f6`.
* The Release test uses 1,344 beats over three passages, verifies both sets
  of step counts, re-encodes to confirm the indented file would exceed the
  cap and checks rejection of an oversized compact document. All ten
  targeted Release CTests passed again, including exactly four peers for
  jam sync and sharing. The corpus CTest separately validates measurements.

### Held-out results

These are separate from development. The holdout is relative to Jam2
tuning only. Do not use it as an unseen set in a future tuning cycle.
The recording references are local and the comparison does not establish
which examples appeared in upstream training. A dash means no suitable
reference. Cuts report matches within 500 ms, proposed and annotated.

| Performance | Beat F1 | Downbeat F1 | Strict chords | Cuts matched / proposed / annotated |
| --- | ---: | ---: | ---: | ---: |
| Jam2 fusion 7/8 | 98.46% | 33.33% | 14.29% | — |
| Jam2 country waltz | 88.34% | 90.57% | 95.54% | — |
| MDB swing | 99.39% | 100% | — | — |
| GuitarSet funk | 98.44% | 88.24% | 14.78% | — |
| Electric Cross | 63.22% | 45.62% | — | 4 / 8 / 11 |
| Playing God, first 104 bars | 99.40% | 98.08% | — | — |
| Reverie, first 120 bars | 92.82% | 85.02% | — | — |
| Giant Steps, provisional | 95.21% | 82.23% | 25.70% | 0 / 10 / 4 |
| Something | 99.48% | 100% | 69.08% | 1 / 3 / 6 |
| Here Comes the Sun | 94.55% | 94.12% | 77.71% | 0 / 3 / 9 |
| Tom Sawyer, provisional | 90.89% | 81.08% | — | 2 / 9 / 12 |
| Six new eight-bar clips, full analysis | 98.46% | 94.12% | 45.65% | 0 / 0 / 0 |

* In `holdout-01`, the fusion piece measured 125.99 BPM against 126
  but picked four pulses instead of the seven eighth-note pulses in the
  recipe. In `gp-holdout-01`, Electric
  Cross gave 129.89 BPM with unreliable local double and half time.
  Playing God and Reverie gave 137.01 and 150.03. The guitar scores
  provide no independent full-mix chord labels.
* `study-held-final` completed all three songs after the serializer fix.
  The analysis, selected sections and quantization on the two tracks that
  previously exported were identical on replay. `rush-holdout-01` uses the
  independently aligned Tom Sawyer reference. A short list of useful cuts
  and exact agreement with a published form are different goals. The large
  errors on Giant Steps include cuts over 20 seconds from a solo change.
  The spacing rule applies between internal cuts. A short intro or tail
  remains possible, including a 5.34 s opening section on Giant Steps.
* `instr-holdout` isolates a 16-bar All the Things You Are bass part and a
  Groove Motown performance. Exact pitch and onset F1 improved from 61.29%
  raw to 72.58% after processing. Grouped drum F1 moved from 88.55 to
  88.76%. This small comparison bypasses separation.
* `short-held` uses guitarist 05 and the first eight annotated bars of
  Rock2-85-F, Rock3-148-C, SS2-88-F, Funk1-114-Ab, BN3-154-E and
  Jazz1-200-B. Use the benchmark's `eight_bars` helper with each `05_`
  prefix, freeze hashes, then use `--private`. Full analysis matched
  80.00% of roots. On the original WAVs, `quick-auto-held` measured
  78.78% root, 45.35% strict and 52.99% harmonic identity. The six
  development previews in `quick-auto-final` scored 87.92%, 51.35% and
  65.67% respectively. Median wall times were 417/22 ms uncached/cached
  on validation and 388/21 ms on development. Some jobs overlapped, so
  treat these as observations on this machine.

### Held-out chord model comparison

Strict root and quality, weighted by labelled seconds, before full-song
context. Each row compares identical inputs. Columns with three values
show one, three and five folds. The BTC column uses the native CPU replay.

| Run | ChordMini BTC | Jiang | ChordFormer |
| --- | ---: | ---: | ---: |
| holdout-models, three stem mixes | 38.58% | 35.64 / 33.88 / 34.04% | 37.77 / 32.59 / 32.63% |
| short-held-models, six original WAVs | 45.35% | 36.32 / 45.66 / 48.29% | 44.14 / 44.51 / 45.04% |
| study-final-models, three full-song stem mixes | 52.45% | 44.60 / 46.54 / 48.13% | 44.89 / 45.16 / 44.36% |

* The alternatives helped on some inversions. One-fold ChordFormer matched
  24.09% of annotated inversion time on the three songs, five-fold Jiang
  18.24% and raw BTC zero. On the unseen eight-bar set, only 55.25% of
  labelled seconds were inside the BTC vocabulary. None of the three
  systems matched the literal quality outside it. No system correctly
  labelled the 200 BPM jazz excerpt under that strict definition.
* Median CPU feature extraction, inference and decoding for the full songs
  took 2.15 s with native BTC, 3.89 s with five-fold Jiang and 6.54 s with
  five-fold ChordFormer. Research timings include Python work and exclude
  checkpoint loading. One-fold Jiang took 1.28 s at the median. These
  are experimental comparisons on three inputs, not deployment budgets.

### Render and arrangement audit

Checked 54 cases covering 72.18 minutes including repeats and isolated
stems. The development runs above include `instr-04` and `drum-dev02`.
All 54 exported after the serializer correction, with zero measured source
gaps, overlaps or unstretched retries. The 50 earlier cases used the frozen
analysis worker. Four used the serializer update. The original failure
remains recorded above.

Parsed the physical JamJars and checked arrangement order, pattern counts,
the byte limit, and all 528 WAV headers across 132 banks. Each bank had
four equal-length stems. Maximum grid length error was 0.497 frames or
less. In 93 banks at least one endpoint or the pulse count lacked an exact
beat anchor. Those use interval endpoints. This verifies continuity and
duration, not the accuracy of every internal accent or the perceived
quality of stretching. The four-peer tests use deterministic fixtures.

### Where to stop and what to investigate next

* Keep the current native path. Added passes traded gains in one group for
  losses in others. Further threshold selection on this holdout would
  invalidate its independence. The evidence supports these changes on the
  tested material, with no claim of universal convergence.
* **Timing** remains most sensitive to alternating groupings, half time,
  pickups and partial bars. For a future comparison, prioritise estimators
  that expose local beat, downbeat and grouping evidence. Retain a review
  step before any project timing change. No change to live epochs, grid
  scheduling, network messages or bank timing behaviour in this work.
* **Harmony** still misses extensions, inversions and dense jazz. Jiang is
  the first candidate for a separate native prototype if desired. It needs
  a compatible frontend and decoder. ChordFormer requires DirectML parity
  and distribution terms to be resolved. No extra inference path ships.
* **Sections** remain based on sustained musical contrast. They do not
  identify lyrics, soloists or verse and chorus semantics. A next study
  should separate form annotations from changes of instrumentation, and
  test repeated returns against genuinely new complete songs. Do not
  tighten thresholds to fit specific artists. Revisit a structure model
  only after measuring its size, runtime and improvement over these cuts.
* **Instruments** still need better evidence for ghost notes, foot hats
  and overlapping bass notes. Use new isolated references and full mixes
  together before considering another model. No new weights downloaded
  beyond the two permitted chord families.

## Round 3 - Native Jiang and the two-model decision

### Decision and scope

Use the five-fold Jiang graph alone for full analysis and Find Chords.
At the time of this comparison the worker could still load ChordMini for
older packs. The subsequent package migration removed this fallback.
No changes to metronome timing, network protocols, epochs, section
thresholds or stem separation. The analysis and quick preview caches
now include the recognizer and have new format revisions.

Removed 982,531,834 bytes of ChordFormer downloads, checkpoints, exported
graphs and execution profiles. The historical tables and shared experiment
reports remain. The current comparison and export tools use only the
pinned Jiang tree. No recordings, reference transcriptions, individual
checkpoints or intermediate predictions belong in Git.

### What the benchmark measures

The primary metric is the percentage of labelled chord time with the
right root **and** quality, excluding reference rests. Spelling aliases
are normalized, inversions scored separately and omissions left distinct
in the strict score. A second identity measure tolerates some omitted
roots and fifths. A C9 prediction over C9 without a fifth can be useful
and still miss the strict comparison. Change F1 uses one-to-one matches
within 200 ms. Neither the references nor the reference beat grid enter
model inference, voting or decoding.

Used 27 already examined items for development, including earlier
holdouts. Froze the trial settings in `tools/jamtaster/chord_experiments.json`
before scoring the remaining ten round-two items and 12 newly reserved
Jam2 renders. Only the latter 12 were new to the entire project. They
cover bebop, swing, bossa, fusion, minor blues, funk, R&B, metal, country,
punk, modal groove and breakbeat. The 49 mixes contain 3,580.55 labelled
seconds. Each pair uses identical saved PCM16 other + bass audio, with
the original source and input hashes verified. Direct guitar tests use
original microphone recordings cropped by the annotated eight-bar grid.
Do not add their durations to the mix totals. No precise chord scores
were assigned to the purchased tab recordings without an independently
aligned reference for the harmony actually heard in the mix.

### Development iterations

* Exported the mean of five sets of six softmax distributions into a
  single 9,446,130-byte ONNX graph. The largest absolute differences
  from PyTorch on the deterministic export input were 0.00000358 on CPU
  and 0.00000114 on DirectML. Native inference uses a 252-bin hybrid
  constant-Q approximation, 512-sample hop at 22,050 Hz, 1,000-frame
  windows with context at seams and reflected short clips. It is a
  different frontend and context length from the earlier whole-song
  Python experiment. Compare the native rows within this round.
* The same decoder scored 55.33% on original development mixes and
  56.61% using the existing stem mix. A spectral tuning correction helped
  Blues For Alice by 8.2 points but reduced the pooled result to 56.38%
  and hurt short guitar. Removed it. The baseline allows a chord on frame
  zero so a short attack does not have to follow an artificial rest.
* Tested fixed change costs from 8 to 60, bass and suffix weights,
  recording-wide triad and voicing priors, no-chord costs and seventh
  preferences. Fixed penalties and unconditional priors traded gains
  across tracks. A lower change cost in uncertain passages plus a reduced
  preference for ambiguous silence reached 57.62%. Weighting seventh
  support by its prevalence in voiced frames reached 58.89%. The decoder
  keeps high-confidence silence and backtracks across window boundaries.
  It reports a second voicing and mean log-score margin for each event.
* Evaluated ChordMini as a soft vote before sequence decoding. Exact
  quality agreement gets full support and root-only agreement gets 35%.
  Compared constant support, weighting by BTC's margin and weighting by
  both that margin and Jiang's uncertainty. The two conditional strengths
  use factors 2 and 3. These are actual decoded predictions. No oracle
  selection using the target label was allowed.

| Matched input | Items | BTC | Fixed Jiang | Tuned Jiang | Conditional pair | Stronger pair |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Development mixes | 27 | 53.24 | 56.61 | 58.89 | 59.87 | 59.65 |
| Reserved round-two mixes | 10 | 60.89 | 69.68 | 70.41 | 69.55 | 69.85 |
| New Jam2 forms | 12 | 51.75 | 54.78 | 55.63 | 57.51 | 57.84 |
| Both evaluation groups | 22 | 59.04 | 66.66 | 67.42 | 67.11 | 67.42 |
| All mixes including development | 49 | 55.83 | 61.11 | 62.71 | 63.11 | 63.13 |
| Reserved eight-bar microphone clips | 18 | 39.62 | 45.31 | 45.19 | 45.18 | 45.31 |

The additional model helped on some shorter arrangements. On the 22
evaluation mixes, the stronger pair raised the per-track mean from
60.91% to 62.17% and change F1 from 73.68% to 75.00%. Its duration-weighted
root score fell from 79.09% to 78.97%. The simpler conditional pair gained
on 11 items and lost on four by more than 100 ms, including a 12.43 s loss
on the techno contrast. Neither constant nor confidence-only support
improved duration-weighted quality (both 67.03%). The mixed result and
the extra runtime argue against enabling a second model.

Cold four-thread CPU adapter totals on 3,608.56 s of mix audio were
70.33 s for Jiang plus 48.91 s for BTC, about 70% additional serial work
before combining. The median across the 18 reserved guitar recordings
was 0.289 s for Jiang and 0.330 s for BTC. These measurements include
graph initialization, preprocessing, inference and decoding. They exclude
process startup, audio loading and the later Jam2 context pass.

### Native worker results

The full path follows decoding with voicing checks, beat alignment,
local chord context, repeated qualities and bass support. Find Chords
skips stem separation and beat tracking. The quick path recognizes an
unmetered A minor arpeggio and returns no chords on the silence test.
Round-trip JSON precision preserves the exact end of the final partial
phrase. Jam2 now parses dominant elevenths and suspended sevenths.
Black-key dominant elevenths use flat roots, preserving Jam2's existing
meaning of C#11 as C with a raised eleventh.

| Matched full analysis | Exact % | Root % | Identity % | Change F1 % |
| --- | ---: | ---: | ---: | ---: |
| Previous ChordMini pipeline, 37 | 56.71 | 72.14 | 57.37 | 64.64 |
| Jiang pipeline, same 37 | 63.71 | 75.80 | 64.23 | 69.83 |
| Jiang pipeline, 12 new Jam2 renders | 56.48 | 64.85 | 56.48 | 79.63 |
| Jiang pipeline, 22 evaluation mixes | 67.89 | 79.09 | 68.13 | 73.68 |
| Jiang pipeline, all 49 | 63.06 | 74.80 | 63.53 | 70.76 |

Exact quality improved on 24 of the original 37. Come Together rose from
50.07% to 85.23% and Blues For Alice from 15.34% to 23.47%. Giant Steps
fell from 25.70% to 18.02%. The 14-bar fusion render also lost 11.55
points. ChordMini has useful independent evidence, especially on some
jazz and fusion material. The tested agreement and uncertainty rules
could not select the better source consistently. Only two development
items had mean maximum triad probability below 0.5, with none in the
22 evaluation mixes. That leaves little support for an automatic retry
based on low average confidence.

The 49 chord stages took 162.87 s in total using DirectML with 19.47 s
in accelerated calls. Median Jiang load time was 3.91 s. Loading overlaps
other stages, so these timings are not additive. The full worker benefits
from the existing parallel loader. A new process for a short recording
defaults to CPU unless the caller asks for a specific device.

### Quick previews and voicings

For Find Chords, a sustained, isolated set of strong spectral peaks can
correct the quality while preserving Jiang's root and any named inversion.
Require the defining notes and reject competing peaks. Permit the perfect
fifth to be omitted from ninth voicings. Full mixes retain the stricter
existing checks because independent instruments can supply unrelated notes.
The synthetic tests cover 16 qualities, including suspensions, altered
dominants and ninths, in eight short clips. On the four initial controls
exact recognition rose from 50.39% to 99.39%. On four variants with
different string order, levels, tuning, roots and sample rate it rose from
44.39% to 92.96%. Treat these as controlled tests of the decision rule.

The 36 GuitarSet eight-bar microphone excerpts are more representative.
These include six initial clips, 18 comparison clips and 12 additional
performances. The latter 12 test new performances of related repertoire.
Across all 36, raw CPU BTC scored 46.74% exact and 80.88% root. The final
Jiang preview scored **50.72% exact, 87.36% root and 57.75% identity**.
The stricter voicing check improved identity from 56.54% and left strict
accuracy unchanged. On the last 12, identity rose from 65.06% to 67.77%.
Some extra notes were wrong, including a G9 over a rootless G7. Controlled
chords remain much easier than played voicings. Median worker latency
including process startup was **364 ms cold and 21 ms cached**, with
defaults on this machine. No stems or full analysis were generated.

### Section and timing checks

Jiang's chord stream affected the detector's estimate of normal
variation. The first full pass lost two measured joins on the rock/fusion
contrast. Collapsing inversions or retaining only roots did not restore
them. Both joins still had sustained drum, chord and stem-level evidence.
Use the existing two-deviation margin when both drum and chord contrasts
reach 0.5 and stem-level change reaches 0.24. The ordinary three-deviation
margin, absolute tests, spacing and short-recording exemption remain in
place elsewhere. No song names or expected forms enter the rule.

The final native replay of the four development contrasts restored both
joins and found six of six with zero extras. Chord scores were identical
before and after the section change. The reserved contrasts found five
of six with no extras in the main pass, missing a return in the boombap
and R&B example. Neither repeated performance split. A diagnostic replay
of the contrast rule on saved features indicated no additional changed
cuts across the other runs. The last section adjustment was rerun through
the worker on the four development contrasts, not the entire collection.

Compared all 53 full worker reports (49 with chord references) against
the prior runs, including the fixed-decoder pass for the 12 new forms.
Beat and downbeat positions differed by less than 0.000000001 s. Tempo,
meter and pulse region values matched within JSON rounding. All 49
chord-source hashes matched and no scored export had a source gap or
overlap. Some section boundaries moved and two reports had changed bass
event counts, as chord context feeds both. No live timing edits.

### Verification and stopping point

* Release build passed through `compile.cmd`. All 11 targeted CTests
  passed with `JAM2_TEST_DIRECTML=1`, including native model parity, GUI
  symbol parsing, worker, pipeline, cache and download checks and both
  exactly-four-peer sharing and jam sync integrations. Re-exporting the
  averaged model reproduced the staged SHA-256.
* The optional accuracy CTest passed for the matched captures, worker
  runs and final quick previews. One section rescore inherited the
  previous guitar experiment path and correctly rejected missing
  alternate predictions. Scoring the same outputs in a fresh process
  with just the run directory passed.
* Local evidence uses `jn1-` and `jq1-` captures, `locked-` experiment
  scores, `jt3-` full runs, `jt4-changes-base` for the section replay
  and `qt3-` and `qt4-` for quick voicing comparisons. See
  [benchmark instructions](tools/jamtaster/README.md).
* Stop here on this material. Further model selection needs new
  independent dense jazz, ambiguous inversions and isolated guitar
  voicings. Retain the exact and identity scores separately. The present
  evidence supports one active model and does not establish an absolute
  accuracy ceiling.

## Jiang-only package and follow-up priorities

The production worker, Find Chords, the native scorer and the release
model list now use Jiang as their only chord recognizer. Keep the previous
BTC scores and vocabulary subset for historical comparisons. New captures
contain only Jiang events and probability matrices. The fixed, sequence
and solo decoder experiments still run locally.

The dialog offers **Update models** for a ChordMini installation missing
Jiang. It shows the full archive size and describes the replacement before
approval. The installer verifies the downloaded pack, installs it and then
removes the old graph and its JSON sidecar. A check alone never removes
files. If a valid Jiang pack already contains old files it works offline.
Installations without either graph get the ordinary download flow.

### Rhythm review of the frozen round-three results

Recounted matched, predicted and reference events from `jt3-unseen-base`,
`jt3-songs-base` and `jt3-forms-3` at 70 ms tolerance. Across these 22
evaluation mixes, beat F1 was 92.04% (2,678 matches, 2,728 predictions,
3,091 references) and downbeat F1 was 87.15% (695, 847, 748). Only
16 had a single reference BPM. Fifteen were within 0.23 BPM. These are
existing measurements on a different set from the early development runs.

On the 12 new Jam2 forms, beat F1 was 97.27% and downbeat F1 was 83.68%.
Eleven tempos were within 0.23 BPM. Punk ran at 98.07 against 196 BPM,
with two pulses per bar instead of four. Bossa and country 6/8 both
returned four instead of two. Bebop had the right pulse count and
214.22 against 214 BPM but only 25.5% downbeat F1.

1. Test alternative local pulse speeds, bar starts and subdivisions
   together. Use sustained agreement across drum attacks, bass, guitar
   and neighbouring bars. Score tempo, grouping and phase independently
   on fresh examples. Check internal bar anchors on export before
   applying any grid changes. Keep this work outside live sync and epochs.
2. Mark audible, sustained musical changes independently of score labels.
   Include repeated grooves, solo changes over a fixed backing and short
   clips with no change. Track extra cuts and missed returns separately.
3. Measure bass octave and overlapping note errors, ghost snares and
   hi-hat attacks on isolated recordings and the same parts separated
   from the mix. This can distinguish transcription errors from leakage.
4. Extend the chord references with independent played inversions,
   rootless voicings and dense jazz. Keep track of false added notes
   alongside exact quality, bass and root agreement.

### Migration verification

* The Release build and nine focused CTests passed, including packaging,
  CPU and DirectML models, the dialog, download failures and cancellation.
* Reused the hash-matched stems of six eight-bar guitar clips in
  `jiang-only-01`. All final scores, pulse regions, section counts and
  BPM matched `jt3-short-final`. All six remained whole. Replayed the
  three decoder variants from fresh original-audio Jiang captures.
  An initial attempt to score with capture mode still set rejected the
  nonempty directory. Running scoring alone succeeded.
* Verified the application and full model archives locally. Both pin
  `models-91739b69827fd918`. The model ZIP is 486,933,559 bytes and
  contains ten verified ONNX graphs, their sidecars and the notice.
  No upload. Publish the matching model release with the app rollout.

## Round four - harmony, musical timing and integrated validation

Approved scope on `jamtasting`, starting at `5a4e7d9`. Retain the existing
models, procedural voicing choices and live clock. The target for riffs is
the implied chord, including meaningful bass changes. Do not infer exact
fingerings or store individual strings. Keep audio and transcriptions local.

- [x] Freeze matched development and evaluation baselines, including
  isolated and separated performances. Keep old results as regression data.
- [x] Share the quality vocabulary across analysis and Jam2. Test
  contextual riff and quick recognition on distinct performances.
- [x] Compare local pulse speeds, beat phase, bar starts and subdivisions.
- [x] Represent discrete meter, grouping and tempo changes independently
  of musical cuts. Edit in the metronome and retain through JamJar conversion.
- [x] Verify sample continuity and grid integrity for seeks, loops, recording,
  arrangement, timing transitions and exactly four peers including impaired
  networks and late joins. Discuss any fundamental sync redesign first.
- [x] Test conservative musical boundaries with repeats, breaks and returns.
- [x] Tune bass note onset, octave and overlap decisions.
- [x] Tune percussion attacks, lane decisions and dynamics.
- [x] Evaluate retained settings on reserved recordings and report accuracy,
  speed, resource cost, export behaviour, regressions and remaining limits.

### Frozen split

Use `--round4 development` and `--round4 evaluation` for six Jam2 forms,
two A-B-A arrangements, one repeated control and two MDB mixes per split.
Use `--guitar4` with the same split names for six separate eight-bar
performances each. The backing repertoire can recur. Use the corresponding
`instruments.py --round4` for two FiloBass, two Groove and the two matching
MDB drum-only performances per split. Only labelled kick/snare events
are compared between MDB mixes and stems. Never count the paired recordings
as independent songs. These split names distinguish tuning use within
round four, and imply nothing about upstream training. Reserve evaluation
scores until candidate settings are locked. Recheck the previous private
Spiritbox and Polyphia alignments for beat, grouping and boundary regressions.
Avoid using guitar tabs as full-mix chord truth.

### Baseline checks

The 11 new development mixes (`r4-dev0`) took 211.2 s of worker time
with separation. Beat/downbeat F1 was 88.82/74.73%. Three of four musical
joins were proposed, all correct within 500 ms. One of four changes in
pulse speed or grouping matched. Across nine chord-labelled mixes exact
agreement was 47.97% and root agreement was 63.27%. The 60 BPM five-pulse
piece was counted in two at 120.1 BPM. Six short performances (`r4-gtr0`)
scored 98.97/96.00% beat/downbeat F1, 66.19% strict, 71.75% identity,
95.00% root and zero cuts. Quick original-audio results (`r4-quick0`)
were 64.44%, 68.26% and 93.94%. The rock excerpt with seven single-note
reference labels is useful for root tracking but says little about quality.

On two development FiloBass performances (`r4-inst0`) raw and final
pitch/onset F1 were 63.78% and 72.20%. On the two Groove recordings
drum F1 fell from 78.64% raw to 77.85% final. The slow performance had
65 spurious tom predictions, including 27 added by repetition repair.
The matched MDB recordings scored 98.02% kick and 85.04% snare on
isolated drums, 98.01% and 81.28% after separation. The isolated runs
used CPU and the full mixes used DirectML, so repeat with the same
provider before assigning the difference solely to separation.

### Recognition candidate 1

Added a shared chord vocabulary, explicit power-chord evidence on isolated
guitar, conservative bass octave checks against the waveform, weak duplicate
tom suppression and a prospective pulse-speed check. Kept Jiang as the sole
chord model. Four deterministic riff exercises per split supplement the real
recordings. On development riffs strict agreement rose from 74.89 to 92.54%,
with 98.92% root and 28/28 changes. Treat this as mechanism coverage.
Six real performances stayed at 66.19% full and 64.44% quick. The previous
short set stayed at 51.88% quick. No evidence of a general guitar quality
gain on these recordings yet.

Development bass improved from 72.20 to 74.69%, drums from 77.85 to 81.47%
(36 fewer events, two more correct). Previous seven instrument cases
scored 75.51% bass (+3 matches) and 86.63% drums (unchanged). The other two
stayed at 72.58% bass and 88.76% drums. Eleven mixes with reused stems
took 98.64 s. Pulse changes improved to 2/4 correct with four proposals.
Beat/downbeat, section and chord totals were unchanged. Native units,
metrics, GUI, idea, pipeline, worker, dialog and model Release CTests passed.
The shared table owns its tone arrays by value after a failed MSVC test
for Am7 over A exposed a lifetime error in the initial implementation.

On the older twelve-form set, 196 BPM punk now measures 195.81 in four
(previously 98.07 in two). Beat F1 rose from 97.27 to 98.73%, downbeats
remained at 83.68% and exact chord time slipped from 56.48 to 56.43%.

### Section timing storage

Compiled bar changes use integer BPM, numerator, denominator, units per
tempo pulse and a grouping accent mask. A mapped bank owns its local changes.
Bar 1 retains the established metronome pattern. Saved timing is version 2
only when changes exist, so older readers reject maps they cannot interpret.
Tested rollback, clearing, inheritance, shared metadata, source padding,
44.1/48/96 kHz frame inverses across 512 beats and compound/grouped bars.
Release looper project, prepared mix lifecycle, JamTaster reference and
arrangement editor CTests passed. Playback and UI integration follow.

### Mapped playback and editing

Metronome Timing map edits later bars in the active section while stopped.
A three-slot exchange publishes immutable timing to the output callback.
Source frames drive the clicks, including in-block changes, seeks, listening
speed and wrapped punches. Count-in retains the opening pattern. No shared
epoch or network timebase change. The editor grids and waveform ruler now
use the same bar indices. The audio waveform itself stays at its existing
position on a manual edit. Track Sync carries the map with the song.

Release tests passed for actual modal save/cancel and grouping errors,
seven-beat grid expansion, waveform mouse seeking, the mapped audio stem,
half/1.5-speed looped punches, recording workflow, project and listening
tools. Multi-peer validation and cross-bank arrangement checks follow.
The earlier four arrangement pairs retained all 6 labelled boundaries and
no extras. Only 2/4 grouping/tempo changes matched in those four pairs.

### Export and peer evidence

For time-stretched conversions without a BPM or meter override the exporter
now accepts whole local bars only when adjacent source anchors, pulse count,
timing and support agree. A counted pulse uses the existing quarter-note
convention. Written compound or asymmetrical groupings remain editable.
The real worker wrote 160 beats for the second J-pop section, including
a local 176 to 160 BPM return. The first change still registered one bar late.
Native export tests cover a single 4/4 to 5/4 section, 36 beats and 128000
frames at 8 kHz. A duplicate onset/downbeat repair protects the subsequent
grid. Four-peer jam sync and the extended four-peer JamTaster sharing
integration passed. The latter applies a grouped 7/8 map, reads the song
back from all four programs and checks retention through partial updates.

### Arrangement and recording

When a prepared arrangement crosses a timing change, bank.switch can
carry a source offset relative to the existing epoch. Project it through
the current speed and render offset. Schedule the click pattern and audio
against the same frame. Ordinary launches keep the original message.
Trim changes past the new endpoint after shortening a section. Use local
bars in fixed-length capture and performance previews.

All 11 targeted four-peer integrations passed, including transport recovery,
jam sync, seeking under impairment, track edits, listening tools, empty
loops, loopback capture, automatic and manual sharing, and JamTaster import.
The four-peer import check verifies metadata. Separate native scheduling
and callback tests verify projected frames and rendered clicks. The 20
targeted Release unit checks passed after the preview update. An independent
WAV header and JamJar timing check of 124 development lanes matched to the
frame, with contiguous selected source intervals.

### Seek and callback follow-up

The mapped arrangement endpoint follows a manual prepared seek, including
the prepared speed. Added a two-slot PCM test across four callback offsets.
The final sample of a grouped 7/8 bar and first sample of a 150 BPM bank
are adjacent. The first new click and next beat use the new source phase
and the epoch is unchanged. This is a callback test, separate from the
four-peer program tests. Both this test and the workflow check passed.
One existing stopped-playback listening test missed its staging event
and subsequent commit. A standalone repeat and four consecutive Release
repeats passed unchanged. The cause of the intermittent failure is unknown.

### Locked recognition settings

Worker SHA-256 `4a123c0f92b57a2058c4752e9e3982d5307de44b51b8647dbde3d9cbec8ec5a6`,
tempo revision 12, harmony revision 3. Freeze these settings before reading
round-four evaluation scores. Full runs use DirectML with four worker threads and
verified separation outputs reused. Isolated comparisons use four CPU
threads and quick runs use application defaults.

- A crowded tracker needs one coherent pulse and independent bar evidence.
  An enclosed half-speed passage needs matching outer tempo and phase,
  aligned existing beats, and stronger attacks at missing pulses. A change
  to a syncopated groove can have weak alternate beats. Require stronger
  evidence than continuation of the old speed. Do not resolve every
  double-time ambiguity from BPM alone.
- Repeated material can corroborate a boundary when harmony, bass, drum
  pattern and tempo agree with an earlier passage. For 24 to 32 bars
  require unusually strong contrast, sustained timing support, at least
  eight bars and 12 seconds each side. Clips under 24 estimated bars stay
  whole. Timing changes alone cannot trigger a musical cut. A large song
  may still require extra banks for the 512-unit project limit.
- Restore optional fifths for altered ninths. A recurring weak minor third
  protects a played minor chord. These checks reversed a 58.42 to 57.40%
  regression on twelve guitar excerpts and 96.00 to 91.90% on eight
  extended-chord fixtures. Controlled development riffs reached 95.43%
  strict, 98.92% root and all 28 changes. Four earlier played sets of
  6, 6, 12 and 12 performances measured 51.88, 49.95, 42.89 and 58.42%
  strict respectively. No general increase in real guitar accuracy.
- Before the shorter-piece exception, the 11 development mixes reached
  99.46% beat and 88.21% downbeat F1. All four timing transitions were
  located. The bossa middle was still counted in four rather than two.
  A corrected beat count brought the piece down to exactly 32 bars,
  preventing both large musical changes from being considered. Added
  positive and negative native cases for this length and reran the mixes.

### Count-in race

A second four-peer run found an intermittent failure on bars 5 to 9 of
the empty-loop recording test. The recorder reported a 4422 ms marker
with prepared source frame 0, outside the expected [192000,384000) range.
Its log showed a stopped load after the host scheduled RecordStart.
The workflow could queue an immediate stopped swap behind a future seek
and play. Retain the scheduled frame and recording cursor from submission
through the first engine snapshot. Clear the pending attachment on
cancellation, stop or commit. The deterministic workflow test covers the
listening and recording peers, including rejection before submission
completes. The four-peer empty-loop start test then passed three consecutive
runs with its original bounds and timeouts.

### Evaluation and regression results

The 27 development and 27 reserved WAV hashes are disjoint. Each side
includes 11 mixes, six GuitarSet excerpts, six instrument studies and four
controlled riffs. Some performances and backing material are related.
The isolated MDB drums and their mixes describe the same performances.
The old commercial and study recordings are separate regression checks.
These figures do not indicate model training independence.

The frozen comparison uses micro F1 from matched event counts at 70 ms
for beats and downbeats, 50 ms for instruments and 500 ms for musical cuts
and region onsets. Chord percentages are weighted by reference duration.
The first two columns below are development results, the last two are
reserved. There are only two changing arrangements in each new mix set.

| Measurement | Before | Locked | Reserved before | Reserved locked |
|---|---:|---:|---:|---:|
| Mix beats | 88.82% | 99.46% | 89.33% | 89.33% |
| Mix downbeats | 74.73% | 88.21% | 82.91% | 82.91% |
| Single BPM within 1 | 6/7 | 7/7 | 7/8 | 7/8 |
| Correct pulse count on fixed examples | 5/7 | 6/7 | 5/8 | 5/8 |
| Musical cuts matched / proposed / expected | 3/3/4 | 4/4/4 | 1/2/4 | 1/2/4 |
| Local changes matched / proposed / expected | 1/2/4 | 4/4/4 | 0/0/2 | 0/0/2 |
| Full mix strict chord | 47.97% | 47.96% | 76.07% | 76.07% |
| Guitar full strict | 66.19% | 66.19% | 56.65% | 56.65% |
| Guitar quick strict | 64.44% | 64.44% | 56.49% | 56.49% |
| Controlled riff strict | 74.89% | 95.43% | 77.77% | 84.58% |
| Isolated bass pitch and onset, CPU | 72.20% | 74.69% | 69.83% | 70.69% |
| Isolated Groove drums, CPU | 77.85% | 81.47% | 89.91% | 89.91% |

The strong development rhythm gain is concentrated in a few examples.
The 60 BPM piece now counts in five, the fast bebop grid loses excess
subdivisions, and the bossa transition lands at 17.46 s instead of 31.10 s.
Finding a change says nothing about its correct grouping. The bossa middle
still counts four against two. On the reserved set, the modal change
is missed and the 172 BPM jazz blues is heard at 85.94. The house to
country arrangement has two cuts with only one on target. Both repeated
controls and all twelve short guitar performances remain intact.

On reserved guitar, quick identity and root agreement were 59.34% and
86.62%, compared with 59.45% and 85.35% full. The controlled fifths
exercise alone rose from 0 to 36.4% strict on the reserved variation.
Five of seven same-root quality changes were found. The overall 84.58%
on the four exercises would overstate fifth recognition in isolation.

### Instrument error review

- Bass predictions within 50 ms but exactly an octave away, without an
  exact pitch match in the same window, fell from five to two on development
  and five to four on evaluation. No adjacent notes overlapped by more
  than 1 ms on these four performances. Retain current overlap handling.
- On the reserved Groove pair, 20/59 snare or rim notes below MIDI velocity
  50 matched, compared with 56/56 at or above 50. Hats matched 292/298
  with 328 predictions. Snare velocity mean absolute error was 10.24 on
  111 development matches and 5.28 on 76 reserved matches. A linear
  energy conversion gave 16.46 and 13.93. Interpolating between existing
  quiet and loud thresholds gave 12.48 and 5.38. Keep the current dynamics.
- DirectML reruns of isolated MDB drums measured 98.02/85.04% kick/snare
  on development and 97.81/81.70% reserved. The corresponding separated
  mixes scored 98.01/81.28% and 77.67/74.87%. The gap is substantial on
  the latter pair even using the same provider. No separator change.
  Isolated DirectML bass scored 75.21% and 70.69%. The raw CPU baselines
  in the scorer should only be compared with CPU post-processing.

### Post-lock checks and export corrections

The frozen figures above remain the comparison. The older three-song
regression suite (Octopus's Garden, Oh! Darling and Maxwell's Silver
Hammer) retained 78.15% strict chord and 94.14% root. The reserved round-four
scores were opened only after the recognition settings were locked.

The older repeated blues control exposed one false boundary. Two and four
pulses at the same speed are already ambiguous for timing export. Revision
13 applies that rule to section evidence too. Reran the seven cases that
had such a transition. The blues cut disappeared and Limelight matched four
of fourteen markers with six proposals. Across the older eight arrangement
tests there are 11/12 matching musical cuts with no extras. Only 2/8 timing
changes match there. The commercial marker lists are a different target to
a player's judgement of significant musical changes.

| Legacy regression recording | Beat F1 | Downbeat F1 |
|---|---:|---:|
| Playing God, first 104 bars | 99.4% | 98.1% |
| Reverie, first 120 bars | 98.6% | 94.0% |
| Electric Cross | 63.2% | 45.6% |
| Blessed Be | 99.0% | 99.5% |
| Genesis, first 128 bars | 72.4% | 58.1% |
| Limelight | 95.5% | 1.2% |

Reverie previously scored 92.8/85.0%. Its enclosed half-speed passages
fit the surrounding 150 BPM grid. Electric Cross matched 1/11 tab markers
with four proposals, previously 2/11 with five. Blessed Be retained four
matches with five proposals. The old commercial runs used ChordMini and
these runs used Jiang, so section differences cannot be attributed solely
to this round. Genesis still counts the opening at 90 instead of 180 and
the Limelight reference phase is uncertain. No tab-derived chord scoring.

Five additional cropped development checks use the J-pop arrangement
at beat offsets 32, 0 and 16 for 80, 92 and 88 beats respectively, and the
rock to fusion arrangement at offsets 16 and 0 for 72 and 98 beats.
Revision 14 accepts a file boundary one measured pulse after the final
attack within 7%, only with complete supported bars and consistent lengths.
It leaves detector events unchanged. A short excerpt also needs sufficient
actual bar starts to qualify for a cut. All five remained one bank.
The 72 and 98 beat examples switched to 5/4 at bars 9 and 13. The longer
two J-pop clips switched to 175 and 176 BPM against 176 expected. The
80-beat crop retained the fixed grid. All 20 WAV lengths matched their
saved grids exactly. These five deliberately selected checks exercise
export logic and cannot estimate recognition rates on arbitrary songs.

### Final timing and export measurements

The revision 14 rerun used the same input hashes as the locked runs.
All case scores for the eleven reserved mixes and six reserved guitar
clips were identical to the locked results after excluding runtime.
The mix rerun reused verified stems and took 175.85 seconds for 808.79
seconds of input. This excludes separation.

- Find Chords on twelve eight-bar performances took a median 0.374 s
  including process startup on CPU, or 0.022 s on a cache hit.
- DirectML with fresh separation and full analysis of the six reserved
  clips took 58.87 s for 109.21 s of audio. Median time was 9.28 s
  versus 9.26 s before. Concurrent GPU work brought the same six to
  84.26 s, so use the isolated run for comparison.
- Local round-four working files occupy about 14 GB, including copies of
  rendered audio and cached runs. They are ignored by Git. No private
  recordings or annotations are part of the release.

`tools/jamtaster/audit_exports.py` independently checked 66 full cases,
118 selected sections and all 472 WAV lanes. The selected source intervals
had no gaps or overlaps. Every WAV length matched its saved grid to the
frame. A further seven regression reruns (80 lanes) and the final
eleven mixes and six clips (76 lanes) passed the same checks. Reruns
do not enlarge the sample count.

None of the 66 original conversions wrote a change within a bank.
Only the targeted crops above demonstrated automatic changes within
one section. WAV length checks establish grid consistency.
Meter recognition needs a separate musical reference. The export policy favours leaving
uncertain changes for manual correction over moving the user's grid.

### Stop during post-recording synchronisation

One repeated four-peer track edit timed out after the creator stopped
playback following a new take. Peer four observed Stop at frame 4467072,
then restarted alone at 4502992. A rerun passed before the fix. Logs
show the restart but cannot identify which deferred callback requested it.

A recording resync response could be delayed either on the network or
while the local file and mix workers were busy. The recording workflow
now discards that request or reply when a newer live transport action
arrives. Stop also clears pending mix and asset restart requests. No
wire changes were needed for this fix. Native tests cover both arrival
orders, local stop before the next engine snapshot, and fresh replies
that must still apply once. The four-peer test checks all transports
again after the subsequent take edits and file work settle.

### How to read the guitar scores

On the six reserved Find Chords clips, compare the chord taking the most
time in each reference span with the note labels. The scores below still
use the full interval overlap, including missed time.

| Eight bars | Root | Identity | Strict |
|---|---:|---:|---:|
| SS3 at 84 BPM | 97.6% | 97.6% | 97.6% |
| Funk3 at 98 BPM | 43.3% | 8.5% | 0.0% |
| Rock3 at 117 BPM | 98.1% | 73.5% | 73.5% |
| Jazz2 at 110 BPM | 91.3% | 34.6% | 34.6% |
| BN2 at 166 BPM | 90.5% | 12.5% | 0.0% |
| Rock1 at 90 BPM | 99.8% | 99.8% | 99.8% |

Identity allows omitted roots and fifths in the reference and retains
the extensions. In Jazz2, Jiang often captured part of the harmony,
including D#m7 for D#m9 and G#7 for G#13. It also gave C#7 for C#maj9,
which changes the seventh and can mislead a player. In Rock3 it gave Gm
over a G5 reference. On Funk3 the D major interval had no chord at all.
Treat weak thirds, altered sevenths and missing attacks as separate
problems. These six examples have now been reviewed. Reserve new audio
before using the errors to tune another candidate.

The next model comparisons worth considering are downbeat and meter
tracking on odd and changing passages, followed by chord extensions
and quiet percussion. A larger section model would first need independent
labels for the changes a player actually wants. No new models were used.

### Release validation completed

- The focused Release run passed 27 native unit checks and the four-peer
  sharing integration. The corpus CTest passed on both revision 14
  reserved sets and on the isolated performance rerun.
- All eleven selected four-peer workflows passed during this round.
  Separate metronome runs passed for the baseline, jitter, reordering,
  leader audio loss and listener compensation under burst loss.
- After the post-recording change, the six recording, editing and loop
  integrations passed. The strengthened track edit test passed again
  (93.34 s). All nine final checks passed, covering two accelerated grid
  simulations including late joins, five transport and recording units,
  four-peer jam sync and four-peer JamTaster sharing.
- These checks use fake audio, injection and native callback tests.
  Physical interface latency and end-to-end mapped playback with four
  live musicians remain unmeasured. Peers need compatible builds for
  mapped projects. No live clock or epoch redesign was required.

## Round five - Explore This and rhythm interpretation

Start at `2963114` on jamtasting. The only new model is CPJKU
Explore This final0. Keep separation, the live clock, transport and epochs
unchanged. Compare to the actual Beat This final0 path with revision 14
post-processing. Do not use reference BPM, signatures or cut times at
inference.

- [x] Freeze new development and reserved audio by SHA-256, alongside
  the older 66-case regression set. Include Jam2, MDB and eight-bar
  GuitarSet performances. Count paired arrangements as related music.
- [x] Convert one checkpoint. Verify outputs and measure CPU and DirectML.
- [x] Test independent beat/downbeat decisions and sequence decoding.
  Compare contextual combinations on the same inputs. Inspect half and
  double tempo, false changes on steady music and bar starts separately.
- [x] Lock settings before opening the new reserved scores. Check normal
  and difficult music, cost, full export, short clips and the native
  Release tests. Decide the product default from measured tradeoffs.

Upstream [paper](https://arxiv.org/abs/2610.14817) and
[implementation](https://github.com/CPJKU/explore_this) describe a local
pulse grid and 280 alternatives per pulse. The design can express one to
four subdivisions per beat, each with a phase, and one to seven beats per
bar, each with a position. A grouping is insufficient to infer the written
denominator or the intended accent pattern. Include first bars and short
clips in our measurements even though the paper discards five seconds.
The [SMC error analysis](https://arxiv.org/abs/2605.12287) motivates keeping
alternative tempi and testing continuity without imposing one fixed speed.

### Conversion and first comparison

CPJKU final0 SHA-256
`ca262c9848f0b8c232bc82eb22bf4f024011487c8155a0b716b98a1608438ed0`
is 78,039,686 bytes. The fixed-window ONNX graph is 29,888,548 bytes.
Two conversions gave the same SHA-256
`3c1967434ab55eff4581597856e7065efad6237441dc0b228a07d889c06affde`.
Against PyTorch on twelve first windows of up to 30 s including the six
commercial rhythm tests, CPU and DirectML ONNX Runtime 1.22.0 gave
identical masks and threshold beat/downbeat decisions. Maximum absolute
state logit differences were 0.002404 and 0.001085 respectively.
This checks conversion on identical input tensors, separately from the
Windows worker's native preprocessing and runtime.

The native test uses the same 50 Hz log mel input for both models.
Explore This sees fixed 30 s windows with centred joins in overlapping
context and right padding for short clips. Compare softmax thresholding
to a maximum-likelihood sequence with a 0.1 uniform jump probability.
Checking the expected predecessor and the best global state at each
pulse avoids a 280 by 280 matrix. Both decoders use the existing downstream
timing repairs. No developer Python dependencies are needed at runtime.

First development run `r5-d0` on 22 inputs, 1,103.4 s of audio, gave
beat/downbeat F1 of 92.07/83.66% for the baseline, 90.56/78.41%
for threshold and 90.83/78.74% for sequence. Complete bars were 64.01%,
53.82% and 55.86%. Sequence recovered the 166 and 200 BPM eight-bar
performances from half tempo and lost the 230 BPM bebop pulse.
Keep Beat This as the control and test combined evidence.

### Model selection protocol

Freeze inputs as the SHA-256 of the ordered, concatenated lowercase WAV
digests (no separators). The local manifests and all recordings stay out
of Git. No weights were trained. The two groups have no WAV hash in common.

* Development and regression, 192 cases, `r5-training`,
  `765e0dd2be2cf3c9d040fe383077a38699e7278e2090c0d0530fcba0b57f6ecd`.
  22 new development examples plus 69 additional fixed Jam2 renders,
  35 GuitarSet excerpts and the previous 66 cases.
* Reserved, 156 cases, `r5-reserved`,
  `1be0fa486ef1866b557e4b27e8b8ddd2c37cb721e292590d9e4c21fa66dc66b3`.
  22 new examples, 69 additional Jam2 renders and 65 GuitarSet excerpts.
  Both 22-case sets contain eight fixed mixes, five changing arrangements,
  one repeated control, five MDB recordings and three eight-bar clips.
  Different renders can share arrangements. GuitarSet musicians play
  related material. These are paired checks, not independent song counts.

Compare 70 ms beat/downbeat F1, adjacent complete bars, fixed BPM within
one, exact pulses per bar and annotated change starts within 500 ms.
Separate rhythm model selection from the new single-model corrections.
Require a useful gain in bars or timing on reserved recordings over
corrected Beat This, without a material loss of ordinary pulse accuracy.
Check cost and inspect individual losses. Otherwise ship one model.

Direct score fusion (clipped local Beat This logits weighted by 0.65
in sequence decoding) scored 83.72/69.00 on the older 66 versus
91.20/78.04 for Beat This. Reject that approach. Check a second grid
only where bar coverage is poor or strong midpoint attacks suggest a
half-tempo reading. Prefer a sustained alternate with shared anchors.
Protect supported odd meters. Use the same measured onset evidence and
shared spectrogram in both paths.

For a missing inner grouping, test measured bar boundaries with
multi-scale spectral changes, pulse agreement, attack contrast and
repeated spectral accents. Contrast 3, 5 and 7 against competitors
including 2 and 4, correcting for the number of phase groups. Limit
repairs to one strong enclosed passage of at least eight bars. Reject
changes that would extend already established mixed meters. In early
passes an apparent triplet pulse extended across the return to four,
and a five-beat passage displaced correct earlier bars. Check both
ends of the candidate and preserve well-supported changes. No named
song sections or assumed verse/chorus order enter the decision.

### First locked results and follow-up

At `32cb070` the 156 reserved inputs (5,092 s) scored as follows.
Changes are matches / predictions / expected for annotated changes.

| Method | Beat F1 | Downbeat F1 | Complete bars | BPM | Pulses | Changes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Beat This | 91.02 | 79.68 | 71.76 | 124/146 | 120/146 | 3/7/10 |
| Beat This with meter repair | 91.02 | 79.68 | 71.76 | 124/146 | 120/146 | 3/7/10 |
| Explore This threshold | 88.34 | 80.17 | 68.21 | 121/146 | 120/146 | 3/8/10 |
| Explore This sequence | 88.14 | 78.09 | 67.80 | 121/146 | 122/146 | 4/11/10 |
| Local score fusion | 88.07 | 78.45 | 67.85 | 122/146 | 124/146 | 4/10/10 |
| Selective second grid | 91.44 | 81.25 | 73.64 | 126/146 | 125/146 | 3/7/10 |

The second grid qualified for checking on 39/156 and won on 16.
Complete bars rose on eight, fell on five and increased by 42 in total.
The first 22 cases actually lost 0.30 points in complete bars. The
additional 69 mixes gained 3.06 and the 65 guitar clips gained 2.20.
The 192 development and regression cases improved from 90.70/79.38
to 91.48/82.26 with complete bars up from 68.24 to 72.00. Changes rose
from 11/18/25 to 16/21/25 with the meter repair alone and 18/23/25
together. The original 66 include the difficult score-aligned commercial
examples. Those recordings do not show a new win for the second grid.

The first evaluation exposed a one-beat phase slip on a reggae render
and a change from three to four on metal. Require a strongly anchored
opening downbeat to retain its bar phase and reject replacing four with
two just because half bars look regular. Also reject an unconfirmed
change within a mostly coherent grid at the same speed, after finding
a triplet-like false change on development pop. Treat that evaluation
as seen from here. Replay every changed case and use a new confirmation
set before deciding. Its 108 WAVs are distinct from all prior 348 by
hash, with ordered digest
`b2ded88b86422790f5dc5c791d9b523755770e48ce046571566058aace47662d`.
It includes 77 newly seeded mixes, six new pairings, two repeated
controls, four more MDB recordings and 19 more guitar clips. The
arrangements reuse renders. The number of distinct performances is
smaller than the number of WAVs.

### Confirmation and decision

The untouched 108 gave the following results before adding the last
protection for stable tempo. Beat This scored 94.54/83.79 and 78.63%
complete bars. Meter repair alone scored 94.60/84.29 and 79.30%.
With the second model the scores were 94.47/84.79 and 80.08%.
That is 15 additional complete bars over repair alone, one more correct
tempo and four more correct groupings. The four MDB recordings already
had 100% complete bars. The improvement in transition starts from 5/8/10
to 6/8/10 came from repair alone. The 19 guitar clips slipped from
70.68 to 69.92% complete bars. In particular, the second grid doubled a
correct 100 BPM eight-bar recording to 200. Give a well-supported primary
grid the same six-bar protection as the alternative.

After that decision, score 114 additional eight-bar tails from 16-bar
GuitarSet performances. Exclude six recordings previously used in full.
The other halves can have been used, so this tests different audio
within the same performances. Run `rhythm.py --last-eight`. The ordered
digest was `b7838533114da0d9ef180c510f4511e435494f7869aa0d96d3d6d29ff9d96d64`.
Beat/downbeat F1 rose from 95.46/92.67 to 96.87/93.94. Complete bars
rose from 736 to 759 of 798. BPM within one rose from 102 to 107 and
correct grouping from 105 to 110. Eleven needed a check, eight used the
alternate grid, six gained complete bars and none lost complete bars.

**Keep Beat This as the primary model and Explore This final0 as a
conditional second opinion.** The gain justifies the extra 29.9 MB.
Use one frontend and lazy inference. Do not blend scores or load a
second session on every job. The native worker, model checks and model
package include the new graph. Old packs prompt an update. Tempo cache
revision 15 applies to both quick tempo and full analysis. See
`tempo.json` for the selected model, second check, cost, fallback and
passage repair. An incorrect grid can still pass these checks.

### Final regression totals

These are pooled regression results including development inputs.
The blind comparisons above are separate. For the final guards replay
all 102 prior candidates or repairs on the first 456 cases and retain
the unchanged rows where there was no candidate. Include the 114 new
tails. The runner checks WAV hashes. For all 57 short inputs that
qualified for a second pass, CPU and DirectML Explore inference yielded
identical final results. Compare only the 522 labelled tempi, 523
labelled groupings and 45 annotated changes where applicable.

| 570 inputs, 20,356 seconds | Beat F1 | Downbeat F1 | Complete bars / 9,289 | BPM | Pulses | Changes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Beat This, previous | 92.02 | 81.56 | 6,809 (73.30%) | 461 | 441 | 19/33/45 |
| Explore This threshold | 88.44 | 79.87 | 6,065 (65.29%) | 440 | 437 | 11/39/45 |
| Explore This sequence | 88.48 | 77.41 | 6,020 (64.81%) | 444 | 441 | 13/44/45 |
| Beat This plus meter repair | 92.05 | 81.93 | 6,855 (73.80%) | 461 | 442 | 25/36/45 |
| Selective combined | 92.63 | 83.70 | 7,081 (76.23%) | 476 | 463 | 27/38/45 |

Explore ran by policy on 96 of 570 and supplied the grid on 41. The
meter repair changed six inputs. Against corrected Beat This, complete
bars improved on 30 and fell on three, a net 226 additional bars.
The three losses were a generated bossa (4 to 0), a 154 BPM bossa
excerpt (7 to 5) and a 68 BPM singer-songwriter excerpt (4 to 3).
13 inputs lost beat F1. Across 251 eight-bar clips complete bars rose
from 88.33 to 92.43%. The commercial score-aligned tests remain hard.
The detector still confuses two with four and can miss half-time or
compound readings. No model knows the written denominator. The final
changes have 11 extra detections and 18 misses. Keep conservative
export checks and manual corrections available.

### Cost and validation

A matched 12-case timing probe on 528.1 s of audio gave 8.61 s Beat
This and 7.68 s Explore This with four CPU threads. With DirectML
enabled, Beat This took 2.37 s (including CPU for short inputs) and
Explore This 0.70 s using DirectML throughout. Feature extraction
cost 5.63 and 5.74 s respectively and is shared. The 12 final grids
matched exactly. These times reuse sessions and include the first
load. They do not predict the cost of opening a new worker per file.

On this PC, a fresh DirectML Explore session including compilation
and inference added 1.36 to 1.97 s on four checked files. Cold setup
dominated short recordings. Beat This was also loading DirectML and
immediately falling back to CPU for short windows. For inputs shorter
than 1,488 mel frames, bypass both GPU sessions and cap rhythm work at
four CPU threads. Before and after cold worker times for two guitar
clips were 3.70 to 1.34 s (second grid used) and 2.25 to 0.92 s
(primary only). A short bebop example went from 4.63 to 1.67 s.
The two short second opinions cost 0.58 s each in the final run.
These are individual observations with variable machine load.
Longer inputs retain hardware acceleration and CPU fallback. The
quick chords path does not run either rhythm model.

The final Release build passed all 11 targeted CTests including
native, metrics, model parity, pipeline, worker protocol, service,
dialog, download, project support, packaging and four-peer sharing.
The native corpus scorer ran separately for each comparison. The
local consolidated result can be read with
`python tools/jamtaster/rhythm.py artifacts/jamtasting/r5-final --summary`.
Timing fields in this file come from several runs. Use the matched
timing probe above for performance comparisons.

Twelve full exports included Electric Cross, Playing God, Genesis,
changing Jam2 arrangements, jazz and short guitar. Nine reused verified
stems. All beat and bar timestamps agreed with the scorer. All 112 WAV
lanes in 28 sections matched the expected frame count with time stretch
enabled. Reran all three sub-window exports after the CPU change, with
identical grids. Rock / metal returned 116 x 4, 86 x 3, 116 x 4 and
techno returned 138 x 4, 130 x 5, 138 x 4 as separate section clocks.
Reggae retained an ambiguous two versus four reading. These exports
had no within-section change events. The native mixed-meter export
test separately checks a change at bar five, 36 beats and 128,000 frames.
No changes to separation, live grid, epochs or the export algorithm.
Only Explore This final0 was downloaded. No uploads or release publication.

## Round six - whole-song analysis

Start at `f0909aa` on jamtasting. The earlier checkboxes recorded rounds of
work, including unsuccessful experiments. They should not be read as
proof that every proposed technique reached the worker. This round
uses the current model pack and never changes separation or live timing.

### Audit before implementation

| Claim | Evidence in the starting tree | Outstanding test |
| --- | --- | --- |
| Repeated harmony | Postprocess.cpp refineRepeatedQualities borrows sevenths under a narrow same-root condition | Compare acoustic matches of whole passages, including different takes. Check root, identity and false changes. |
| Cross-instrument decisions | Pipeline.cpp contextualizes bass and chords and repairs drum events. Tempo has already been saved before these calls. | Reconsider uncertain local pulses from independent transcribed hits and bass. Keep repaired hits out of their own evidence. |
| Alternate timing paths | Explore is conditional and normally picks one grid. recoverMeterPassages retains only the best enclosed repair. | Compare local alternatives across multiple changes and check wrong phase and false changes. |
| Global structure | inferSongSections uses four-bar contrast and a special return check gated by a tempo change. | Compare longer-range recurrence, including returns at the same tempo and repeated controls. Preserve short pieces. |
| Instrument transcription | Octave, attack, ghost hit and repeated-pattern repairs already run. | Test how far their evidence helps the rest of the analysis. Do not assume a better grid improves note transcription. |
| Previously rejected | Constant global tuning corrections, ChordMini voting and direct rhythm score fusion lost on independent examples or had no useful gain. | Leave these out. |

### Test plan

Keep historic studies and private aligned recordings as development or
regression data. Run the unchanged full worker on a new development set
and a reserved set, using the latter only after freezing candidates.
Each adds two five-part returns, a three-part return, a non-returning
sequence, a repeated control and two sequences of real GuitarSet takes.
Different players on the same progression need not play the same chords.
Use the actual performed annotations. A player change alone should not
trigger a cut. Joins are controlled labels, not a substitute for human
section labels on commercial music. Old performances and Jam2 styles
can be related. Compare each candidate against the same input, using
the existing times and errors. Check actual exports and Release tests.
No claim of an absolute model ceiling follows from these comparisons.

### Baselines and experiments

Use the worker at f0909aa for the two new sets. Each contains seven WAVs.
The ordered SHA-256 digest of the development source hashes is
6c8896af51f0f6544991a5383747775089622b49b70f0c5ac6b209a812d2d978.
The reserved set digest is
fd6f4e507bf2ae6ede0a8ec8f83b6237bc9ced5f8e8b0bbdf4f4ffa6abd0b8db.
The reserved arrangements have different combinations and render seeds.
The GuitarSet players differ but some progressions are shared. These
are unseen files from related sources. The development reggae control
reuses an older render. Corrected a 2.72 microsecond overlap in GuitarSet
annotations at joins by clipping to each source frame count. The native
scorer rejected the original overlap. No audio or tolerances changed.

The 73-input replay includes 66 existing analyses and the new seven
development recordings. This isolates postprocessing on fixed evidence.
Archived reports have different revisions. This replay has no fresh
inference or export. Its chroma still uses the old beat windows. Drum
hits previously removed by repair are unavailable. Use a fresh full
run for deciding the outcome. The separate 15-recording full comparison
uses nine reruns of the starting pipeline and six saved revision 15
runs. The nine include Limelight, whose earlier section estimate at
58.88 s became 60.2 s in the starting pipeline. Preserve the historical
replay as measured. Compare only runs with identical audio and weights.

- A diagnostic comparing chord labels at beat midpoints found that a
  pitch-only match to one occurrence lost 54 correct roots across 249
  reassigned windows. Two votes at 0.80 pitch similarity gained two
  exact labels across 113 proposed changes. Including bass and drum
  patterns gained 12 across 105 windows but lost three roots. Constrain
  the proposed change to an existing root or a supported missing chord.
  These are exploratory beat counts, not duration-weighted scores.
- Using the most common high-confidence quality of a root elsewhere in
  the recording, filtered by pitch similarity, gave net changes of
  -14, -10, -7, -1 and +6 correct beat labels at thresholds of 0.4, 0.6,
  0.7, 0.8 and 0.9. Even the last setting hurt five spans. A separate
  diagnostic gave the matcher the actual start times of repeated parts.
  Copying the higher-margin label at the same offset gained only 2.32 s
  on generated recordings and lost 13.98 s including different players.
  Neither shortcut is enabled.
- Counting attacks between beats alone was ambiguous. For example in
  Genesis about 30 to 36% of detected kicks and snares landed halfway
  between the slow pulses in several windows. Correctly timed music
  could also reach 35 to 37%. Avoid doubling purely from offbeats.
- The first native path pass raised beat and bar F1 from 92.09 and
  82.39 to 92.20 and 82.98. It falsely cut a continuous blues loop
  three times and moved a correct rock to metal return by about 2 s.
  The next version checked for continuous repetition, extended strong
  matches to the recording edges, weighted bar periodicity more heavily,
  and checked contrast at sustained tempo changes. That scored 93.12
  and 84.79, with 28 of 29 timing changes located and 29 predicted.
  It retained a half-time intro. A symmetric bonus for agreeing with
  another occurrence switched the half-time error to the last pass.
  Only allow the bonus when the local grid is missing pulses.

### Selected full-analysis pass

The additional logic lives in SongContext.cpp and is called only by
runPipeline. The full-analysis settings include song_context_revision 1.
The standalone beat and chord models, model pack, separation, exporter,
shared timing implementation and network protocol have no changes in
this round. A cached standalone tempo read can see the full result.
Forcing a new tempo-only analysis computes its usual independent answer.

1. Measure 40 ms log RMS on drums, other and bass. Compare locally
   centered patterns with lags up to ten minutes. Retain strong continuous
   matches with a gap and sustained differences of instrument balance
   and dynamics. Skip continuous loops. Audio shorter than 48 s or longer
   than 30 minutes bypasses this extra section and timing search. A
   sustained sequence of tempo changes can instead supply anchors,
   checked on both sides against measured beats.
2. On auto timing only, compare candidate pulse counts and 2, 3, 4, 5
   and 7 pulse groupings between anchors. Score two-way beat agreement,
   supported bar starts, repeated variation by bar position and independent
   kick, snare and bass attacks. Require at least six complete bars per
   span. Penalize needless changes between neighbors. Allow denser pulses
   supported by an acoustically matching passage with an observed grid.
   Retain measured beats within 45 ms. A substituted pulse is an estimate,
   not another model observation. Require a complete supported path and
   agreement with the existing region builder before committing any edit.
   Explicit meter or tempo prevents the rewrite. Apply drum repair,
   dynamics, beat-window chroma and chord stabilization using that result.
   This is a review after transcription. No extra neural model runs.
3. For each eligible weak label, match up to nine beats of centered
   chroma, bass pitch duration and detected drum positions, up to 2,048
   beats away. Require two distinct donors, a margin advantage and a
   majority of the recipient span. Preserve established roots and bass
   suffixes. Check local thirds and sevenths. A no-chord label needs
   supporting root, fifth and bass before replacement. This pass cannot
   infer the intended harmony of every pedal or riff. Do not score a
   commercial tab as chord truth without verified chord annotations.
4. Combine the proposed boundaries with the existing contrast detector,
   keeping at least 12 seconds and eight measured bars between cuts.
   The new pass leaves cuts on short recordings of up to 32 estimated
   bars to the existing detector. Section names remain neutral.
   Review counts and times are in analysis.json. Section proposals can
   still be filtered before export.

### Fixed-evidence comparison

The independent variant retained the same candidate tests, selected
local timing without the transition or density bonuses and compared
pitch alone for the chord vote. Both new variants use the same return
detector. The combined pass includes cross-instrument chord comparison.

| 73 cached full reports | Starting | Independent | Combined |
| --- | ---: | ---: | ---: |
| Beat F1 | 92.09 | 92.84 | 93.23 |
| Downbeat F1 | 82.39 | 84.55 | 84.91 |
| Complete bars out of 2,746 | 2,023 | 2,119 | 2,147 |
| Tempo and grouping coverage | 77.30% | 86.10% | 90.25% |
| Section F1 on labelled rows | 61.68 | 76.27 | 76.27 |
| Root and chord identity | 67.447% | 67.512% | 67.663% |
| Root | 79.558% | 79.582% | 79.582% |
| Chord change F1 | 79.03 | 79.20 | 79.23 |

Beat and downbeat F1 pool matches within 70 ms. Complete bars require
both edges and no extra bar in between. Change locations use 500 ms
for timing and sections, 200 ms for chords. Tempo and grouping coverage
averages each annotated recording's fraction with correct pulse count
and tempo within 4%. Location alone can give credit to the wrong
meter. Harmony uses labelled seconds. The combined replay took 0.85 s
inside the review calls, excluding file reads and scoring.
Selected the combined pass before opening reserved scores. The locked
Windows worker SHA-256 was
36c545c5722efa0a40fe6caeb0f18e261f9eb2441b3c7a6bd21a01ff5ed61fdd.

### New full-worker comparisons

All runs here used the existing installed models. The frozen worker ran
the complete analysis and JamJar export against the original, verified
stems. Source and model digests were checked separately. In each row
the left number is the starting result and the right is the new result.

| Measurement | Seven development | Seven reserved |
| --- | ---: | ---: |
| Beat F1 | 95.69 to 99.63 | 93.20 to 93.96 |
| Downbeat F1 | 89.66 to 98.74 | 78.51 to 82.02 |
| Musical sections and exported cuts F1 | 78.26 to 100 | 52.17 to 92.31 |
| Timing change location F1 | 48 to 100 | 25 to 50 |
| Tempo and grouping coverage | 91.20% to 99.97% | 78.09% to 81.12% |
| Chord identity | 69.893% to 69.858% | 56.111% to 56.117% |
| Chord change F1 | 80.06 to 80.66 | 75.04 to 75.04 |

The earlier full development attempt scored 95.97 on beats, 90.12 on
downbeats, 96.30 on sections and 56 on timing changes. Final development
exports reproduced both five-part plans including all section pulse
counts, with 4, 5, 4, 3, 4 and 4, 7, 4, 5, 4 groupings. The independent
controls matter more. Across reserved cases the starting worker made
nine cuts with six matches. The new worker made 12 with 12 matches out
of 14. On each side of the split, moving between two different GuitarSet
progressions produced two cuts, while changing players on the same
progression produced none. Both continuous Jam2 controls stayed intact.

On reserved material only six of 14 timing changes matched out of ten
predicted, up from three. One five-part recording exported 122 x 4,
144 x 5, 122 x 4, 126 x 3, 122 x 4. The other found all four musical
cuts but exported 142 x 4 throughout. Only 28% of expected beats in
the first five-pulse passage were near the observed grid using the
snapped edges. The complete-path rule rejected a rewrite, including
a later seven-pulse passage with much better evidence. The other two
missed section boundaries were in the three-part Jam2 cases.
No settings were fitted to these results.

On the 14 recordings the harmony review itself made no replacements.
The small differences come with changed beat windows. Chord identity
actually fell by 0.016 points pooled. Changing a grid can move chord
edges even when a meter correction is justified. Do not claim a general
improvement in chord quality from the timing result.

### Historic checks, regressions and cost

The 15 selected historic inputs are enriched for changes. Do not use
them to estimate how often the corrections will fire on new songs.
They include seven Jam2 arrangements, Electric Cross, Reverie, Genesis,
Limelight, Blessed Be, two Beatles songs with aligned chord labels, and
an eight-bar GuitarSet performance. The separate riff test uses four
eight-bar patterns repeated with different distortion for 32 bars.

| Full worker | Historic baseline | Historic frozen | All 33 baseline | All 33 frozen |
| --- | ---: | ---: | ---: | ---: |
| Beat F1 | 86.86 | 88.02 | 88.95 | 90.50 |
| Downbeat F1 | 70.52 | 73.08 | 74.26 | 77.99 |
| Musical and exported cuts F1 | 50.00 | 62.16 | 56.14 | 76.56 |
| Timing change location F1 | 63.16 | 88.89 | 43.48 | 78.87 |
| Tempo and grouping coverage | 59.02% | 83.32% | 68.20% | 77.72% |
| Chord identity | 70.056% | 70.680% | 67.166% | 67.426% |
| Chord root | 83.157% | 83.231% | 82.994% | 83.026% |
| Chord change F1 | 73.18 | 73.83 | 77.52 | 77.93 |

- Electric Cross matched four of 11 markers with seven cuts. It
  previously matched one with four cuts. Added matches were at 37.10,
  66.66 and 144.20 s. Reverie went from five to seven cuts without
  section truth. Limelight traded one match for another and stayed at
  four of 14. Blessed Be stayed at four of seven. Genesis still has an
  incorrect half-time reading and misses the annotated 180 x 4 to
  135 x 3 change at 128.17 s. The new search needs reliable anchors.
  It does not generally recover arbitrary phase, pickups or rubato.
- Nine weak chord spans changed across six historic inputs. Oh! Darling
  improved by 1.01 identity points, Maxwell's Silver Hammer by 1.74,
  and the techno arrangement by 1.56. Reggae lost 0.01. Two changes
  on Limelight have no verified chord truth. The riff controls stayed
  at 99.52% root and 76.25% identity. They stayed whole. The fifths
  case still scored zero on exact identity. Beat F1 remained 74.85 and
  downbeat F1 49.81 on the four. Half/double time and phase remain
  major limitations on unaccompanied riffs.
- The new grid and harmony calls took 0.814 s total over 4,566 s of
  audio. Median 22.7 ms per recording, maximum 93.9 ms. These are
  internal timers. They exclude effects of changed grids on downstream
  work. Historic worker runtimes with reused stems summed to 285.0 s
  before and 290.1 s after. Runs shared CPU/GPU with other jobs. No
  claim of a speedup. On four short synthetic checks Quick Chords
  matched the previous chord arrays exactly, including timing. Cold
  CPU worker times were 0.50 to 0.63 s and cached 20 to 27 ms.
- All 132 stem WAV hashes matched the baselines. All bass event arrays
  were unchanged. Eight drum outputs changed with downstream pattern
  repair, dynamics or cymbal classification. The total number of events
  was unchanged but individual hits differed. No paired event truth on
  those rows supports claiming better drum or bass accuracy.
- Native corpus scoring checked each cohort. Independently checked
  contiguous source coverage, tempo report agreement and the frame
  lengths of all 400 stretched WAV lanes across 100 exported sections.
  None needed a no-stretch retry. There were no new within-bank meter
  changes in these exports. They exercise different section clocks.
  Existing tests cover the shared timing map and four-peer workflow.
  Matching WAV lengths cannot establish correct musical interpretation.

### One correction after the frozen comparison

The fresh boom-bap to R&B conversion exposed a failure the fixed replay
missed. The new grid changed the contrast peak to 100.54 s. The return
was detected at 103.78 s, but a fixed 2.1 s merge radius kept the earlier
peak. The two times were adjacent measured bar starts at 74 BPM. The
reference is 103.784 s. Allow the return to replace a peak exactly one
observed bar away. Added native coverage for both one and two bars.
No model, timing or chord thresholds changed after unlocking.

The final worker was
905fbef7a27cfd088dbcec59ab6a1a3be4fd7d8fc5b114a1fb1e878b5f9dfe65.
Reran the affected input, Electric Cross, Limelight, the slow modal
return and all seven reserved recordings. Only the expected boom-bap
section moved. Both of its cuts now match, compared with one of two in
the frozen worker. All seven reserved analyses and selected sections
were identical to the frozen run. All 160 additional lane lengths
passed. The 73-case fixed replay also stayed identical. For clarity the
tables above retain the frozen 33-case results. Replacing only that one
row gives 50 of 72 labelled section cuts matched with 56 predictions
(78.13 F1). This is a combined estimate. Eleven of the 33 recordings
ran end to end again on the last worker.

The optimized Release build and all nine focused tests passed on the
final revision, including native postprocessing, metrics, models,
pipeline, worker protocol, service, dialog, project support and exactly
four peers sharing a JamJar with fake audio. The corpus test ran
separately. No live hardware session or full repository suite was run.

To inspect locally, see tools/jamtaster/README.md. Use context_results.py
with r6-locked for replay, or the following parent/child pairs for
worker results under artifacts/jamtasting. The directories and media
remain local.

| Baseline | Frozen comparison |
| --- | --- |
| r6-before | r6-after |
| r6-base-res | r6-finalres |
| r6-historybase | r6-history |
| r6-riffbase | r6-riffafter |

Use r6-confirm for the reserved repeat and r6-slow for the four final
spot checks. The measurements justify the conservative context pass.
They do not establish a universal accuracy ceiling. No new model
weights, training, stem changes or live synchronization changes were
part of this work.

## Original mix and applied chords

Find Chords reads the original WAV. The Chords row under Apply Selected
uses full analysis, which starts with the bass and other stems. In the
113.27 s Californication excerpt, a comparison of the three inputs
(original, other alone, bass plus other) isolated the extra Dm around
4.30 and 39.50 s to the combined stems. These labels were already in
the full report before conversion. The original itself also contained
two weak interruptions of F.

On 28 locally labelled examples, using the original everywhere raised
raw root and chord identity from 66.37% to 66.72% but lowered root
accuracy from 82.40% to 81.81%. One electronic example dropped from
49.1% to 27.4% on identity. Broad substitutions of stronger original
predictions also lost accuracy in replay. Keep the stem pass and check
the original for ambiguous changes using the same Jiang session.

Recognition revision 4 checks short, uncertain endings against sustained
original harmony and repeated phrases. Both paths can use repetition.
Full analysis can also correct a conflicting major or minor triad when
repeated original and stem evidence agree. This review follows section
detection. The excerpt lost four spurious Dm changes, retained the Dm
after C?G?F twice, and restored two later Dm readings after C?G.
Beats, downbeats, drum hits, bass notes and selected sections were
unchanged. The extra original pass took 1.76 s on this run.

Full worker comparisons reused saved stems. Local vp-r6-history,
vp-r6-after, vp-r6-finalres and vp-r6-riffbase contain the 10, 7, 7
and 4 labelled cases matched to the corresponding earlier runs. These
are regression checks on known material.

| Duration-weighted chord metric | Earlier | Revised |
| --- | ---: | ---: |
| Root | 83.026% | 83.114% |
| Root and identity | 67.426% | 67.514% |

Chord-change F1 went from 77.931% to 78.028% with 934 matches and
three fewer predictions. Identity improved on arrangement-3 and the
16-bar blues example. The other 26 sequences were unchanged. The extra
pass ran on 22 of 28 inputs and took 36.17 s total for 3375 s of audio.
All 268 exported lanes matched the target grid. The one section timing
difference against the historical comparison on boombap/R&B matched
the previous final r6-slow run exactly. No section rules changed.

Apply Found Chords uses the timestamped preview directly, independent
of full-analysis chord selection. It replaces chord steps in matching
sections on the exported source grid or uses the active grid for a
standalone clip. Older saved conversions use their existing bar anchors.
The optional project support test accepts JAM2_TASTE_SAVED_SONG and
JAM2_TASTE_FOUND paths for a read-only JamJar and preview replay.
