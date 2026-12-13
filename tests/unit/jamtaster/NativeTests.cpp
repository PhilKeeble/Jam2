// Native unit coverage is owned by the repository-level test tree.
#include "Dsp.hpp"
#include "../../../app/ChordVocabulary.hpp"
#include "BeatThis.hpp"
#include "ExploreThis.hpp"
#include "Export.hpp"
#include "Hash.hpp"
#include "Json.hpp"
#include "Postprocess.hpp"
#include "SongContext.hpp"
#include "Wav.hpp"

#if JAMTASTER_NATIVE_HAS_DEMUCS
#include "third_party/demucs_onnx/dsp.hpp"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

template <typename Operation>
void requireThrows(Operation operation, const std::string& message)
{
    try {
        operation();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error(message);
}

jamtaster::native::AudioBuffer sine(int sampleRate, int channels, double seconds)
{
    jamtaster::native::AudioBuffer result;
    result.sampleRate = sampleRate;
    result.channels = channels;
    const auto frames = static_cast<std::size_t>(std::llround(sampleRate * seconds));
    result.samples.resize(frames * static_cast<std::size_t>(channels));
    constexpr double pi = 3.1415926535897932384626433832795;
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const float value = static_cast<float>(0.5 *
            std::sin(2.0 * pi * 440.0 * frame / sampleRate));
        for (int channel = 0; channel < channels; ++channel) {
            result.samples[frame * static_cast<std::size_t>(channels) +
                static_cast<std::size_t>(channel)] = value;
        }
    }
    return result;
}

void testAudioBuffer()
{
    const auto audio = sine(48000, 2, 0.1);
    require(audio.frames() == 4800, "stereo frame count");
    const auto mono = audio.mono();
    require(mono.size() == audio.frames(), "mono frame count");
    require(std::abs(mono[100] - audio.samples[200]) < 1.0e-6F, "mono average");
}

void testWorkerProtocolJson()
{
    const auto request = jamtaster::native::Json::parse(
        R"({"protocol":1,"action":"analyze_all","options":{"force":true},"name":"Caf\u00e9"})");
    require(request.get("protocol").integerValue() == 1, "worker protocol number");
    require(request.get("action").stringValue() == "analyze_all", "worker action");
    require(request.get("options").get("force").boolValue(), "worker nested option");
    require(request.get("name").stringValue() == "Caf\xC3\xA9", "worker Unicode request");

    auto values = jamtaster::native::jsonNumbers(std::vector<double>{1.25, -2.5});
    jamtaster::native::Json root = jamtaster::native::Json::object();
    root["values"] = values;
    root["finite"] = 3.5;
    root["clip_end"] = 71232. / 22050.;
    root["non_finite"] = std::numeric_limits<double>::infinity();
    root["escaped"] = std::string("line\n\t\"");
    const std::string compact = root.dump(-1);
    const std::string pretty = root.dump(2);
    const auto reparsed = jamtaster::native::Json::parse(compact);
    require(reparsed.isObject() && reparsed.get("values").isArray() &&
            reparsed.get("clip_end").numberValue() == 71232. / 22050. &&
            std::abs(reparsed.get("finite").numberValue() - 3.5) < 1.0e-9 &&
            reparsed.get("non_finite").stringValue("null") == "null" &&
            compact.find("\"non_finite\":null") != std::string::npos &&
            pretty.find('\n') != std::string::npos,
        "JSON array, numeric, non-finite, escaped, compact, and padded output");
    requireThrows(
        [] { (void)jamtaster::native::Json::parse("[1,]"); },
        "malformed JSON array must report a parser failure");
}

void testResampler()
{
    const auto input = sine(44100, 1, 1.0).samples;
    const auto output = jamtaster::native::resampleSinc(input, 44100, 22050);
    require(output.size() == 22050, "resampler output length");
    float peak = 0.0F;
    for (float value : output) peak = std::max(peak, std::abs(value));
    require(peak > 0.45F && peak < 0.55F, "resampler level");
}

void testMel()
{
    const auto input = sine(22050, 1, 1.0).samples;
    const auto mel = jamtaster::native::beatThisLogMel(input);
    require(mel.rows == 51, "Beat This frame count");
    require(mel.columns == 128, "Beat This mel band count");
    float maximum = 0.0F;
    for (float value : mel.values) {
        require(std::isfinite(value) && value >= 0.0F, "finite log-mel value");
        maximum = std::max(maximum, value);
    }
    require(maximum > 1.0F, "non-silent log-mel output");
}

void testAdtofFeatures()
{
    const auto input = sine(44100, 1, 1.0).samples;
    const auto features = jamtaster::native::adtofLogFilterbank(input);
    require(features.rows == 101, "ADTOF frame count");
    require(features.columns == 84, "ADTOF filter count");
    float maximum = 0.0F;
    for (float value : features.values) {
        require(std::isfinite(value) && value >= 0.0F, "finite ADTOF feature");
        maximum = std::max(maximum, value);
    }
    require(maximum > 0.1F, "non-silent ADTOF feature");
}

void testWavRoundTrip()
{
    const auto path = std::filesystem::temp_directory_path() /
        "jam2-jamtaster-native-wav-roundtrip.wav";
    const auto source = sine(48000, 2, 0.05);
    jamtaster::native::writeWavPcm16(path, source);
    const auto loaded = jamtaster::native::readWav(path);
    std::filesystem::remove(path);
    require(loaded.sampleRate == source.sampleRate, "WAV sample rate");
    require(loaded.channels == source.channels, "WAV channel count");
    require(loaded.frames() == source.frames(), "WAV frame count");
    require(std::abs(loaded.samples[100] - source.samples[100]) < 1.0e-4F,
        "WAV PCM16 roundtrip");
}

void testWavMixAndCrop()
{
    using namespace jamtaster::native;
    AudioBuffer first;
    first.sampleRate = 100;
    first.channels = 2;
    first.samples = {0.75F, 0.75F, -0.75F, -0.75F, 0.25F, 0.25F};
    AudioBuffer second;
    second.sampleRate = 100;
    second.channels = 1;
    second.samples = {0.75F, -0.75F};
    const AudioBuffer mixed = mixMono(first, second);
    require(mixed.channels == 1 && mixed.frames() == 3 &&
            mixed.samples[0] == 1.0F && mixed.samples[1] == -1.0F &&
            mixed.samples[2] == 0.25F,
        "mono mix saturates and zero-extends the shorter source");
    const AudioBuffer cropped = cropAudio(first, 0.01, 0.03);
    require(cropped.channels == 2 && cropped.frames() == 2 &&
            cropped.samples.front() == -0.75F,
        "audio crop preserves channels and rounded frame bounds");
    second.sampleRate = 200;
    requireThrows([&] { (void)mixMono(first, second); },
        "mix rejects mismatched sample rates");
    requireThrows([&] { (void)cropAudio(first, 0.03, 0.01); },
        "crop rejects a reversed interval");
}

void testPipelineUtilities()
{
    require(jamtaster::native::sha256("abc") ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "SHA-256 reference vector");
    require(jamtaster::native::portableSlug("  My / Song?!  ") == "My_Song",
        "portable song slug");
    require(jamtaster::native::normalizeChord("A:min7") == "Am7",
        "Chord quality normalization");
    require(jamtaster::native::normalizeChord("Bb:maj6") == "Bb6" &&
            jamtaster::native::normalizeChord("D7sus4") == "D7sus4" &&
            jamtaster::native::normalizeChord("Eb11") == "Eb11" &&
            jamtaster::native::normalizeChord("F:7(#9)") == "F7#9" &&
            jamtaster::native::normalizeChord("C:maj7/E") == "Cmaj7/E" &&
            jamtaster::native::normalizeChord(":maj") == "-" &&
            jamtaster::native::normalizeChord("Am/X") == "-",
        "major sixth, altered and slash labels survive normalization and invalid roots are rejected");
    for (const auto& q : jam2::harmony::qualities) {
        const auto symbol = std::string("Bb") + std::string(q.suffix) + "/D";
        require(q.semitones.size() == q.degrees.size() &&
            jamtaster::native::normalizeChord(symbol) == symbol,
            "every canonical quality and slash bass survives worker normalization");
    }
    require(jamtaster::native::normalizeChord("Am6/9/E") == "Am6/9/E" &&
            jamtaster::native::normalizeChord("G:7(b9,#11)") == "G7(b9,#11)" &&
            jamtaster::native::normalizeChord("F:7(#11)") == "F7#11" &&
            jamtaster::native::normalizeChord("D6/9/") == "-",
        "extended qualities retain defining notes and reject incomplete slash bass");
    const std::vector<double> beats{0.0, 0.5, 1.0, 1.5, 2.0};
    require(std::abs(jamtaster::native::estimateBpm(beats) - 120.0) < 1.0e-9,
        "native BPM wrapper");
    const std::vector<double> downbeats{0.0, 2.0, 4.0};
    const std::vector<double> meterBeats{0,.5,1,1.5,2,2.5,3,3.5,4};
    require(jamtaster::native::inferMeter(meterBeats, downbeats) == 4,
        "native meter wrapper");
    const std::vector<jamtaster::native::TimedLabel> upper{{0.0, 2.0, "C", 1.0}};
    const std::vector<jamtaster::native::NoteEvent> bass{{0.0, 1.0, 45, 100, 1.0}};
    const auto fused = jamtaster::native::fuseChordsWithBass(upper, bass);
    require(fused.size() == 1 && fused.front().label == "Am7",
        "bass-root chord fusion");
    require(jamtaster::native::fuseChordsWithBass(upper, {{0, .1, 45}}).front().label == "C" &&
        jamtaster::native::fuseChordsWithBass(upper, {{0, 2, 40}}).front().label == "C/E",
        "a short passing bass note cannot rewrite a chord, sustained thirds support inversions");
}

void testSongReview()
{
    using namespace jamtaster::native;
    Analysis a;
    constexpr int rate = 200, pulses = 252;
    constexpr double duration = pulses*.5;
    std::map<std::string,AudioBuffer> stems;
    for (const auto* name : {"drums","other","bass"})
        stems[name] = AudioBuffer{rate,1,std::vector<float>(rate*pulses/2)};
    for (int i = 0; i < pulses; ++i) {
        const bool five = i>=48 && i<108, three = i>=156 && i<204;
        const int meter = five ? 5 : three ? 3 : 4;
        a.beats.push_back(.5*i);
        if (i%4==0) a.downbeats.push_back(.5*i);
        a.bass.push_back({.5*i,.5*i+.4,36});
        a.drums.push_back({.5*i,"Kick"});
        const int local = i<48 ? i : i<108 ? i-48 : i<156 ? i-108 : i<204 ? i-156 : i-204;
        const double accent = local%meter==0 ? 1. : .1;
        for (int j = 0; j < rate/2; ++j) {
            const int index = i*rate/2+j;
            const double attack = j<24 ? 1. : .3;
            stems.at("drums").samples[index] = float(attack*accent*(five ? .03 : .6));
            stems.at("other").samples[index] = float((.4+.3*std::sin(local*2.7+j*.05))*(three ? .04 : 1.));
            stems.at("bass").samples[index] = float(accent*(three ? .05 : .6));
        }
    }
    a.pulseRegions = pulseRegions(a.beats,a.downbeats);
    a.bpm = a.detectedBpm = 120;
    auto fixed = a;
    fixed.allowTimingMap = false;
    require(reviewSong(fixed,duration,stems).rhythmChanges==0 && fixed.downbeats==a.downbeats,
        "manual overrides protect both the pulse and bar grid");
    require(reviewSong(fixed,24,stems).boundaries.empty() && reviewSong(fixed,duration,{}).boundaries.empty(),
        "short and incomplete material has no return evidence");
    auto repaired = a;
    repaired.bass.clear();
    for (auto& hit : repaired.drums) hit.provenance = "repaired_repetition";
    require(!reviewSong(repaired,duration,stems).rhythmChanges && repaired.downbeats==a.downbeats,
        "inferred hits cannot reinforce their own grid");
    const auto review = reviewSong(a,duration,stems);
    require(review.boundaries==std::vector<double>{24,54,78,102}, "two distinct departures from a returning riff");
    require(review.rhythmChanges==2 && a.pulseRegions.size()==5 && a.pulseRegions[1].pulses==5 &&
        a.pulseRegions[3].pulses==3 && a.beats==fixed.beats, "recover both groups without moving measured beats");
    auto incomplete = fixed;
    incomplete.allowTimingMap = true;
    incomplete.beats.erase(incomplete.beats.begin()+108, incomplete.beats.begin()+151);
    const auto original = incomplete.beats;
    require(!reviewSong(incomplete,duration,stems).rhythmChanges && incomplete.beats==original &&
        incomplete.downbeats==fixed.downbeats, "a missing middle cannot authorize unrelated grid edits");
    a.structures = {{0,duration,"Section A"}};
    auto excerpt = a;
    excerpt.beats.resize(97);
    excerpt.downbeats.resize(24);
    excerpt.structures.front().end = 48;
    applyReturnBoundaries(excerpt,{16,32},48);
    require(excerpt.structures.size()==1, "a return alone cannot override short-form section guards");
    applyReturnBoundaries(a,review.boundaries,duration);
    require(a.structures.size()==5 && a.structures[1].end==54 && a.structures.back().end==duration,
        "contrasting returns delimit contiguous sections");
    const auto sections = chooseSections(a,duration);
    require(sections.size()==5 && sections[1].beats==60 && sections[3].beats==48 &&
        !sections[1].timing.empty() && sections[1].timing.front().pulses==5 &&
        !sections[3].timing.empty() && sections[3].timing.front().pulses==3,
        "bar groupings survive section selection without changing the pulse count");
    applyReturnBoundaries(a,{27.,30.,110.},duration);
    require(a.structures.size()==5, "no extra micro-sections");
    Analysis slow;
    for (int i=0; i<=192; ++i) {
        slow.beats.push_back(.8*i);
        if (i%4==0) slow.downbeats.push_back(.8*i);
    }
    slow.structures = {{0,51.2,"A"},{51.2,99.2,"B"},{99.2,153.6,"C"}};
    applyReturnBoundaries(slow,{51.2,102.4},153.6);
    require(slow.structures.size()==3 && slow.structures[1].end==102.4 &&
        slow.structures[2].start==102.4,"anchor an adjacent slow bar to the observed return");
    applyReturnBoundaries(slow,{96.0},153.6);
    require(slow.structures[2].start==102.4,"do not move a cut across two bars");
    for (auto& [name,audio] : stems)
        for (size_t j = rate*24; j < audio.samples.size(); ++j) audio.samples[j]=audio.samples[j%(rate*24)];
    require(reviewSong(fixed,duration,stems).boundaries.empty(),"an uninterrupted loop stays together");
}

void testOriginalChordEvidence()
{
    using namespace jamtaster::native;
    std::vector<TimedLabel> opening{{0, 2, "Am", 2}, {2, 3.5, "F", 3}, {3.5, 4, "Dm", 1.1}, {4, 6, "Am", 2}};
    const std::vector<TimedLabel> clean{{0, 2, "Am", 2}, {2, 4, "F", 2}, {4, 6, "Am", 2}};
    require(needsOriginalChordCheck(opening) && !needsOriginalChordCheck(clean),
            "only ambiguous harmony needs an additional source");
    auto a = opening;
    require(resolvePassingChords(a, clean) == 1 && a.size() == 3 && a[1].end == 4 && a.back().start == 4,
            "the original sustains the chord across a weak bass movement");
    a = opening;
    require(!resolvePassingChords(a, opening) && !resolvePassingChords(a, {}),
            "confirmed change and insufficient evidence keep the attack");
    a[2].confidence = 2;
    require(!resolvePassingChords(a, clean), "do not erase confident attacks");
    a = opening;
    a.back().label = "F";
    require(!resolvePassingChords(a, clean), "preserve a short deliberate contrast between equal chords");
    a = opening;
    for (int i = 0; i < 4; ++i) {
        const double t = 6 + 4 * i;
        a.push_back({t, t + 2, "F", 2});
        a.push_back({t + 2, t + 4, "Am", 2});
    }
    a.push_back({22, 23, "F", 3});
    a.push_back({23, 24.5, "Dm", .5});
    a.push_back({24.5, 26.5, "Am", 2});
    auto contrary = a;
    auto different = a;
    require(resolvePassingChords(different, {}) == 1 && different[different.size() - 2].label == "Dm",
            "a longer harmonic phrase cannot borrow the two-second hold");
    a[a.size() - 3].end = 22.8;
    a[a.size() - 2].start = 22.8;
    a[a.size() - 2].end = 24.;
    a.back().start = 24.;
    require(resolvePassingChords(a, {}) == 2 && a[1].end == 4 && a[a.size() - 2].end == 24.,
            "recurring harmonic rhythm supports a held chord even on the original WAV");
    contrary[2].label = "G";
    contrary[contrary.size() - 2].label = "G";
    require(!resolvePassingChords(contrary, {}), "unrelated tones cannot be collapsed by repetition alone");

    std::vector<TimedLabel> mix;
    for (int i = 0; i < 3; ++i)
        for (const auto* name : {"C", "G", "Dm"}) {
            const double t = double(mix.size());
            mix.push_back({t, t + 1, name, 1.2});
        }
    auto stems = mix;
    stems.back().label = "D";
    auto change = stems;
    require(needsOriginalChordCheck(change) && reconcileRepeatedTriads(change, mix) == 1 &&
                change.back().label == "Dm",
            "the unseparated phrase and two independent occurrences agree");
    mix[2].label = "D";
    require(!reconcileRepeatedTriads(stems, mix) && stems.back().label == "D",
            "an actual variation in the original vetoes a quality change");
}

void testRepeatedHarmony()
{
    using namespace jamtaster::native;
    Analysis a;
    for (int j = 0; j < 3; ++j) {
        a.chords.push_back({16.*j,16.*j+16,j==1 ? "C" : "Cm",j==1 ? .2 : 1.5});
        for (int k = 0; k < 16; ++k) {
            const double t = j*16.+k;
            ChordEvidence x;
            x.start = t;
            x.end = t+1;
            x.profile[0]=.55;
            x.profile[3]=.25;
            x.profile[7]=.2;
            a.chordEvidence.push_back(x);
            a.bass.push_back({t,t+1,36});
            a.drums.push_back({t,"Kick"});
        }
    }
    auto changed = a;
    require(reviewRepeatedChords(changed)==1 && changed.chords[1].label=="Cm" &&
        changed.chords[1].start==16 && changed.chords[1].end==32,"two corroborating passages clarify a weak third");
    changed = a;
    changed.chords[1].label = "F";
    require(!reviewRepeatedChords(changed),"a different root is protected");
    changed = a;
    changed.chords[1].confidence = 1.1;
    require(!reviewRepeatedChords(changed),"strong local decision is protected");
    changed = a;
    for (auto& x : changed.chordEvidence) std::swap(x.profile[3],x.profile[4]);
    require(!reviewRepeatedChords(changed),"local third contradicts the vote");
    changed = a;
    changed.chords[1].label = "-";
    require(reviewRepeatedChords(changed)==1 && changed.chords[1].label=="Cm",
        "root, fifth and bass corroborate an implied riff chord");
    changed = a;
    changed.chords[1].label = "-";
    for (auto& window : changed.chordEvidence)
        if (window.start>=16 && window.start<32) window.profile={};
    require(!reviewRepeatedChords(changed),"repeated backing must not fill a silent break");
    changed = a;
    changed.chordEvidence.resize(31);
    require(!reviewRepeatedChords(changed),"no phrase rewrite on a short take");
    a.chords.back().label="D";
    require(!reviewRepeatedChords(a),"many similar beats in one donor are a single vote");
}

void testMeterPassage()
{
    using namespace jamtaster::native;
    // A metronomic five-beat riff between two stretches in four.
    // Beat timestamps agree, but bar labels continue on the old phase.
    constexpr int frames = 160*25;
    Matrix input{frames,128,std::vector<float>(frames*128)};
    std::vector<float> flux(frames);
    Analysis grid;
    grid.detectedBpm = 120;
    for (int i = 0; i < 160; ++i) {
        grid.beats.push_back(.5*i);
        if (i%4 == 0) grid.downbeats.push_back(.5*i);
        flux[25*i] = .75f;
    }
    grid.pulseRegions = pulseRegions(grid.beats, grid.downbeats);

    require(!recoverMeterPassages(input,flux,grid,nullptr), "no meter evidence in silence");
    for (int frame = 48*25; frame < 108*25; ++frame)
        for (int band = 0; band < 128; ++band)
            input.at(frame,band) = 2.f + float((frame/25)%5 == 0);
    require(!recoverMeterPassages(input,flux,grid,nullptr), "stable grid lost to internal accents");
    require(!needsSecondGrid(grid,flux), "stable pulse triggered another session");
    grid.downbeats.insert(grid.downbeats.begin()+14, 27.);
    grid.pulseRegions = pulseRegions(grid.beats,grid.downbeats);
    const auto steady = grid.downbeats;
    require(!recoverMeterPassages(input,{},grid,nullptr), "missing attacks changed meter");
    require(!recoverMeterPassages(input,std::vector<float>(frames),grid,nullptr),
        "meter changed without onsets");
    require(grid.downbeats == steady, "weak evidence modified the original grid");
    require(!recoverMeterPassages(input,flux,grid,nullptr), "repeating subdivision overrode steady tempo");
    Analysis other = grid;
    other.pulseRegions = {{24,120,5,12}};
    require(recoverMeterPassages(input,flux,grid,&other), "sustained grouping in five missed");
    require(grid.pulseRegions.size()==3 && grid.pulseRegions[1].pulses==5 &&
        grid.pulseRegions[1].start==24 && grid.pulseRegions[2].start==54,
        "grouping lost a boundary");
    require(grid.beats.size()==160 && grid.beats[110]==55, "meter edit moved the pulse");
    require(!recoverMeterPassages(input,flux,grid,nullptr), "repeated analysis changed correct bars");
}

void testExploreRhythm()
{
    using namespace jamtaster::native;
    // Three 5-beat bars with two subdivisions per beat. At the middle
    // downbeat the local state favours the wrong phase by one log unit.
    std::vector<Tatum> input(30);
    for (int t = 0; t < 30; ++t) {
        auto& pulse = input[t];
        pulse.frame = t * 12 + 3;
        pulse.logits.fill(-20.f);
        const int phase = (t/2) % 5;
        pulse.logits[(10+phase)*10 + 1 + t%2] = 0;
    }
    input[10].logits[111] = 1;
    const auto local = decodeTatums(input, 360, PulseDecoder::Threshold);
    const auto sequence = decodeTatums(input, 360, PulseDecoder::Sequence);
    require(local.beats.size() == 15 && local.downbeats.size() == 2 &&
        sequence.beats == local.beats && sequence.downbeats == std::vector<float>{.06f, 2.46f, 4.86f} &&
        sequence.downbeatLogits[123] < 0 && sequence.beatLogits[123] > 0,
        "sequence should recover a weak bar start and preserve the local evidence");
    // A clear new grouping must beat the continuity penalty.
    for (int t = 20; t < 30; ++t) {
        input[t].logits.fill(-20.f);
        input[t].logits[(3 + ((t-20)/2)%3)*10 + 1 + t%2] = 0;
    }
    const auto changed = decodeTatums(input, 360, PulseDecoder::Sequence);
    require(changed.downbeats.size() == 4 && changed.downbeats.back() == 315/50.f,
        "sequence must follow a change from five to three");
    require(decodeTatums({}, 30, PulseDecoder::Sequence).beats.empty(), "empty grid created beats");
    Analysis slow, fast;
    slow.detectedBpm = 90;
    fast.detectedBpm = 180;
    std::vector<float> flux(550);
    for (int i = 0; i < 32; ++i) {
        fast.beats.push_back(i/3.);
        if (i%2 == 0) slow.beats.push_back(i/3.);
        flux[std::lround(50*i/3.)] = i%2 ? .3f : .2f;
    }
    fast.pulseRegions.push_back({0,180,4,7});
    Analysis secure;
    secure.detectedBpm = 100;
    secure.pulseRegions = {{0,100,4,7}};
    std::vector<float> subdivisions(960);
    for (int i = 0; i < 32; ++i) {
        secure.beats.push_back(.6*i);
        subdivisions[30*i+15] = .8f;
    }
    require(!needsSecondGrid(secure,subdivisions), "strong subdivisions doubled a supported 100 BPM clip");
    slow.pulseRegions = {{0,90,4,4}};
    require(needsSecondGrid(slow,flux), "strong midpoint attacks merit a second grid");
    require(preferExploreGrid(slow,fast,flux), "corroborated fast pulse should be retained");
    require(!preferExploreGrid(slow,fast,std::vector<float>(550)), "silent midpoints require caution");
    slow.downbeats = {0};
    fast.pulseRegions.front().start = 1./3;
    require(!preferExploreGrid(slow,fast,flux), "displaced alternate lost the opening downbeat");
    fast.pulseRegions.front().start = 0;
    auto halfBars = slow;
    halfBars.pulseRegions = {{0,90,2,7}};
    require(!preferExploreGrid(slow,halfBars,flux), "half bars won solely through regularity");
    slow.beatsPerBar = 5;
    require(!preferExploreGrid(slow,fast,flux), "a fifth beat must not be reinterpreted as double time");
    requireThrows([&] { decodeTatums(input, 300, PulseDecoder::Threshold); }, "late subdivision accepted");
    input[1].frame = input[0].frame;
    requireThrows([&] { decodeTatums(input, 360, PulseDecoder::Sequence); }, "duplicate subdivision accepted");
    input[1].frame = 15;
    input[2].logits[0] = std::numeric_limits<float>::quiet_NaN();
    requireThrows([&] { decodeTatums(input, 360, PulseDecoder::Sequence); }, "invalid network data accepted");
}

void testOfflinePulseTiming()
{
    using namespace jamtaster::native;
    for (const double bpm : {68., 88., 105., 128., 131., 187., 214.}) {
        std::vector<double> beats;
        for (int i = 0; i <= 64; ++i) {
            if (i == 24) continue;
            beats.push_back(std::round(3000 * i / bpm) / 50);
        }
        require(std::abs(estimateBpm(beats) - bpm) < .20,
            "multi-beat fit tolerates tracker quantization and an omitted beat");
    }
    requireThrows([] { (void)estimateBpm({0, .05, 4}); }, "no usable beat intervals");
    require(estimateBpm({1., 1.5}) == 120., "two pulses suffice for a short excerpt");

    std::vector<double> subdivisions, bars, main;
    for (int i = 0; i <= 48; ++i) {
        const double time = std::round(1000 * i / 88.) / 50;
        if (i % 6 == 0) bars.push_back(time);
        if (i % 3 == 0) main.push_back(time);
        if (i % 6 != 2 && i % 12 != 5) subdivisions.push_back(time);
    }
    auto incomplete = subdivisions;
    incomplete.erase(incomplete.begin() + 2);
    const auto original = incomplete;
    refineCompoundPulse(incomplete, bars);
    require(incomplete == original, "absent main pulse prevents a speculative compound reading");
    refineCompoundPulse(subdivisions, bars);
    require(subdivisions == main && inferMeter(subdivisions, bars) == 2 &&
            std::abs(estimateBpm(subdivisions) - 88.) < .2,
        "partial triplet detections preserve the observed dotted-quarter pulse");
    std::vector<double> straight;
    for (int i = 0; i <= 24; ++i) straight.push_back(i * .25);
    const auto unmodified = straight;
    refineCompoundPulse(straight, {0, 1.5, 3., 4.5, 6.});
    require(straight == unmodified, "steady six-pulse bars retain their original pulse");

    std::vector<double> noisy, crowded, target, targetBars;
    for (int i = 0; i <= 64; ++i) {
        if (i != 7) noisy.push_back(.5 * i);
        target.push_back(.5 * i);
        if (i % 4 == 0) targetBars.push_back(.5 * i);
        if (i % 4 == 0 || (i >= 22 && i <= 29)) crowded.push_back(.5 * i);
        if (i >= 25 && i <= 32) noisy.push_back(.5 * i + .25);
    }
    refinePulseGrid(noisy, crowded);
    require(noisy == target && crowded == targetBars,
        "a dominant pulse and bar phase repair an isolated gap and noisy subdivisions");
    std::vector<double> changing{0,2,4,6,8,9.5,11,12.5,14,15.5,17,19,21,23,25,27,29,31};
    const auto intact = changing;
    refinePulseGrid(noisy, changing);
    require(changing == intact, "a clean three-beat passage retains its meter changes");
    const auto mixed = pulseRegions(noisy, changing);
    require(mixed.size() == 3 && mixed[0].pulses == 4 && mixed[1].pulses == 3 &&
            mixed[1].start == 8. && mixed[2].start == 17. && mixed[2].pulses == 4,
        "report sustained changes in source grouping and their actual return");
    std::vector<double> stepBeats{0}, stepBars{0};
    for (int bar = 0; bar < 24; ++bar) {
        for (int beat = 0; beat < 4; ++beat)
            stepBeats.push_back(stepBeats.back() + 60. / (bar >= 8 && bar < 16 ? 132 : 120));
        stepBars.push_back(stepBeats.back());
    }
    const auto tempoSteps = pulseRegions(stepBeats, stepBars);
    require(tempoSteps.size() == 3 && tempoSteps[1].start == stepBars[8] &&
            tempoSteps[2].start == stepBars[16] && std::abs(tempoSteps[1].bpm-132) < .01,
        "sustained ten percent speed change and return keep exact starts");
    std::vector<double> delayed{0}, delayedBars{0};
    for (int bar = 0; bar < 15; ++bar) {
        for (int beat = 0; beat < 4; ++beat)
            delayed.push_back(delayed.back() + (bar == 6 ? .55 : .5));
        delayedBars.push_back(delayed.back());
    }
    require(pulseRegions(delayed,delayedBars).size() == 1,
        "one slower bar cannot create a tempo change");
    BeatAnalysis duplicate;
    for (int k=0; k<=40; ++k) {
        duplicate.beats.push_back(.5f*k);
        if (k%4==0) duplicate.downbeats.push_back(.5f*k);
        if (k==20) {
            duplicate.beats.push_back(10.18f);
            duplicate.downbeats.push_back(10.18f);
        }
    }
    Analysis cleaned;
    trackPulse({},duplicate,cleaned);
    require(cleaned.beats.size()==41 && cleaned.downbeats.size()==11,
        "a spurious subdivision also labelled a downbeat does not shift every subsequent bar");
    BeatAnalysis fast;
    fast.onsetStrength.resize(520);
    for (int i = 0; i <= 16; ++i) {
        fast.beats.push_back(.64f*i);
        if (i%4 == 0) fast.downbeats.push_back(.64f*i);
        fast.onsetStrength[32*i] = .4f;
        if (i < 16) fast.onsetStrength[32*i+16] = .8f;
    }
    Analysis interpreted;
    trackPulse({}, fast, interpreted);
    require(interpreted.beats.size() == 33 && interpreted.downbeats.size() == 9 &&
            std::abs(interpreted.detectedBpm-187.5) < .01,
        "recurring stronger half-pulse attacks support a fast four");
    std::fill(fast.onsetStrength.begin(), fast.onsetStrength.end(), .4f);
    trackPulse({}, fast, interpreted);
    require(interpreted.beats.size() == 17 && interpreted.downbeats.size() == 5,
        "steady subdivisions alone cannot justify a doubled tempo");
    BeatAnalysis scattered;
    scattered.onsetStrength.resize(800);
    for (int step = 0; step <= 48; ++step) {
        if (step%2 == 0 || step%12 == 1) scattered.beats.push_back(.32f*step);
        if (step%4 == 0) scattered.downbeats.push_back(.32f*step);
        scattered.onsetStrength[16*step] = .6f;
    }
    trackPulse({},scattered,interpreted);
    require(interpreted.beats.size() == 49 && interpreted.beatsPerBar == 4,
        "independent short pairs and repeated midpoint attacks support the faster pulse");
    std::fill(scattered.onsetStrength.begin(), scattered.onsetStrength.end(), .6f);
    trackPulse({},scattered,interpreted);
    require(interpreted.beats.size() < 49, "ambiguous subdivisions cannot force the faster pulse");
    BeatAnalysis extra;
    for (int i = 0; i <= 24; ++i) {
        extra.beats.push_back(.5f*i);
        if (i%4 == 0) extra.downbeats.push_back(.5f*i);
        if (i == 11) extra.beats.push_back(5.85f);
    }
    trackPulse({}, extra, interpreted);
    require(interpreted.beats.size() == 25 && interpreted.beats[12] == 6.,
        "an extra subdivision between otherwise complete bars cannot displace later beats");
    extra.beats.erase(extra.beats.begin()+10);
    trackPulse({}, extra, interpreted);
    require(interpreted.beats.size() == 25 && interpreted.beats[11] > 5.8,
        "missing main pulse prevents deletion of an ambiguous subdivision");
    BeatAnalysis halves;
    for (int i = 0; i <= 96; ++i) {
        halves.beats.push_back(i*.5f);
        if (i%4 == 0 || i == 42 || i == 46) halves.downbeats.push_back(i*.5f);
    }
    trackPulse({}, halves, interpreted);
    require(interpreted.downbeats.size() == 25 && interpreted.downbeats[11] == 22.,
        "mid-bar accents inside uninterrupted four-beat bars do not restart the grid");
    halves.downbeats.erase(halves.downbeats.begin()+12);
    halves.downbeats.insert(halves.downbeats.begin()+12,21.5f);
    trackPulse({}, halves, interpreted);
    require(interpreted.downbeats.size() == halves.downbeats.size(),
        "a genuine change in phase prevents suppressing half bars");
    BeatAnalysis transition;
    for (int i = 0; i <= 16; ++i) {
        transition.beats.push_back(i*.5f);
        if (i%4 == 0) transition.downbeats.push_back(i*.5f);
    }
    transition.beats.insert(transition.beats.end(), {8.5f, 9.f, 10.25f, 11.f, 12.f});
    for (int i = 0; i <= 15; ++i) {
        transition.beats.push_back(12.5f+i*.75f);
        if (i%3 == 0) transition.downbeats.push_back(12.5f+i*.75f);
    }
    transition.onsetStrength.resize(1200);
    trackPulse({}, transition, interpreted);
    require(interpreted.pulseRegions.size() == 2 && interpreted.pulseRegions[1].start == 12.5,
        "do not extend a new pulse into a quiet break");
    for (int i = 0; i < 6; ++i)
        transition.onsetStrength[static_cast<int>(std::round(400+i*37.5))] = 1.f;
    trackPulse({}, transition, interpreted);
    require(interpreted.pulseRegions.size() == 2 && interpreted.pulseRegions[1].start == 8. &&
            interpreted.pulseRegions[1].bpm == 80. && interpreted.beats[17] == 8.75 &&
            interpreted.downbeats[5] == 10.25, "new meter extends to a confirmed earlier onset");
    BeatAnalysis syncopated;
    for (int i = 0; i < 40; ++i) {
        syncopated.beats.push_back(i*.5f);
        if (i < 17 && i%4 == 0) syncopated.downbeats.push_back(i*.5f);
    }
    for (int i = 0; i <= 16; ++i) {
        syncopated.beats.push_back(20.f + i*.75f);
        if (i%4 == 0) syncopated.downbeats.push_back(20.f + i*.75f);
    }
    syncopated.onsetStrength.resize(1700);
    for (int i = 0; i < 8; ++i) syncopated.onsetStrength[400+i*75] = 1;
    trackPulse({}, syncopated, interpreted);
    require(interpreted.pulseRegions.size() == 2 && interpreted.pulseRegions[1].start == 8. &&
            interpreted.beats[17] == 8.75, "sustained duple accents can carry a weak offbeat");
    for (int i = 0; i < 24; ++i) syncopated.onsetStrength[400+i*25] = 1;
    trackPulse({}, syncopated, interpreted);
    require(interpreted.pulseRegions.size() == 2 && interpreted.pulseRegions[1].start == 20.,
        "a competing pulse at the previous speed keeps the original beats");
    BeatAnalysis halfTime;
    halfTime.onsetStrength.resize(2000);
    for (int i = 0; i <= 96; ++i) {
        if (i < 32 || i >= 64 || i%2 == 0) halfTime.beats.push_back(i*.4f);
        if (i%4 == 0 && (i < 32 || i >= 64 || i%8 == 0)) halfTime.downbeats.push_back(i*.4f);
        halfTime.onsetStrength[20*i] = 1;
    }
    trackPulse({}, halfTime, interpreted);
    require(interpreted.beats.size() == 97 && interpreted.downbeats.size() == 25 &&
            interpreted.pulseRegions.size() == 1, "confirmed half-time groove keeps the surrounding clock");
    halfTime.onsetStrength[20*41] = 0;
    trackPulse({}, halfTime, interpreted);
    require(interpreted.beats.size() == 81 && interpreted.pulseRegions.size() == 3,
        "a missing attack prevents bridging an ambiguous slow passage");
    auto gap = target;
    gap.erase(gap.begin()+7);
    auto unfilled = gap;
    std::vector<float> weak(1700, -10.f);
    refinePulseGrid(gap, targetBars, weak);
    require(gap == unfilled, "preserve a break with no activation");
    weak[176] = -1.f;
    refinePulseGrid(gap, targetBars, weak);
    require(gap.size() == target.size() && std::abs(gap[7] - 3.51) < 1.e-6,
        "combine sub-threshold beat evidence with the neighbouring pulse");

    for (int group : {2, 5, 7}) {
        AudioBuffer groove{16000, 1, std::vector<float>(16000 * 28)};
        std::vector<double> pulse, detected, expected;
        for (int i = 0; i <= 56; ++i) {
            pulse.push_back(i * .5);
            if (i % 2 == 0) detected.push_back(i * .5);
            const int phase = (i + group - 1) % group;
            if (group == 2 ? i % 2 == 0 : phase == 0) expected.push_back(i * .5);
            if (i == 56) break;
            const double frequency = phase % 2 ? 4200 : 80;
            for (int j = 0; j < 1200; ++j)
                groove.samples[i*8000 + j] = static_cast<float>(
                    (phase == 0 ? .75 : .25) * std::sin(6.283185307 * frequency * j / 16000));
        }
        if (group == 5) {
            BeatAnalysis busy;
            for (int beat = 0; beat <= 112; ++beat) {
                busy.beats.push_back(beat * .25f);
                if (beat%2 == 0) busy.downbeats.push_back(beat * .25f);
                if (beat%3 == 0 && beat < 112) busy.beats.push_back(beat*.25f+.08f);
            }
            Analysis recovered;
            trackPulse(groove,busy,recovered);
            require(recovered.beatsPerBar == 5 && recovered.beats.size() == pulse.size(),
                "repeating bass and treble support a slower five-beat pulse beneath crowded onsets");
        }
        refineBarAccents(groove, pulse, detected);
        require(detected == expected, "periodic bass accents identify odd bars with a pickup and protect duple meter");
    }
    // A short odd-meter passage between two ordinary sections shares
    // their tempo. The model has kept restarting every four beats.
    for (int meter : {5,7}) {
        constexpr int change = 32;
        const int back = change + 8 * meter;
        const int total = back + 32;
        AudioBuffer audio{16000, 1, std::vector<float>(total * 8000)};
        std::vector<double> pulse, localBars, expected;
        for (int i = 0; i <= total; ++i) {
            pulse.push_back(.5*i);
            const bool odd = i >= change && i < back;
            const int phase = odd ? (i-change)%meter : i%4;
            if (!phase) expected.push_back(.5*i);
            if (!(i%4)) localBars.push_back(.5*i);
            if (i == total) break;
            for (int j = 0; j < 1200; ++j)
                audio.samples[i*8000+j] = static_cast<float>((phase == 0 ? .8 : .2) *
                    std::sin(6.283185307 * (phase == 0 ? 80 : 4200) * j / 16000));
        }
        refineBarAccents(audio, pulse, localBars);
        require(localBars == expected, "local odd accents preserve both surrounding four-beat passages");
        const auto regions = pulseRegions(pulse, localBars);
        require(regions.size() == 3 && regions[1].pulses == meter &&
                regions[1].start == .5*change && regions[2].start == .5*back,
            "stable tempo changes grouping without moving a beat");
    }
}

void testPostprocessBoundaries()
{
    using namespace jamtaster::native;

    const auto [chromaLabels, chromaEvidence] = analyzeChromaChords(
        Matrix{22,144,std::vector<float>(22*144,-1.f)}, {0.0, 0.5, 1.0, 1.5}, 2.0);
    require(!chromaLabels.empty() && chromaEvidence.size() == 4 &&
            !chromaEvidence.front().candidates.empty(),
        "chroma analysis emits one ranked evidence row per beat interval");

    std::vector<TimedLabel> unstable{
        {0.1, 0.5, "C:min", 0.8},
        {0.55, 1.2, "C:maj", 0.9},
        {1.3, 1.3, "G", 0.1},
    };
    const auto stable = stabilizeChords(std::move(unstable), 1.4);
    require(stable.size() == 2 && stable.front().start == 0.0 &&
            stable.front().end == stable.back().start &&
            stable.front().label == "Cm" && stable.back().label == "C" && stable.back().end == 1.4,
        "close short gaps while retaining a confident change between minor and major");

    const std::vector<TimedLabel> cMajor{{0.0, 1.0, "C", 1.0}};
    const auto bass = contextualizeBass({
        {0.0, 0.4, 43, 90, 0.8},
        {0.02, 0.5, 48, 100, 0.9},
        {0.4, 0.9, 52, 80, 0.7},
        {0.8, 0.83, 55, 127, 1.0},
    }, cMajor);
    require(bass.size() == 2 && bass.front().midi == 48 &&
            bass.front().end == bass.back().start,
        "bass context prefers the chord root, removes tiny notes, and resolves overlap");
    auto pluck = sine(16000, 1, 1.);
    std::fill_n(pluck.samples.begin(), 8000, 0.F);
    std::vector<NoteEvent> late{{.1,.58,40}, {.62,.9,43}};
    alignBassAttacks(late, pluck);
    require(late[0].start == .1 && std::abs(late[1].start - .5) < .01 &&
        late[0].end == late[1].start && late[1].midi == 43,
        "an audible bass attack corrects late pitch evidence and preserves ordering");

    AudioBuffer low{16000, 1, std::vector<float>(16000)};
    for (std::size_t i = 0; i < low.frames(); ++i) {
        const double phase = 6.283185307179586 * 55. * i / low.sampleRate;
        low.samples[i] = float(.25*std::sin(phase) + .45*std::sin(2*phase) +
            (i < 8000 ? .10*std::sin(3*phase) : 0.));
    }
    std::vector<NoteEvent> octaves{{0,.18,45,88,.4}, {.2,.42,45,88,.9}, {.54,.84,45,88,.4}};
    correctBassOctaves(octaves, low, 34);
    require(octaves[0].midi == 45, "octave correction respects the bass floor");
    correctBassOctaves(octaves, low, 28);
    require(octaves[0].midi == 33 && octaves[0].end == .18 && octaves[1].midi == 45 &&
        octaves[2].midi == 45, "lower octave needs weak pitch confidence and an odd harmonic");

    ChordEvidence evidence;
    evidence.start = 0.0;
    evidence.end = 2.0;
    evidence.label = "C";
    evidence.profile[0] = 1.0;
    evidence.profile[4] = 0.8;
    evidence.profile[7] = 0.7;
    evidence.candidates = {{"C", 0.9}, {"Am", 0.4}, {"G", 0.2}};
    Matrix spectrum{16,144,std::vector<float>(16*144,-13.8f)};
    const auto tone = [&](int bin, float amplitude, int frames = 16) {
        for (int i = 0; i < frames; ++i) spectrum.at(i,bin) = std::log(amplitude);
    };
    tone(24,.8f);
    tone(38,.7f);
    tone(32,.8f);
    tone(46,.8f);
    tone(52,.8f);
    require(refineVoicing(spectrum,"Cmaj7",0,1,VoicingSource::Guitar) == "Cmaj9" &&
            refineVoicing(spectrum,"Cmaj7",0,1) == "Cmaj7" &&
            refineVoicing(spectrum,"Cmaj7/E",0,1,VoicingSource::Guitar) == "Cmaj7/E",
        "isolated guitar requires a complete voicing and preserves inversions");
    tone(38,.01f);
    require(refineVoicing(spectrum,"Cmaj7",0,1,VoicingSource::Guitar) == "Cmaj9",
        "a complete set of guide tones and the ninth can omit the fifth");
    tone(40,.4f);
    require(refineVoicing(spectrum,"Cmaj7",0,1,VoicingSource::Guitar) == "Cmaj7",
        "conflicting notes prevent a speculative extension");
    std::fill(spectrum.values.begin(),spectrum.values.end(),-13.8f);
    tone(24,1.f);
    tone(38,.7f,7);
    require(refineVoicing(spectrum,"C",0,1.5,VoicingSource::Guitar) == "C5",
        "a picked fifth remains part of the sustained riff harmony");
    tone(30,.14f,7);
    require(refineVoicing(spectrum,"Cm",0,1.5,VoicingSource::Guitar) == "Cm",
        "a quiet recurring minor third supports the model over a dominant root");
    tone(30,.00001f,7);
    tone(28,.5f,4);
    require(refineVoicing(spectrum,"C",0,1.5,VoicingSource::Guitar) == "C5",
        "brief passing second does not turn a picked fifth into a major chord");
    tone(28,.00001f,4);
    tone(32,.5f,4);
    require(refineVoicing(spectrum,"C",0,1.5,VoicingSource::Guitar) == "C",
        "a short but distinct third carries more harmonic weight than a passing second");
    tone(32,.5f,6);
    require(refineVoicing(spectrum,"C",0,1.5,VoicingSource::Guitar) == "C",
        "a third present for only part of a riff preserves the triad");
    std::fill(spectrum.values.begin(),spectrum.values.end(),-13.8f);
    tone(24,.6f);
    tone(38,1.f);
    require(refineVoicing(spectrum,"C",0,1.5) == "C5" &&
            refineVoicing(spectrum,"C",0,1) == "C",
        "a sustained fifth with no third can be a power chord");
    tone(32,.4f);
    tone(44,.7f);
    tone(38,.05f);
    tone(52,.45f,4);
    require(refineVoicing(spectrum,"C:7",0,1) == "C:7" &&
            refineVoicing(spectrum,"C",0,1) == "C",
        "a passing ninth or an audible third prevents a speculative voicing change");
    tone(52,.45f);
    require(refineVoicing(spectrum,"C:7",0,1) == "C9",
        "a stable ninth above a dominant seventh extends its quality");
    tone(52,.01f);
    tone(54,.7f);
    require(refineVoicing(spectrum,"C:7",0,1) == "C7#9",
        "an altered ninth is distinct from a natural ninth");
    tone(32,.7f);
    tone(38,.01f);
    require(refineVoicing(spectrum,"Cm7",0,1,VoicingSource::Guitar) == "C7#9",
        "guide tones and a raised ninth identify an altered dominant without a fifth");
    const auto contextual = contextualizeChords(
        {{0.0, 0.5, "C", 0.9}, {0.5, 1.0, "G", 0.4},
         {1.0, 1.5, "C", 0.9}},
        {evidence}, bass, {0.0, 0.5, 1.0, 1.5}, 2.0);
    require(!contextual.empty() && contextual.front().start == 0.0 &&
            contextual.back().end == 2.0,
        "chord context spans all beat bounds using chroma, key, and bass evidence");
    const auto passing = contextualizeChords({{0,.5,"C",2},{.5,1,"G",2,"C"},{1,2,"C",2}},
        {evidence}, {}, {0,.5,1,1.5}, 2);
    require(passing.size() == 3 && passing[1].label == "G", "preserve confident one-beat departures");
    const auto weak = contextualizeChords({{0,.5,"C",2},{.5,1,"G",.05,"C"},{1,2,"C",2}},
        {evidence}, {}, {0,.5,1,1.5}, 2);
    require(weak.size() == 1 && weak.front().label == "C",
        "chroma and surrounding harmony can support the runner-up in a close decision");
    std::vector<TimedLabel> repeats{
        {0,1,"G7",2},{1,2,"Cmaj7",2},{2,3,"G7",2},{3,4,"C",.4},
        {4,5,"G7",2},{5,6,"Cmaj7",2}};
    const std::vector<double> timestamps{0,.5,1,1.5,2,2.5,3,3.5,4,4.5,5,5.5,6};
    require(contextualizeChords(repeats, {}, {}, timestamps, 6)[3].label == "Cmaj7",
        "two independent G7 resolutions support a weak middle major seventh");
    repeats.back().label = "C7";
    require(contextualizeChords(repeats, {}, {}, timestamps, 6)[3].label == "C",
        "differing seventh qualities cannot promote a weak triad");
    repeats.back().label = "Cmaj7";
    repeats[3].confidence = 2;
    require(contextualizeChords(repeats, {}, {}, timestamps, 6)[3].label == "C",
        "a deliberate variation survives repeated resolutions");

    const std::vector<double> beats{
        0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0, 4.5, 5.0};
    const std::vector<DrumHit> detected{
        {0.5, "Snare", 90, 0.9, 0.8, "detected"},
        {2.5, "Snare", 90, 0.9, 0.8, "detected"},
    };
    auto bleed = detected;
    bleed.push_back({.51, "Mid Tom", 38, .30, .4, "detected"});
    bleed.push_back({1.5, "Mid Tom", 38, .30, .4, "detected"});
    bleed.push_back({2.5, "Mid Tom", 100, .75, .8, "detected"});
    const auto independent = repairDrums(bleed, {}, beats, 120., 4, 4);
    require(independent.size() == 4 && independent[1].time == 1.5 && independent.back().time == 2.5,
        "retain independent and strongly supported simultaneous tom hits");
    const auto hats = repairDrums({{.5,"Closed HH",80,.8,.6}, {.51,"Mid Tom",40,.2,.4},
            {1.,"Kick",110,.9,1.}, {1.01,"Mid Tom",80,.35,.8}, {1.5,"Mid Tom",90,.7,.6}},
        {{.5,"Mid Tom",40,.1,.3}}, beats, 120., 4, 4, 0);
    require(hats.size() == 4 && hats[0].lane == "Closed HH" && hats[2].lane == "Mid Tom" &&
        hats[3].time == 1.5, "exclude weak duplicate hat evidence before repair but keep a simultaneous accented tom");
    const auto repaired = repairDrums(detected,
        {{4.5, "Snare", 70, 0.4, 0.5, "candidate"},
         {4.0, "Kick", 100, 0.9, 0.8, "candidate"}},
        beats, 120.0, 4, 4, 2, 4, false);
    require(repaired.size() == 3 &&
            repaired.back().provenance == "repaired_repetition",
        "repetition repair adds supported snare candidates but not unrelated lanes");
    std::vector<double> fastBeats;
    for (int i = 0; i <= 16; ++i) fastBeats.push_back(.25*i);
    std::vector<DrumHit> busy;
    for (double t : {.5,.75,1.,1.25,1.75,2.25})
        busy.push_back({t,"Snare",90,.8,.9,"detected"});
    const std::vector<DrumHit> ghost{{1.5,"Snare",38,.10,.12,"candidate"}};
    const auto ghosts = repairDrums(busy,ghost,fastBeats,240.,4,4);
    require(ghosts.size() == 7 && ghosts[4].provenance == "repaired_ghost" && ghosts[4].time == 1.5,
        "weak repeated snare at the original attack time in a fast active phrase");
    busy.pop_back();
    require(repairDrums(busy,ghost,fastBeats,240.,4,4).size() == busy.size(),
        "isolated weak evidence cannot fill a sparse snare pattern");

    const auto rimmed = repairDrums({
        {0.0, "Kick", 80, 1.0, 1.0, "detected"},
        {2.0, "Kick", 80, 1.0, 1.0, "detected"},
        {4.0, "Kick", 80, 1.0, 1.0, "detected"},
        {0.01, "Cross-stick / Rim", 90, 1.0, 1.0, "detected"},
        {2.01, "Closed HH", 90, 1.0, 1.0, "detected"},
    }, {{1.0, "Snare", 80, 0.2, 0.2, "candidate"}},
        beats, 120.0, 4, 4, 2, 4, true);
    require(rimmed.size() == 3 &&
            std::all_of(rimmed.begin(), rimmed.end(), [](const DrumHit& hit) {
                return hit.lane == "Kick" && hit.velocity == 122;
            }),
        "rim mode retains and accents only the stable kick pattern");

    const auto shaped = shapeDrumDynamics({
        {0.0, "Snare", 90, 1.0, .48, "detected"},
        {0.5, "Snare", 90, 1.0, .78, "detected"},
        {1.0, "Kick", 90, 1.0, 1.0, "detected"},
        {1.25, "Snare", 90, 1.0, 1.0, "detected"},
        {1.5, "Snare", 90, 1.0, .2, "detected"},
    }, beats, {0.0, 2.0, 4.0}, 120.0, 4, 4);
    require(shaped[0].velocity == 38 && shaped[1].velocity == 122 &&
            shaped[2].velocity == 90 && shaped[3].velocity == 122 && shaped[4].velocity == 38,
        "use backbeats for uncertain dynamics and retain strong fills and quiet backbeats");

    std::vector<DrumHit> cymbals;
    for (int index = 0; index < 5; ++index) {
        cymbals.push_back({index * 0.5, "Crash", 100, 1.0, 1.0, "detected"});
    }
    const auto classified = classifyCymbals(
        cymbals, {0.0, 0.5, 1.0, 1.5, 2.0}, {0.0, 2.0}, {});
    require(classified.front().lane == "Crash" &&
            classified[1].lane == "Ride" &&
            classified.back().lane == "Crash" &&
            classified[1].provenance.ends_with("_ride_context"),
        "regular cymbals become rides except strong downbeat crashes");

    Analysis sectioned;
    sectioned.bpm = 120.0;
    sectioned.beatsPerBar = 4;
    for (int index = 0; index <= 8; ++index) sectioned.beats.push_back(index * 0.5);
    sectioned.downbeats = {0.0, 2.0, 4.0};
    sectioned.structures = {
        {0.0, 2.0, "Intro", 1.0}, {2.0, 4.0, "Verse", 1.0}};
    const auto choices = chooseSections(sectioned, 4.0);
    require(choices.size() == 2 && choices.front().beats == 4 &&
            choices.back().firstBeat == 4,
        "section choice snaps measured structures to complete bars");
    Analysis local;
    local.bpm = local.detectedBpm = 120;
    local.pulseRegions = {{0.,120.,4,4},{8.,96.,3,8}};
    local.structures = {{0.,8.,"A",1.},{8.,23.,"B",1.}};
    for (int i = 0; i < 16; ++i) local.beats.push_back(.5*i);
    for (int i = 0; i <= 24; ++i) local.beats.push_back(8. + .625*i);
    require(chooseSections(local,23.,true)[1].beats == 24 &&
            chooseSections(local,23.,false)[1].beats == 32 &&
            local.bpm == 120 && local.beatsPerBar == 4,
        "stretchable passage keeps its 24 actual pulses without changing project timing");
    require(chooseSections(local,23.,true)[1].timing.front().pulses == 3,
        "a confirmed local meter survives as the next bank's base pattern");
    local.structures.clear();
    const auto mixed = chooseSections(local,23.,true);
    require(mixed.size() == 1 && mixed.front().beats == 40 && mixed.front().timing.size() == 2 &&
        mixed.front().timing.back().bar == 4 && mixed.front().timing.back().bpm == 96,
        "in-section pulse and tempo change stays in a single bank");
    auto truncated = local;
    truncated.beats.pop_back();
    require(chooseSections(truncated,23.,true).front().timing.size() == 2 &&
            chooseSections(truncated,22.88,true).front().timing.empty() &&
            chooseSections(truncated,23.25,true).front().timing.empty() &&
            truncated.beats.size() == 40, "only a full final pulse may end a measured map at EOF");
    local.allowTimingMap = false;
    require(chooseSections(local,23.,true).front().timing.empty(), "explicit overrides keep the requested fixed grid");
    local.allowTimingMap = true;
    local.pulseRegions.back().supportingBars = 2;
    require(chooseSections(local,23.,true).front().timing.empty(), "unsupported local change keeps fixed grid");
    sectioned.beats.pop_back();
    sectioned.downbeats = {0, 1.5, 3.5};
    sectioned.detectedBpm = 120;
    sectioned.bpm = 90;
    const auto tail = chooseSections(sectioned, 4);
    require(tail.size() == 2 && tail[0].end == tail[1].start &&
        tail[1].end == 4 && tail[1].beats == 4, "no overlap or lost final beat with incomplete downbeats");
    Analysis longLoop;
    longLoop.bpm = 120;
    for (int i = 0; i <= 600; ++i) longLoop.beats.push_back(.5 * i);
    longLoop.structures = {{0, 300, "Loop", 1}};
    auto banks = chooseSections(longLoop, 300);
    require(banks.size() == 2 && banks[0].beats + banks[1].beats == 600 &&
        banks[0].end == banks[1].start && banks[1].end == 300, "split only for bank capacity");
    requireThrows([&] { (void)chooseSections(longLoop, 4000); }, "never truncate oversize arrangements");
    sectioned.structures.clear();
    const auto fallback = chooseSections(sectioned, 4.0);
    require(fallback.size() == 1 && fallback.front().role == "full" &&
            fallback.front().beats == 8,
        "section choice falls back to a bounded full sample");
    requireThrows([] {
        Analysis invalid;
        invalid.bpm = 120.0;
        (void)chooseSections(invalid, 1.0);
    }, "section choice rejects missing beat evidence");
    requireThrows([] {
        Analysis tooLong;
        tooLong.bpm = 120.0;
        tooLong.beatsPerBar = 4;
        tooLong.beats = {0.0, 0.5};
        (void)chooseSections(tooLong, 300.0);
    }, "section choice rejects a full sample beyond the 512-beat limit");
}

void testNativeAnalysisAndJamJarExport()
{
    using namespace jamtaster::native;
    const auto root = std::filesystem::temp_directory_path() /
        "jam2-jamtaster-native-export-boundary";
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    std::filesystem::create_directories(root / "stems");

    Analysis analysis;
    analysis.detectedBpm = 119.8;
    analysis.bpm = 120.0;
    analysis.beatsPerBar = 4;
    analysis.drumDivision = 4;
    analysis.beats = {0.0, 0.5, 1.0, 1.5, 2.0};
    analysis.downbeats = {0.0, 2.0};
    analysis.structures = {{0.0, 2.0, "Verse", 0.95}};
    analysis.chords = {
        {0.0, 1.0, "C:maj", 0.9}, {1.0, 2.0, "A:min7", 0.8}};
    AudioBuffer low{16000, 1, std::vector<float>(16000)};
    for (std::size_t i = 0; i < low.frames(); ++i) {
        const double phase = 6.283185307179586 * 55. * i / low.sampleRate;
        low.samples[i] = float(.25*std::sin(phase) + .45*std::sin(2*phase) +
            (i < 8000 ? .10*std::sin(3*phase) : 0.));
    }
    std::vector<NoteEvent> octaves{{0,.18,45,88,.4}, {.2,.42,45,88,.9}, {.54,.84,45,88,.4}};
    correctBassOctaves(octaves, low, 34);
    require(octaves[0].midi == 45, "octave correction respects the bass floor");
    correctBassOctaves(octaves, low, 28);
    require(octaves[0].midi == 33 && octaves[0].end == .18 && octaves[1].midi == 45 &&
        octaves[2].midi == 45, "lower octave needs weak pitch confidence and an odd harmonic");

    ChordEvidence evidence;
    evidence.start = 0.0;
    evidence.end = 0.5;
    evidence.label = "C";
    evidence.confidence = 0.7;
    evidence.profile[0] = 1.0;
    evidence.candidates = {{"C", 0.9}, {"Am", 0.4}};
    analysis.chordEvidence = {evidence};
    analysis.drums = {
        {0.0, "Kick", 110, 0.9, 1.0, "detected"},
        {0.25, "Snare", 30, 0.8, 0.5, "candidate"},
        {0.5, "Closed HH", 80, 0.7, 0.4, "detected"},
        {0.5, "Unknown", 127, 1.0, 1.0, "ignored"},
    };
    analysis.drumCandidates = {{0.25, "Snare", 30, 0.8, 0.5, "candidate"}};
    analysis.bass = {
        {0.0, 0.5, 48, 100, 0.9}, {1.0, 1.5, 45, 90, 0.8}};
    analysis.warnings = {"synthetic warning"};
    const SectionChoice choice{"verse", "Verse", 0.0, 2.0, 0, 4};

    Json quantization = Json::object();
    quantization["source"] = "native-test";
    const Json report = analysisJson(analysis, {choice}, {{"total", 0.25}},
        root / "source.wav", "source-hash", 8000, 16000, 1, quantization);
    const auto parsedReport = Json::parse(report.dump(-1));
    require(parsedReport.get("format").stringValue() == kAnalysisFormat &&
            parsedReport.get("input").get("duration_seconds").numberValue() == 2.0 &&
            parsedReport.get("analysis").get("warnings").isArray() &&
            parsedReport.get("arrangement").isArray(),
        "analysis JSON preserves input, musical evidence, warnings, and arrangement");

    std::map<std::string, std::filesystem::path> stems;
    for (const std::string& name : {"drums", "bass", "other", "vocals"}) {
        const auto path = root / "stems" / (name + ".wav");
        writeWavPcm16(path, sine(8000, 1, 4.0));
        stems[name] = path;
    }
    require(sha256File(stems.at("drums")).size() == 64,
        "file SHA-256 emits the complete lowercase digest");

    const auto imported = root / "Boundary_Song" / "imported";
    std::filesystem::create_directories(imported);
    writeWavPcm16(imported / "jamtaster-obsolete.wav", sine(8000, 1, 0.1));
    writeWavPcm16(imported / "user-owned.wav", sine(8000, 1, 0.1));
    const JamJarExport exported = exportJamJar(
        root, "Boundary Song", "source-hash", stems, analysis, {choice}, true, false);
    require(std::filesystem::exists(exported.path) && exported.jamjarBytes > 0 &&
            exported.assets.isArray() && exported.quantization.isObject() &&
            !std::filesystem::exists(imported / "jamtaster-obsolete.wav") &&
            std::filesystem::exists(imported / "user-owned.wav"),
        "JamJar export writes current assets and removes only obsolete owned WAVs");
    std::ifstream input(exported.path, std::ios::binary);
    const std::string encoded{
        std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    const Json jamjar = Json::parse(encoded);
    require(jamjar.get("beat_lane_schema").integerValue() == 3 &&
            jamjar.get("sections").isArray() && jamjar.get("looper").isObject() &&
            jamjar.get("track").get("metronome_bpm").integerValue() == 120,
        "exported JamJar parses with current schema, sections, looper, and timing");

    // Three 112-bar passages at 240 BPM exceed the document limit with
    // indentation. Verify the physical file retains every musical step.
    auto fast = analysis;
    fast.bpm = 240;
    fast.beats.clear();
    fast.downbeats.clear();
    const auto longStem = root / "stems" / "long.wav";
    writeWavPcm16(longStem, sine(8000, 1, 336.0));
    auto longStems = stems;
    for (auto& entry : longStems) entry.second = longStem;
    Analysis mapped;
    mapped.bpm = mapped.detectedBpm = 120;
    mapped.pulseRegions = {{0,120,4,4}, {8,150,5,4}};
    for (int i=0; i<16; ++i) mapped.beats.push_back(i*.5);
    for (int i=0; i<=20; ++i) mapped.beats.push_back(8+i*.4);
    const auto mappedChoices = chooseSections(mapped,16,true);
    const auto mappedJar = exportJamJar(root, "Mixed", "mapped", longStems, mapped, mappedChoices, false, true);
    std::ifstream mixedFile(mappedJar.path, std::ios::binary);
    const auto mixedSong = Json::parse(std::string{std::istreambuf_iterator<char>(mixedFile), std::istreambuf_iterator<char>()});
    const auto& clock = mixedSong.get("looper").get("banks").items().at(0).get("timing");
    const auto& change = clock.get("meter_changes").items().at(0);
    require(clock.get("version").integerValue() == 2 && change.get("bar").integerValue() == 5 &&
        change.get("bpm").integerValue() == 150 && change.get("beats_per_bar").integerValue() == 5 &&
        mappedJar.assets.items().front().get("frames").integerValue() == 128000 &&
        mixedSong.get("sections").items().front().get("beats").integerValue() == 36,
        "mixed-meter export keeps a sixteen-second WAV and thirty-six beat grid");
    mapped.beats.pop_back();
    const auto atEnd = chooseSections(mapped,16,true);
    const auto endJar = exportJamJar(root, "Trimmed", "trimmed", longStems, mapped, atEnd, false, true);
    require(atEnd.front().timing.size() == 2 && atEnd.front().beats == 36 &&
        endJar.assets.items().front().get("frames").integerValue() == 128000,
        "a clean cut after the last five-pulse bar keeps the mapped WAV length without a trailing attack");
    const auto large = exportJamJar(root, "Long Song", "long", longStems, fast,
        {{"first", "First", 0, 112, 0, 448}, {"middle", "Middle", 112, 224, 448, 448},
         {"last", "Last", 224, 336, 896, 448}}, false, false);
    constexpr std::size_t limit = 4U * 1024U * 1024U;
    std::ifstream largeFile(large.path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(largeFile), std::istreambuf_iterator<char>()};
    largeFile.close();
    const auto largeSong = Json::parse(bytes);
    require(bytes.size() == large.jamjarBytes && bytes.size() <= limit && largeSong.dump(2).size() > limit &&
            largeSong.get("looper").get("arrangement").get("steps").items().size() == 3,
        "large exports fit without truncating the arrangement");
    for (int bank = 0; bank < 3; ++bank) {
        const auto& section = largeSong.get("sections").items().at(bank);
        require(section.get("musical_patterns").items().size() == 448 &&
                section.get("beat_patterns").items().size() == 448,
            "compact exports retain every drum and music pattern");
    }
    auto oversized = choice;
    oversized.sourceLabel.assign(limit, 'X');
    requireThrows([&] {
        (void)exportJamJar(root, "Oversized", "oversized", stems, analysis, {oversized}, false, false);
    }, "the compact document must still fit the application limit");

    Analysis warped = analysis;
    warped.beats = {0.0, 0.45, 0.9, 1.35, 1.7, 2.3, 2.7, 3.1, 3.6};
    warped.downbeats = {0.0, 1.7, 3.6};
    warped.drums = {{1.7, "Kick", 110, 0.9, 1., "detected"}};
    warped.structures = {{0.0, 3.6, "Warped", 0.95}};
    warped.chords = {{0.0, 1.7, "C", 0.9}, {1.7, 3.6, "Am", 0.9}};
    warped.bass = {{0.0, 1.7, 48, 100, 0.9}, {1.7, 3.6, 45, 90, 0.8}};
    const SectionChoice warpedChoice{"warped", "Warped", 0.0, 3.6, 0, 8};
    const JamJarExport stretched = exportJamJar(
        root, "Warped Song", "warped-hash", stems, warped,
        {warpedChoice}, false, true);
    int stretchedAssets = 0;
    for (const auto& entry : std::filesystem::directory_iterator(
             root / "Warped_Song" / "imported")) {
        if (entry.path().extension() != ".wav") continue;
        const AudioBuffer rendered = readWav(entry.path());
        require(rendered.sampleRate == 8000 && rendered.frames() == 32000,
            "anchored JamJar export emits the exact fixed-grid frame count");
        ++stretchedAssets;
    }
    require(stretchedAssets == 4 &&
            stretched.quantization.dump(-1).find("\"time_stretch_enabled\":true") !=
                std::string::npos,
        "nonuniform eight-beat export anchors all four stems and reports stretching");

    const auto& bank = stretched.quantization.get("A");
    const auto hits = bank.get("drum_hits").dump(-1);
    const auto notes = bank.get("chords").dump(-1);
    const std::string atBar = "\"quantized_time\":1.7";
    require(bank.get("warp_anchor_count").integerValue() == 3 &&
            hits.find("\"beat_index\":4") != std::string::npos &&
            hits.find("\"step_index\":0") != std::string::npos &&
            hits.find(atBar) != std::string::npos &&
            notes.find(atBar) != notes.rfind(atBar),
        "kick, chord and bass share the audio warp at bar two");
    const auto unwarped = exportJamJar(
        root, "Original", "original", stems, warped, {warpedChoice}, false, false);
    const auto& original = unwarped.quantization.get("A");
    require(original.get("warp_anchor_count").integerValue(-1) == 0 &&
            original.get("drum_hits").dump(-1).find("\"quantized_time\":1.75") != std::string::npos &&
            original.get("chords").dump(-1).find("\"quantized_time\":1.75") != std::string::npos &&
            original.get("output_audio_seconds").numberValue() == 3.6,
        "without stretching audio and events stay on the original timeline");
    warped.beats[4] = 3.7;
    requireThrows([&] {
        (void)exportJamJar(root, "Reversed", "invalid", stems, warped, {warpedChoice}, false, true);
    }, "invalid bar positions fail before rendering");
    warped.beats[4] = 1.7;
    warped.beats.erase(warped.beats.begin() + 1);
    warped.downbeats = {0};
    const auto fallback = chooseSections(warped, 3.6);
    require(fallback.size() == 1 && fallback.front().beats == 8,
        "missing downbeats retain the complete excerpt");
    const auto recovered = exportJamJar(
        root, "Incomplete", "missing-pulse", stems, warped, fallback, false, true);
    require(!recovered.quantization.get("A").get("complete_beat_anchors").boolValue(true) &&
            stretched.quantization.get("A").get("complete_beat_anchors").boolValue() &&
            recovered.quantization.get("A").get("output_audio_seconds").numberValue() == 4.,
        "incomplete grid stretches from actual endpoints to exact project length");

    std::vector<SectionChoice> tooMany(13, choice);
    requireThrows([&] {
        (void)exportJamJar(root, "Too Many", "source-hash", stems,
            analysis, tooMany, false, false);
    }, "JamJar export rejects more than twelve sections");
    auto missingStem = stems;
    missingStem.erase("vocals");
    requireThrows([&] {
        (void)exportJamJar(root, "Missing Stem", "source-hash", missingStem,
            analysis, {choice}, false, false);
    }, "JamJar export rejects an incomplete stem set");

    std::filesystem::remove_all(root, ignored);
}

void testNativeStretchLength()
{
    const auto source = sine(22050, 1, 0.8);
    const auto stretched = jamtaster::native::stretchAudio(source, 22050);
    require(stretched.sampleRate == source.sampleRate, "stretch sample rate");
    require(stretched.channels == 1, "stretch channel count");
    require(stretched.frames() == 22050, "stretch exact output length");
    double openingSquare = 0.0;
    constexpr std::size_t openingFrames = 1102;
    for (std::size_t frame = 0; frame < openingFrames; ++frame)
        openingSquare += stretched.samples[frame] * stretched.samples[frame];
    require(std::sqrt(openingSquare / openingFrames) > 0.1,
        "latency-compensated stretch must not add processor warm-up silence");
    double closingSquare = 0.0;
    for (std::size_t frame = stretched.frames() - openingFrames;
        frame < stretched.frames(); ++frame)
        closingSquare += stretched.samples[frame] * stretched.samples[frame];
    require(std::sqrt(closingSquare / openingFrames) > 0.1,
        "latency-compensated stretch must not taper the segment tail to silence");

    const auto barSource = sine(22050, 1, 1.6);
    const std::vector<std::size_t> inputBounds{0, 17640, 35280};
    const std::vector<std::size_t> outputBounds{0, 18000, 36000};
    const auto anchored = jamtaster::native::stretchAudioAnchored(
        barSource, inputBounds, outputBounds);
    require(anchored.frames() == outputBounds.back(),
        "bar-anchored stretch exact output length");
    constexpr std::size_t seamWindow = 512;
    double seamSquare = 0.0;
    for (std::size_t frame = outputBounds[1] - seamWindow;
        frame < outputBounds[1] + seamWindow; ++frame) {
        seamSquare += anchored.samples[frame] * anchored.samples[frame];
    }
    require(std::sqrt(seamSquare / (2 * seamWindow)) > 0.1,
        "bar-anchored stretch must retain audio across its join");
}

void testSectionSplittingRequiresLongRecording()
{
    using namespace jamtaster::native;
    constexpr double beatSeconds = 0.5;
    constexpr double barSeconds = beatSeconds * 4.0;

    const auto analysisWithChange = [&](int barCount, int transitionBar) {
        Analysis analysis;
        analysis.beatsPerBar = 4;
        for (int beat = 0; beat <= barCount * analysis.beatsPerBar; ++beat)
            analysis.beats.push_back(beat * beatSeconds);
        for (int bar = 0; bar <= barCount; ++bar)
            analysis.downbeats.push_back(bar * barSeconds);
        for (int bar = 0; bar < barCount; ++bar) {
            const double start = bar * barSeconds;
            const bool secondPattern = bar >= transitionBar;
            analysis.chords.push_back({start, start + barSeconds,
                secondPattern ? "C" : "Am", 1.0});
            analysis.bass.push_back({start, start + 0.4,
                secondPattern ? 48 : 45, 100, 1.0});
            for (int beat = 0; beat < analysis.beatsPerBar; ++beat) {
                analysis.drums.push_back({start + beat * beatSeconds,
                    secondPattern ? "Ride" : "HiHat", 100, 1.0, 1.0, "test"});
            }
        }
        return analysis;
    };

    const auto shortSections = inferSongSections(
        analysisWithChange(6, 3), 6 * barSeconds, {});
    require(shortSections.size() == 1 && shortSections.front().start == 0.0 &&
        std::abs(shortSections.front().end - 6 * barSeconds) < 1.0e-9,
        "six-bar Jam2 performance must remain one full section");

    const auto thresholdSections = inferSongSections(
        analysisWithChange(32, 16), 32 * barSeconds, {});
    require(thresholdSections.size() == 1,
        "thirty-two-bar recording must remain one section");
    auto shorterMixed = analysisWithChange(25, 10);
    shorterMixed.downbeats.resize(11);
    for (int bar = 1; bar <= 12; ++bar) shorterMixed.downbeats.push_back(20.+bar*2.5);
    shorterMixed.pulseRegions = {{0.,120.,4,10},{20.,120.,5,12}};
    require(inferSongSections(shorterMixed,50.,{}).size() == 1,
        "ten bars of four and twelve of five stay together even though the opening meter suggests 25 bars");
    auto shortContrast = analysisWithChange(32, 16);
    shortContrast.pulseRegions = {{0.,120.,4,16},{32.,96.,4,16}};
    require(inferSongSections(shortContrast,32*barSeconds,{}).size() == 2,
        "a sustained change of pulse with clear new harmony and rhythm can split shorter material");
    shortContrast.pulseRegions.back() = {32.,120.,2,32};
    require(inferSongSections(shortContrast,32*barSeconds,{}).size() == 1,
        "ambiguous half-bar accents cannot corroborate a split in a shorter groove");
    shortContrast.pulseRegions.back() = {32.,96.,4,16};
    for (auto& hit : shortContrast.drums) hit.lane = "HiHat";
    require(inferSongSections(shortContrast,32*barSeconds,{}).size() == 1,
        "a short repeated groove stays intact through tempo and chord movement");

    constexpr int longBars = 33;
    constexpr int transitionBar = 20;
    const auto longAnalysis = analysisWithChange(longBars, transitionBar);
    const std::map<std::string, AudioBuffer> stems{
        {"drums", sine(1000, 1, longBars * barSeconds)},
        {"bass", sine(1000, 1, longBars * barSeconds)},
    };
    const auto longSections = inferSongSections(
        longAnalysis, longBars * barSeconds, stems);
    require(longSections.size() == 2,
        "recording above thirty-two bars remains eligible for section splitting");
    require(std::abs(longSections.front().end - transitionBar * barSeconds) < 1.0e-9 &&
        std::abs(longSections.back().start - transitionBar * barSeconds) < 1.0e-9,
        "long recording section split must follow measured musical change");
    require(inferSongSections(longAnalysis, longBars * barSeconds, stems, 8, 1).size() == 1,
        "a single requested section has no internal cuts");
    auto movingTogether = longAnalysis;
    for (auto& hit : movingTogether.drums) hit.lane = "HiHat";
    require(inferSongSections(movingTogether, longBars*barSeconds, stems).size() == 1,
        "a bass following a chord change is not independent evidence of a new passage");
    auto timedReturn = analysisWithChange(48,16);
    for (int bar = 32; bar < 48; ++bar) {
        timedReturn.chords[bar].label = timedReturn.chords.front().label;
        timedReturn.bass[bar].midi = timedReturn.bass.front().midi;
        for (int k = 0; k < 4; ++k) timedReturn.drums[bar*4+k].lane = "HiHat";
    }
    for (int bar = 4; bar < 16; ++bar)
        for (int k = 0; k < 4; ++k) timedReturn.drums[bar*4+k].lane = "Ride";
    for (int bar = 16; bar < 32; ++bar)
        for (int k = 1; k < 4; ++k) timedReturn.drums[bar*4+k].lane = "HiHat";
    require(inferSongSections(timedReturn,48*barSeconds,{}).size() == 2,
        "a smaller rhythm change alone is insufficient to split the return");
    timedReturn.pulseRegions = {{0.,120.,4,16},{32.,108.,4,16},{64.,120.,4,16}};
    const auto returned = inferSongSections(timedReturn,48*barSeconds,{});
    require(returned.size() == 3 && returned.back().start == 64.,
        "a returning tempo and matching phrase can corroborate a smaller rhythm change");
    auto restless = analysisWithChange(48,48);
    for (int bar = 0; bar < 48; ++bar) {
        restless.chords[bar].label = std::array{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B",
            "Cm","Dm","Em","Fm","Gm","Am","Bm"}[bar%19];
        for (int j = 0; j < 4; ++j)
            restless.drums[bar*4+j].lane = std::to_string(bar);
    }
    require(inferSongSections(restless, 48*barSeconds, {}).size() == 1,
        "continuous harmonic and rhythmic variation has no exceptional boundary");
    // A contrasting middle passage between two variable 12-bar
    // phrases. No individual instrument enters or exits at the joins.
    auto varied = analysisWithChange(36,36);
    std::map<std::string,AudioBuffer> levels{{"other",sine(1000,1,36*barSeconds)}};
    for (int bar = 0; bar < 36; ++bar) {
        const bool middle = bar >= 12 && bar < 24;
        varied.chords[bar].label = middle ? "Fm9" :
            std::array{"C","Dm","Em7","F","G7","Am","Bm7b5"}[bar%12%7];
        for (int beat = 0; beat < 4; ++beat)
            varied.drums[bar*4+beat].lane = std::to_string(middle ? 6+bar%3 : bar%6);
    }
    require(inferSongSections(varied,36*barSeconds,levels).size() == 1,
        "ordinary variation stays intact without corroborating stem contrast");
    for (int i = 12*2000; i < 24*2000; ++i) levels.at("other").samples[i] *= .6f;
    auto pulseOnly = analysisWithChange(48,48);
    pulseOnly.pulseRegions = {{0.,120.,4,16},{32.,108.,4,16},{64.,120.,4,16}};
    require(inferSongSections(pulseOnly,48*barSeconds,{}).size() == 1,
        "timing evidence alone never creates section boundaries");
    const auto middle = inferSongSections(varied,36*barSeconds,levels);
    require(middle.size()==3 && middle[1].start==24 && middle[1].end==48,
        "sustained harmony, rhythm and stem contrast survive a high variation baseline");
    auto energyOnly = stems;
    for (auto& [name, stem] : energyOnly)
        for (int i = 0; i < static_cast<int>(stem.frames()); ++i)
            if (i/2000 >= 16 && i/2000 < 24) stem.samples[i] *= .05f;
    require(inferSongSections(analysisWithChange(longBars,longBars), longBars*barSeconds, energyOnly).size() == 1,
        "even simultaneous level changes require independent musical contrast");
    auto exchange = stems;
    for (auto& [name, stem] : exchange)
        for (int i = 0; i < static_cast<int>(stem.frames()); ++i)
            if ((i/2000 >= 16) == (name == "drums")) stem.samples[i] *= .05f;
    const auto swapped = inferSongSections(analysisWithChange(longBars,longBars), longBars*barSeconds, exchange);
    require(swapped.size() == 2 && swapped[1].start == 16*barSeconds,
        "opposing sustained instrument changes separate otherwise identical passages");

    const auto withPattern = [&](auto pattern) {
        auto song = analysisWithChange(48, 48);
        for (int bar = 0; bar < 48; ++bar) {
            if (!pattern(bar)) continue;
            song.chords[bar].label = "C";
            song.bass[bar].midi = 48;
            for (int beat = 0; beat < 4; ++beat)
                song.drums[4 * bar + beat].lane = "Ride";
        }
        return inferSongSections(song, 48 * barSeconds + .25, {});
    };
    require(withPattern([](int bar) { return bar == 18 || bar == 19; }).size() == 1,
        "a two-bar fill in a steady groove does not split the song");
    require(withPattern([](int bar) { return bar % 8 >= 4; }).size() == 1,
        "an eight-bar cycle is not a sequence of sections");
    const auto reprise = withPattern([](int bar) { return bar >= 16 && bar < 24; });
    require(reprise.size() == 3 && reprise[0].end == 16 * barSeconds &&
        reprise[1].end == 24 * barSeconds && reprise[2].end == 48 * barSeconds + .25,
        "a sustained contrasting passage and return preserve the full annotated tail");
    auto fast = analysisWithChange(48,16);
    for (auto& t : fast.beats) t *= .5;
    for (auto& t : fast.downbeats) t *= .5;
    for (auto& chord : fast.chords) {
        if (chord.start >= 24*barSeconds) chord.label = "Am";
        chord.start *= .5;
        chord.end *= .5;
    }
    for (auto& hit : fast.drums) {
        if (hit.time >= 24*barSeconds) hit.lane = "HiHat";
        hit.time *= .5;
    }
    fast.bass.clear();
    require(inferSongSections(fast,48.,{}).size() <= 2,
        "fast eight-bar break cannot create a tiny internal bank");
}

#if JAMTASTER_NATIVE_HAS_DEMUCS
void testDemucsStftRoundTrip()
{
    constexpr int frames = 8192;
    Eigen::MatrixXf source(2, frames);
    for (int frame = 0; frame < frames; ++frame) {
        source(0, frame) = 0.35F * std::sin(0.013F * static_cast<float>(frame)) +
            0.12F * std::cos(0.071F * static_cast<float>(frame));
        source(1, frame) = 0.28F * std::sin(0.019F * static_cast<float>(frame));
    }
    demucsonnx::stft_buffers buffers(frames);
    Eigen::Tensor3dXcf spectrum(2, buffers.nb_bins, buffers.nb_frames);
    demucsonnx::stft(buffers, source, spectrum);
    struct ExpectedBin {
        int frequency;
        int frame;
        float real;
        float imaginary;
    };
    static constexpr ExpectedBin expected[]{
        {0, 0, 0.847736597F, 0.0F},
        {1, 0, -0.859175801F, 2.98023224e-8F},
        {10, 1, 1.0207603F, -1.38595355F},
        {100, 2, 2.75608113e-6F, 2.30270757e-6F},
        {500, 4, -3.00348724e-9F, 5.03441271e-8F},
        {1024, 5, 1.57742761e-8F, 4.04543243e-8F},
        {2048, 8, -5.60879707e-5F, 0.0F},
    };
    for (const auto& bin : expected) {
        const auto actual = spectrum(0, bin.frequency, bin.frame);
        const float error = std::abs(actual - std::complex<float>(bin.real, bin.imaginary));
        require(error < 2.0e-5F,
            "Demucs STFT differs from PyTorch at bin " +
            std::to_string(bin.frequency) + ", frame " + std::to_string(bin.frame) +
            ": error=" + std::to_string(error));
    }
    Eigen::MatrixXf reconstructed(2, frames);
    demucsonnx::istft(buffers, spectrum, reconstructed);

    const float maximumError = (source - reconstructed).cwiseAbs().maxCoeff();
    const float sourceEnergy = source.squaredNorm();
    const float measuredGain = sourceEnergy > 0.0F
        ? source.cwiseProduct(reconstructed).sum() / sourceEnergy
        : 0.0F;
    require(maximumError < 2.0e-5F,
        "Demucs normalized STFT roundtrip: max_error=" +
        std::to_string(maximumError) + ", gain=" + std::to_string(measuredGain));
}
#endif

} // namespace

int main()
{
    try {
        testAudioBuffer();
        testWorkerProtocolJson();
        testResampler();
        testMel();
        testAdtofFeatures();
        testWavRoundTrip();
        testWavMixAndCrop();
        testPipelineUtilities();
        testSongReview();
        testOriginalChordEvidence();
        testRepeatedHarmony();
        testMeterPassage();
        testExploreRhythm();
        testOfflinePulseTiming();
        testPostprocessBoundaries();
        testNativeAnalysisAndJamJarExport();
        testNativeStretchLength();
        testSectionSplittingRequiresLongRecording();
#if JAMTASTER_NATIVE_HAS_DEMUCS
        testDemucsStftRoundTrip();
#endif
        std::cout << "JamTaster native unit tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "JamTaster native unit test failed: " << error.what() << '\n';
        return 1;
    }
}
