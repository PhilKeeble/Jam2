#pragma once

#include "PipelineTypes.hpp"
#include "Wav.hpp"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace jamtaster::native {

struct ChordAnalysis;
struct Matrix;
struct BeatAnalysis;

inline constexpr int kTempoRevision = 15;
bool recoverMeterPassages(const Matrix& mel, const std::vector<float>& flux,
    Analysis& base, const Analysis* other);
bool needsSecondGrid(const Analysis& base, const std::vector<float>& flux);
bool preferExploreGrid(const Analysis& base, const Analysis& alternate,
    const std::vector<float>& flux);
void trackPulse(const AudioBuffer& source, const BeatAnalysis& raw, Analysis& result);
std::vector<PulseRegion> pulseRegions(const std::vector<double>& beats,
    const std::vector<double>& downbeats);
void refineBarAccents(const AudioBuffer& audio, const std::vector<double>& beats,
    std::vector<double>& downbeats);
void refinePulseGrid(std::vector<double>& beats, std::vector<double>& downbeats,
    const std::vector<float>& logits = {});
void refineCompoundPulse(std::vector<double>& beats, const std::vector<double>& downbeats);
double estimateBpm(const std::vector<double>& beats);
int inferMeter(const std::vector<double>& beats, const std::vector<double>& downbeats, int fallback = 4);
std::vector<TimedLabel> chordLabels(const ChordAnalysis& analysis);
int reconcileRepeatedTriads(std::vector<TimedLabel>& chords, const std::vector<TimedLabel>& original);
bool needsOriginalChordCheck(const std::vector<TimedLabel>& chords);
int resolvePassingChords(std::vector<TimedLabel>& chords, const std::vector<TimedLabel>& original);
int chordRoot(const std::string& label);
std::string normalizeChord(const std::string& raw);
enum class VoicingSource { Mix, Guitar };
std::string refineVoicing(const Matrix& cqt, const std::string& label, double start, double end,
    VoicingSource source = VoicingSource::Mix);
std::pair<std::vector<TimedLabel>, std::vector<ChordEvidence>> analyzeChromaChords(
    const Matrix& cqt, const std::vector<double>& beats, double duration);
std::vector<TimedLabel> fuseChordsWithBass(const std::vector<TimedLabel>& chords,
    const std::vector<NoteEvent>& bass);
std::vector<TimedLabel> stabilizeChords(std::vector<TimedLabel> chords, double duration);
std::vector<TimedLabel> contextualizeChords(const std::vector<TimedLabel>& primary,
    const std::vector<ChordEvidence>& chroma, const std::vector<NoteEvent>& bass,
    const std::vector<double>& beats, double duration);
std::vector<NoteEvent> contextualizeBass(std::vector<NoteEvent> notes,
    const std::vector<TimedLabel>& chords);
void correctBassOctaves(std::vector<NoteEvent>& notes, const AudioBuffer& bass, int minimumMidi);
void alignBassAttacks(std::vector<NoteEvent>& notes, const AudioBuffer& bass);
std::vector<DrumHit> repairDrums(const std::vector<DrumHit>& detected,
    const std::vector<DrumHit>& candidates, const std::vector<double>& beats,
    double bpm, int beatsPerBar, int division, int minimumRepeats = 3,
    int neighborhoodBars = 8, bool rimMode = false);
std::vector<DrumHit> shapeDrumDynamics(const std::vector<DrumHit>& hits,
    const std::vector<double>& beats, const std::vector<double>& downbeats,
    double bpm, int beatsPerBar, int division);
std::vector<DrumHit> classifyCymbals(const std::vector<DrumHit>& drums,
    const std::vector<double>& beats, const std::vector<double>& downbeats,
    const std::vector<TimedLabel>& structures);
std::vector<TimedLabel> inferSongSections(const Analysis& analysis, double duration,
    const std::map<std::string, AudioBuffer>& stems, int minimumInternalBars = 8,
    int maximumSections = 11);
std::vector<SectionChoice> chooseSections(const Analysis& analysis, double duration, bool timeStretch = true);

} // namespace jamtaster::native
