#include "ChordMini.hpp"

#include "Dsp.hpp"
#include "OnnxModel.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <stdexcept>

namespace jamtaster::native {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t kSequence = 108;
constexpr std::size_t kStride = 54;
constexpr std::size_t kFeatures = 144;
constexpr std::size_t kClasses = 170;
constexpr float kMean = -2.369753837585449F;
constexpr float kStd = 1.9627078771591187F;
constexpr double kFrameDuration = 2048.0 / 22050.0;

double elapsed(Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

std::string chordLabel(std::size_t index)
{
    if (index == 168) return "X";
    if (index == 169 || index >= kClasses) return "N";
    static constexpr std::array<const char*, 12> roots{
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    static constexpr std::array<const char*, 14> qualities{
        "min", "maj", "dim", "aug", "min6", "maj6", "min7", "minmaj7",
        "maj7", "7", "dim7", "hdim7", "sus2", "sus4"};
    const std::size_t root = index / qualities.size();
    const std::size_t quality = index % qualities.size();
    if (quality == 1) return roots[root];
    return std::string(roots[root]) + ":" + qualities[quality];
}

void gaussianSmooth(std::vector<float>& logits, std::size_t valid)
{
    static const std::array<float, 9> weights = [] {
        std::array<float, 9> values{};
        double sum = 0.0;
        for (int index = 0; index < 9; ++index) {
            const double x = index - 4;
            values[static_cast<std::size_t>(index)] =
                static_cast<float>(std::exp(-0.5 * std::pow(x / 1.5, 2.0)));
            sum += values[static_cast<std::size_t>(index)];
        }
        for (float& value : values) value = static_cast<float>(value / sum);
        return values;
    }();
    std::vector<float> smoothed(logits.size(), 0.0F);
    for (std::size_t frame = 0; frame < valid; ++frame) {
        for (std::size_t chord = 0; chord < kClasses; ++chord) {
            double value = 0.0;
            for (int offset = -4; offset <= 4; ++offset) {
                const auto source = static_cast<std::size_t>(std::clamp<std::int64_t>(
                    static_cast<std::int64_t>(frame) + offset, 0,
                    static_cast<std::int64_t>(valid) - 1));
                value += logits[source * kClasses + chord] *
                    weights[static_cast<std::size_t>(offset + 4)];
            }
            smoothed[frame * kClasses + chord] = static_cast<float>(value);
        }
    }
    logits = std::move(smoothed);
}

} // namespace

class ChordMini::Impl {
public:
    Impl(const std::filesystem::path& path, int threads, Acceleration* acceleration)
        : model(path, threads, acceleration, Network::Chord) {}
    AnalysisModel model;
};

ChordMini::ChordMini(const std::filesystem::path& modelPath, int threads, Acceleration* acceleration)
    : impl_(std::make_unique<Impl>(modelPath, threads, acceleration))
{
}

ChordMini::~ChordMini() = default;

ChordAnalysis ChordMini::analyze(const AudioBuffer& audio, Matrix* features)
{
    ChordAnalysis result;
    if (features) *features = {};
    auto stage = Clock::now();
    auto mono = audio.mono();
    if (std::all_of(mono.begin(), mono.end(), [](float x) { return x == 0; }))
        return result;
    mono = resampleSinc(mono, audio.sampleRate, 22050);
    float peak = 0;
    for (float sample : mono) peak = std::max(peak, std::abs(sample));
    const float logGain = std::log(.5F / std::max(.0625F, peak));
    auto cqt = chordMiniLogCqt(mono);
    result.featureFrames = cqt.rows;
    result.preprocessingSeconds = elapsed(stage);

    const std::size_t paddedFrames = ((cqt.rows + kSequence - 1) / kSequence) * kSequence;
    std::vector<float> accumulated(cqt.rows * kClasses, 0.0F);
    std::vector<unsigned int> counts(cqt.rows, 0);
    stage = Clock::now();
    for (std::size_t start = 0; start + kSequence <= paddedFrames; start += kStride) {
        std::vector<float> input(kSequence * kFeatures, 0.0F);
        const std::size_t valid = std::min(kSequence, cqt.rows > start ? cqt.rows - start : 0);
        if (valid == 0) continue;
        for (std::size_t frame = 0; frame < valid; ++frame) {
            for (std::size_t feature = 0; feature < kFeatures; ++feature) {
                input[frame * kFeatures + feature] =
                    (cqt.at(start + frame, feature) + logGain - kMean) / (kStd + 1.0e-8F);
            }
        }
        // With a partially empty model window a sustained arpeggio can
        // disappear into the padding. Reflect the observed
        // features for context only. Keep every prediction inside the
        // original clip and leave ordinary overlapping windows unchanged.
        for (std::size_t frame = valid; frame < kSequence; ++frame) {
            if (start == 0 && valid >= 6) {
                const auto period = 2 * (valid-1);
                const auto reflected = std::min(frame % period, period - frame % period);
                std::copy_n(input.begin()+reflected*kFeatures, kFeatures, input.begin()+frame*kFeatures);
                continue;
            }
            for (std::size_t feature = 0; feature < kFeatures; ++feature) {
                input[frame * kFeatures + feature] = -kMean / (kStd + 1.0e-8F);
            }
        }
        auto outputs = impl_->model.run(input, {1, 108, 144});
        if (outputs.size() != 1 || outputs.front().values.size() != kSequence * kClasses) {
            throw std::runtime_error("ChordMini output shape changed");
        }
        gaussianSmooth(outputs.front().values, valid);
        for (std::size_t frame = 0; frame < valid; ++frame) {
            const std::size_t destination = start + frame;
            for (std::size_t chord = 0; chord < kClasses; ++chord) {
                accumulated[destination * kClasses + chord] +=
                    outputs.front().values[frame * kClasses + chord];
            }
            ++counts[destination];
        }
    }
    result.inferenceSeconds = elapsed(stage);

    stage = Clock::now();
    std::vector<std::size_t> predictions(cqt.rows, 169);
    for (std::size_t frame = 0; frame < cqt.rows; ++frame) {
        if (counts[frame] == 0) continue;
        std::size_t best = 0;
        for (std::size_t chord = 1; chord < kClasses; ++chord)
            if (accumulated[frame * kClasses + chord] > accumulated[frame * kClasses + best]) best = chord;
        predictions[frame] = best;
    }
    const std::size_t maximumFrames = mono.size() / 2048;
    if (maximumFrames > 0 && maximumFrames < predictions.size()) {
        predictions.resize(maximumFrames);
    }

    // Nine-frame categorical majority filter with edge replication and the
    // current class winning ties, matching the Python analysis path.
    std::vector<std::size_t> filtered = predictions;
    if (predictions.size() >= 9) {
        for (std::size_t frame = 0; frame < predictions.size(); ++frame) {
            std::map<std::size_t, int> votes;
            for (int offset = -4; offset <= 4; ++offset) {
                const auto source = static_cast<std::size_t>(std::clamp<std::int64_t>(
                    static_cast<std::int64_t>(frame) + offset, 0,
                    static_cast<std::int64_t>(predictions.size()) - 1));
                ++votes[predictions[source]];
            }
            int maximum = 0;
            for (const auto& entry : votes) maximum = std::max(maximum, entry.second);
            if (votes[predictions[frame]] == maximum) {
                filtered[frame] = predictions[frame];
            } else {
                filtered[frame] = std::find_if(votes.begin(), votes.end(),
                    [maximum](const auto& entry) { return entry.second == maximum; })->first;
            }
        }
    }

    if (!filtered.empty()) {
        std::size_t start = 0;
        for (std::size_t frame = 1; frame <= filtered.size(); ++frame) {
            if (frame < filtered.size() && filtered[frame] == filtered[start]) continue;
            const double segmentStart = start * kFrameDuration;
            const double segmentEnd = frame * kFrameDuration;
            if (segmentEnd - segmentStart >= 0.25) {
                // Compare against the strongest consistent alternative over
                // the event. Frame winners can differ after temporal voting.
                std::array<double, kClasses> scores{};
                for (std::size_t index = start; index < frame; ++index)
                    for (std::size_t k = 0; k < kClasses; ++k)
                        scores[k] += accumulated[index * kClasses + k] / std::max(1u, counts[index]);
                const auto winner = filtered[start];
                std::size_t other = winner == 0 ? 1 : 0;
                for (std::size_t k = 0; k < kClasses; ++k)
                    if (k != winner && scores[k] > scores[other]) other = k;
                const double margin = scores[winner] - scores[other];
                result.chords.push_back(ChordSegment{segmentStart, segmentEnd,
                    chordLabel(winner), static_cast<float>(margin / (frame - start)), chordLabel(other)});
            }
            start = frame;
        }
    }
    result.postprocessingSeconds = elapsed(stage);
    if (features) *features = std::move(cqt);
    return result;
}

} // namespace jamtaster::native
