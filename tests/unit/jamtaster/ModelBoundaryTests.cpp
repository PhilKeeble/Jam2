#include "Adtof.hpp"
#include "Dsp.hpp"
#include <cstdlib>
#include "BasicPitch.hpp"
#include "BeatThis.hpp"
#include "ExploreThis.hpp"
#include "Jiang.hpp"
#include "DemucsAdapter.hpp"
#include "OnnxModel.hpp"
#include "Wav.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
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

jamtaster::native::AudioBuffer syntheticMusic(
    int sampleRate, double seconds, bool stereo = false)
{
    jamtaster::native::AudioBuffer audio;
    audio.sampleRate = sampleRate;
    audio.channels = stereo ? 2 : 1;
    const std::size_t frames = static_cast<std::size_t>(
        std::llround(sampleRate * seconds));
    audio.samples.assign(frames * static_cast<std::size_t>(audio.channels), 0.0F);
    constexpr double pi = 3.1415926535897932384626433832795;
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const double time = static_cast<double>(frame) / sampleRate;
        float value = static_cast<float>(
            0.22 * std::sin(2.0 * pi * 110.0 * time) +
            0.16 * std::sin(2.0 * pi * 164.813778 * time) +
            0.12 * std::sin(2.0 * pi * 220.0 * time));
        const double beatPhase = std::fmod(time, 0.5);
        if (beatPhase < 0.012) {
            const double envelope = 1.0 - beatPhase / 0.012;
            value += static_cast<float>(0.65 * envelope *
                std::sin(2.0 * pi * 1400.0 * time));
        }
        value = std::clamp(value, -1.0F, 1.0F);
        for (int channel = 0; channel < audio.channels; ++channel) {
            audio.samples[frame * static_cast<std::size_t>(audio.channels) +
                static_cast<std::size_t>(channel)] =
                channel == 0 ? value : value * 0.8F;
        }
    }
    return audio;
}

void testProviders(const std::filesystem::path& models)
{
    using namespace jamtaster::native;
    Acceleration disabled(models, Workload::Analysis, 201, {false, -1});
    require(!disabled.available(Network::Drums) &&
        disabled.diagnostics().get("reason").stringValue() == "CPU requested",
        "explicit CPU execution bypasses DirectML");
    Acceleration missing(models, Workload::Analysis, 201, {true, 99999});
    require(!missing.available(Network::Pitch) && !missing.diagnostics().get("reason").stringValue().empty(),
        "missing adapter gives a CPU fallback reason");
    const auto music = syntheticMusic(44100, 2.0);
    Adtof reference(models / "adtof.onnx", 1, &disabled);
    const auto full = reference.analyze(music);
    Adtof fallback(models / "adtof.onnx", 1, &missing);
    const auto recovered = fallback.analyze(music);
    require(recovered.probabilities == full.probabilities, "adapter failure preserves CPU inference");
    const std::array<float,5> thresholds{.036F,.048F,.036F,.015F,.06F};
    const auto reused = Adtof::detect(full.probabilities, thresholds);
    const auto repeated = reference.analyze(music, thresholds);
    require(!reused.empty() && reused.size() == repeated.hits.size() &&
        std::equal(reused.begin(), reused.end(), repeated.hits.begin(), [](const auto& a, const auto& b) {
            return a.midi == b.midi && a.time == b.time && a.confidence == b.confidence;
        }), "reusing frame probabilities preserves candidate hits");
    requireThrows([&]{ (void)Adtof::detect({1.0F}, thresholds); }, "invalid frame width rejected");

    // Verify the shipped partition boundary even on CPU-only builders.
    OnnxModel cnn(models / "adtof_cnn.onnx", 1), rnn(models / "adtof_rnn.onnx", 1);
    auto bank = adtofLogFilterbank(music.mono());
    auto features = cnn.run(bank.values, {1,201,84,1});
    require(features.size() == 1 && features[0].shape == std::vector<int64_t>{1,201,640},
        "convolution graph exposes the expected feature layout");
    const auto split = rnn.run(features[0].values, features[0].shape);
    auto parity = [&](const auto& values) {
        require(values.size() == full.probabilities.size() &&
            std::equal(values.begin(), values.end(), full.probabilities.begin(),
                [](float a, float b){ return std::abs(a-b) < 1e-4F; }),
            "partitioned drum probabilities match the original graph");
    };
    parity(split.at(0).values);
    std::vector<float> time(2751840);
    const float expected[]{.06666325F, .01973724F, .22633661F, .00841126F};
    for (size_t i=0; i<4; ++i) std::fill_n(time.data()+i*687960, 687960, expected[i]);
    require(Acceleration::validProbe(Network::Drums, time), "known response accepted");
    time[0] = 12353.F;
    require(!Acceleration::validProbe(Network::Drums, time), "finite corrupt output rejected");
    time[0] = std::numeric_limits<float>::quiet_NaN();
    require(!Acceleration::validProbe(Network::Drums, time), "non-finite output rejected");

#ifdef _WIN32
    char enabled[2]{};
    size_t length = 0;
    if (getenv_s(&length, enabled, sizeof enabled, "JAM2_TEST_DIRECTML") || enabled[0] != '1') return;
    Acceleration gpu(models, Workload::AnalysisWithStems, 201);
    Adtof hybrid(models / "adtof.onnx", 1, &gpu);
    parity(hybrid.analyze(music).probabilities);
    BasicPitch batch(models / "basic_pitch.onnx", 1, &gpu);
    BasicPitch single(models / "basic_pitch.onnx", 1);
    const auto actual = batch.analyze(music, 40, 80);
    const auto wanted = single.analyze(music, 40, 80);
    require(actual.activationFrames == wanted.activationFrames && actual.notes.size() == wanted.notes.size(),
        "partial pitch batch preserves the valid windows");
    const auto longMusic = syntheticMusic(22050, 31.0);
    BeatThis beat(models / "beat_this.onnx", 2, &gpu);
    BeatThis cpuBeat(models / "beat_this.onnx", 2);
    require(beat.analyze(longMusic).beats == cpuBeat.analyze(longMusic).beats,
        "fixed beat frames preserve beat locations");
    const auto mel = rhythmSpectrogram(longMusic);
    const auto sequence = [&](Acceleration* device) {
        ExploreThis model(models / "explore_this.onnx", 2, device);
        return decodeTatums(model.predict(mel), static_cast<int>(mel.rows), PulseDecoder::Sequence);
    };
    const auto accelerated = sequence(&gpu);
    const auto cpuSequence = sequence(nullptr);
    require(!cpuSequence.beats.empty() && cpuSequence.beats == accelerated.beats &&
            cpuSequence.downbeats == accelerated.downbeats, "Explore This CPU/DirectML bar and beat parity across a join");
    Jiang chord(models / "jiang.onnx", 1, &gpu);
    auto prediction = chord.predict(music);
    const auto cpuChords = Jiang(models / "jiang.onnx", 1).predict(music);
    require(std::equal(prediction.probabilities.values.begin(), prediction.probabilities.values.end(),
        cpuChords.probabilities.values.begin(), cpuChords.probabilities.values.end(),
        [](float a, float b){ return std::abs(a-b) < .001F; }), "Jiang CPU/DirectML parity");
    require(!Jiang::decode(prediction).chords.empty(), "accelerated chord prediction");
    for (auto n : {Network::Beat, Network::Explore, Network::Jiang, Network::Pitch, Network::DrumFeatures})
        require(std::string(gpu.device(n)) == "directml", gpu.diagnostics().dump());
    require(!gpu.run(Network::Pitch, {}, {}) && !gpu.available(Network::Pitch),
        "failed GPU run retires the session");
    require(batch.analyze(music, 40, 80).notes.size() == wanted.notes.size(),
        "CPU resumes after GPU execution failure");
#endif
}

void testRawOnnxBoundary(const std::filesystem::path& models)
{
    using namespace jamtaster::native;
    require(!OnnxModel::runtimeVersion().empty(),
        "ONNX Runtime publishes a version string");
    requireThrows([&] {
        OnnxModel missing(models / "missing.onnx", 1);
        (void)missing;
    }, "ONNX wrapper rejects a missing graph");

    OnnxModel model(models / "basic_pitch.onnx", 1);
    require(model.inputs().size() == 1 && !model.inputs().front().name.empty() &&
            !model.outputs().empty() &&
            std::all_of(model.outputs().begin(), model.outputs().end(),
                [](const TensorDescription& output) {
                    return !output.name.empty() && !output.shape.empty();
                }),
        "ONNX wrapper describes the staged graph's input and outputs");
    requireThrows([&] {
        (void)model.run({0.0F, 1.0F}, {1});
    }, "ONNX wrapper rejects a value count that disagrees with its shape");
    requireThrows([&] {
        (void)model.run({}, {-1});
    }, "ONNX wrapper rejects a non-concrete runtime shape");
    requireThrows([&] {
        (void)model.run({}, {
            (std::numeric_limits<std::int64_t>::max)(),
            (std::numeric_limits<std::int64_t>::max)()});
    }, "ONNX wrapper detects tensor element-count overflow");
}

void testBeatThis(const std::filesystem::path& models)
{
    using namespace jamtaster::native;
    BeatThis model(models / "beat_this.onnx", 1);
    const auto clip = syntheticMusic(22050, 3.0);
    const BeatAnalysis result = model.analyze(clip);
    ExploreThis other(models / "explore_this.onnx", 1);
    const auto mel = rhythmSpectrogram(clip);
    const auto peaks = other.predict(mel);
    require(!peaks.empty() && peaks.back().frame < int(mel.rows), "padding leaked into the short clip");
    requireThrows([&] { other.predict(Matrix{1, 64, std::vector<float>(64)}); }, "invalid rhythm feature width");

    require(result.beatLogits.size() == 151 &&
            result.downbeatLogits.size() == result.beatLogits.size() &&
            result.preprocessingSeconds >= 0.0 && result.inferenceSeconds >= 0.0 &&
            result.postprocessingSeconds >= 0.0 &&
            result.beats.size() >= 4 &&
            std::all_of(result.beatLogits.begin(), result.beatLogits.end(),
                [](float value) { return std::isfinite(value); }) &&
            std::all_of(result.downbeatLogits.begin(), result.downbeatLogits.end(),
                [](float value) { return std::isfinite(value); }) &&
            std::is_sorted(result.beats.begin(), result.beats.end()) &&
            std::is_sorted(result.downbeats.begin(), result.downbeats.end()) &&
            std::all_of(result.beats.begin(), result.beats.end(), [](float beat) {
                return std::isfinite(beat) && beat >= 0.0F && beat <= 3.1F;
            }),
        "Beat This returns fixed-rate logits and bounded sorted beat events");
}

void testBasicPitch(const std::filesystem::path& models)
{
    using namespace jamtaster::native;
    BasicPitch model(models / "basic_pitch.onnx", 1);
    requireThrows([&] {
        (void)model.analyze(syntheticMusic(22050, 0.1), 20, 60);
    }, "Basic Pitch rejects a MIDI range outside 21..108");
    const PitchAnalysis result = model.analyze(syntheticMusic(22050, 2.0), 40, 80);
    require(result.activationFrames == 172 && !result.notes.empty() &&
            result.preprocessingSeconds >= 0.0 && result.inferenceSeconds >= 0.0 &&
            result.postprocessingSeconds >= 0.0 &&
            std::is_sorted(result.notes.begin(), result.notes.end(),
                [](const PitchNote& left, const PitchNote& right) {
                    return left.start != right.start
                        ? left.start < right.start : left.midi < right.midi;
                }) &&
            std::all_of(result.notes.begin(), result.notes.end(), [](const PitchNote& note) {
                return note.start >= 0.0 && note.end > note.start && note.end <= 2.0 &&
                    note.midi >= 40 && note.midi <= 80 &&
                    note.velocity >= 1 && note.velocity <= 127 &&
                    std::isfinite(note.confidence);
            }),
        "Basic Pitch emits bounded, ordered notes within the requested MIDI range");
}

void testAdtof(const std::filesystem::path& models)
{
    using namespace jamtaster::native;
    Adtof model(models / "adtof.onnx", 1);
    requireThrows([&] {
        (void)model.analyze(syntheticMusic(44100, 0.1),
            {0.1F, 0.2F, std::numeric_limits<float>::quiet_NaN(), 0.2F, 0.3F});
    }, "ADTOF rejects a non-finite activation threshold");
    const DrumAnalysis result = model.analyze(
        syntheticMusic(44100, 2.0), {0.0F, 0.0F, 0.0F, 0.0F, 0.0F});
    static const std::array<std::string, 5> lanes{
        "Kick", "Snare", "Mid Tom", "Closed HH", "Crash"};
    require(result.activationFrames == 201 &&
            result.preprocessingSeconds >= 0.0 && result.inferenceSeconds >= 0.0 &&
            result.postprocessingSeconds >= 0.0 && !result.hits.empty() &&
            std::is_sorted(result.hits.begin(), result.hits.end(),
                [](const DrumEvent& left, const DrumEvent& right) {
                    return left.time != right.time
                        ? left.time < right.time : left.midi < right.midi;
                }) &&
            std::all_of(result.hits.begin(), result.hits.end(), [&](const DrumEvent& hit) {
                return hit.time >= 0.0 && hit.time <= 2.1 &&
                    std::find(lanes.begin(), lanes.end(), hit.lane) != lanes.end() &&
                    std::isfinite(hit.confidence);
            }),
        "ADTOF emits sorted, classified, bounded drum activations");
}

void testJiang(const std::filesystem::path& models)
{
    using namespace jamtaster::native;
    Jiang model(models / "jiang.onnx", 4);
    requireThrows([&]{ (void)model.predict({}); }, "reject empty Jiang input");
    requireThrows([&]{ (void)Jiang::decode({}); }, "reject empty posteriors");
    const auto music = syntheticMusic(22050, 24.0);
    Matrix features;
    const auto prediction = model.predict(music, &features);
    const auto result = Jiang::decode(prediction);
    require(result.featureFrames == 1 + music.frames()/512 && features.columns == 144 &&
            features.rows == 1 + music.frames()/2048, "Jiang features across overlapping windows");
    require(std::all_of(features.values.begin(), features.values.end(), [](float v) { return std::isfinite(v); }),
        "Jiang supplies finite log magnitudes for chord voicing");
    // The synthetic A2 and A3 should peak at their own bins, one octave apart.
    for (int bin : {42, 66})
        require(features.at(6, bin) > features.at(6, bin - 2) && features.at(6, bin) > features.at(6, bin + 2),
            "Jiang chroma preserves the expected pitch bins for voicing");
    double previous = 0;
    for (const auto& c : result.chords) {
        require(c.start == previous && c.end > c.start && !c.label.empty() &&
                std::isfinite(c.confidenceMargin), "Jiang seam, labels and margins");
        previous = c.end;
    }
    require(previous == 24., "Jiang stops at the source extent");
    JiangPrediction forced{Matrix{60,100,std::vector<float>(6000)},60*512./22050};
    for (int t = 0; t<60; ++t) {
        auto& p = forced.probabilities;
        p.at(t,1) = p.at(t, t<30 ? 78 : 74) = 1;
        p.at(t,t<30 ? 86 : 87) = p.at(t,t<30 ? 90 : 91) = 1;
        p.at(t,94) = p.at(t,97) = 1;
    }
    const auto decoded = Jiang::decode(forced).chords;
    require(decoded.size()==2 && decoded[0].label=="C/E" && decoded[1].label=="Cmaj9" &&
        decoded[1].start==30*(512./22050), "Jiang separates bass inversions from chord extensions");
    forced.probabilities.values[0] = std::numeric_limits<float>::quiet_NaN();
    requireThrows([&]{ (void)Jiang::decode(forced); }, "reject non-finite Jiang output");
}

void testDemucsLoadBoundary(const std::filesystem::path& models)
{
    using namespace jamtaster::native;
    const auto output = std::filesystem::temp_directory_path() /
        "jam2-demucs-model-load-boundary";
    std::error_code ignored;
    std::filesystem::remove_all(output, ignored);
    requireThrows([&] {
        (void)runDemucsEnsemble(
            syntheticMusic(22050, 0.1), {}, output, 1, 17, {});
    }, "Demucs requires at least one model");
    requireThrows([&] {
        (void)runDemucsEnsemble(
            syntheticMusic(22050, 0.1), {models / "missing.onnx"},
            output, 1, 17, {});
    }, "Demucs converts input then rejects a missing staged graph");
    require(!std::filesystem::exists(output),
        "Demucs model-load failure does not publish partial stem output");
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc != 2) {
            throw std::runtime_error("usage: jam2_jamtaster_model_tests <model-directory>");
        }
        const std::filesystem::path models = argv[1];
        testRawOnnxBoundary(models);
        testProviders(models);
        testBeatThis(models);
        testBasicPitch(models);
        testAdtof(models);
        testJiang(models);
        testDemucsLoadBoundary(models);
        std::cout << "JamTaster model boundary tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "JamTaster model boundary test failed: " << error.what() << '\n';
        return 1;
    }
}
