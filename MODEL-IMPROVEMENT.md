# JamTaster improvement plan and evidence log

Branch `jamtasting` · Goal active · Initial benchmark commit `f0a007c`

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
- [ ] Expand the corpus with short solo recordings, contrast pairs, complete
  mixes and independent aligned references. Validate timestamps, duration,
  hash, repeat expansion, edits and annotation scope. Add missing metrics.
- [ ] Compare ChordMini, Jiang and ChordFormer on identical inputs. Inspect
  sources, licenses, architecture and dictionaries, verify original versus
  exported output, benchmark one, three and five folds where feasible,
  CPU and DirectML, cold/warm latency, memory, size, and quality by chord
  family. Measure inversions separately. Document selection and fallback.
- [ ] Improve offline BPM using multi-beat timing, robust estimation and
  local variation. Keep BPM-only and full analysis consistent. Invalidate
  stale caches. Measure half/double-time errors separately.
- [ ] Reconstruct beats/downbeats using activations and supporting onsets
  while preserving expressive timing, breaks and pickups. Evaluate pulse,
  grouping, bar phase, compound and changing meters together. Test alternate
  stem inputs only where the measured benefits justify the time.
- [ ] Fix harmonic label interpretation, preserve candidate strength and
  legitimate short or anticipated changes. Compare before/after context,
  including bass, inversions, key changes and repeated passages. Evaluate
  extensions and voicings independently of the project vocabulary.
- [ ] Add a quick chord-only workflow through the real worker and GUI.
  Measure latency and chords for short guitar, arpeggios, silence, unmetered
  input and an incomplete last bar. Test cancellation and reuse without
  overwriting full analysis or changing a running session.
- [ ] Improve bass note continuity, overlaps, walking lines and inversions.
  Evaluate ADTOF hits, quiet notes, dynamic range, tom/cymbal errors and
  fills before and after pattern repair. Keep genuine variations.
- [ ] Make section splitting conservative. Keep short clips together. Prefer
  sustained changes of groove, harmony, instrumentation or vocal activity
  across phrases. Reject isolated fills, chord cycles and brief dropouts.
  Use repetition to corroborate boundaries and revisit uncertain decisions.
  Aim for intro, verse, bridge, chorus and outro scale. Avoid forced splits
  except for genuine format limits. Check false cuts, tiny sections, repeated
  returns and missed transitions rather than rewarding high section counts.
- [ ] Check end-to-end conversion, grid mapping, bank timing, pickups, tails,
  stretch anchors, section continuity and arrangement. Reproduce the 6/8
  export failure. Audit what Jam2 can represent before extending it. Add
  only demonstrated gaps, with backwards compatibility and sync protection.
- [ ] Compare optional extra passes, context and runtime costs. Keep the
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
