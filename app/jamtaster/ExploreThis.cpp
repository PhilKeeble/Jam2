#include "ExploreThis.hpp"
#include "Dsp.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace jamtaster::native {
namespace {

// CPJKU final0 groups 10 (period, phase) possibilities within a beat
// and 28 within a bar. Only crossing a beat advances the bar phase.
struct State {
    int previous = 0;
    bool beat = false;
    bool downbeat = false;
};

constexpr auto states = [] {
    std::array<State, 280> table{};
    for (int beats = 1; beats <= 7; ++beats) {
        for (int b = 0; b < beats; ++b) {
            const int bar = beats * (beats-1) / 2;
            for (int subdivisions = 1; subdivisions <= 4; ++subdivisions) {
                const int base = subdivisions * (subdivisions-1) / 2;
                for (int t = 0; t < subdivisions; ++t) {
                    const int previousBeat = t ? b : (b + beats - 1) % beats;
                    const int previousTatum = (t + subdivisions - 1) % subdivisions;
                    table[(bar+b)*10 + base+t] = {
                        (bar+previousBeat)*10 + base+previousTatum, t == 0, t == 0 && b == 0};
                }
            }
        }
    }
    return table;
}();

float logOdds(double probability)
{
    const auto p = std::clamp(probability, 1.e-8, 1.-1.e-8);
    return static_cast<float>(std::log(p / (1.-p)));
}
} // namespace

BeatAnalysis decodeTatums(std::span<const Tatum> tatums, int frames, PulseDecoder decoder,
    const BeatAnalysis* evidence)
{
    if (frames < 0) throw std::invalid_argument("Invalid rhythm frame count");
    BeatAnalysis result;
    result.beatLogits.assign(frames, -1000.f);
    result.downbeatLogits.assign(frames, -1000.f);
    const bool sequence = decoder == PulseDecoder::Sequence;
    std::vector<std::array<std::uint16_t, states.size()>> history(sequence ? tatums.size() : 0);
    std::array<double, states.size()> score{}, next{};
    // With a 0.1 uniform jump probability, the only alternatives at
    // each state are the expected predecessor or the global winner.
    const double penalty = std::log(1. + 9. * states.size());
    int previous = -1, best = 0;
    for (std::size_t i = 0; i < tatums.size(); ++i) {
        const auto& [frame, logits] = tatums[i];
        if (frame <= previous || frame >= frames)
            throw std::invalid_argument("Unordered or out-of-range subdivision");
        previous = frame;
        // Match a local peak rather than a single 20 ms frame. Cap the
        // contribution of either network so a disagreement at one
        // attack cannot shift an entire passage by itself.
        const auto support = [frame, frames](const std::vector<float>& values) {
            if (values.size() != static_cast<std::size_t>(frames))
                throw std::invalid_argument("Rhythm evidence length mismatch");
            const auto first = values.begin()+std::max(0,frame-2);
            const auto last = values.begin()+std::min(frames,frame+3);
            return .65 * std::clamp(*std::max_element(first,last), -1.5f, 4.f);
        };
        const double beatWeight = evidence ? support(evidence->beatLogits) : 0.;
        const double barWeight = evidence ? support(evidence->downbeatLogits) : 0.;
        const auto peak = *std::max_element(logits.begin(), logits.end());
        double total = 0, beat = 0, downbeat = 0;
        for (std::size_t j = 0; j < states.size(); ++j) {
            if (!std::isfinite(logits[j])) throw std::runtime_error("Invalid Explore This state");
            const auto& state = states[j];
            const double weight = std::exp(double(logits[j]) - peak);
            total += weight;
            if (state.beat) beat += weight;
            if (state.downbeat) downbeat += weight;
            if (sequence) {
                const int from = score[state.previous] >= score[best] - penalty ? state.previous : best;
                next[j] = logits[j] + score[from] - (from == state.previous ? 0. : penalty)
                    + (state.beat ? beatWeight : 0.) + (state.downbeat ? barWeight : 0.);
                history[i][j] = static_cast<std::uint16_t>(from);
            }
        }
        result.beatLogits[frame] = logOdds(beat / total);
        result.downbeatLogits[frame] = logOdds(downbeat / total);
        if (sequence) {
            score = next;
            best = static_cast<int>(std::max_element(score.begin(), score.end()) - score.begin());
        } else {
            if (beat * 2 > total) result.beats.push_back(frame / 50.f);
            if (downbeat * 2 > total) result.downbeats.push_back(frame / 50.f);
        }
    }
    if (sequence) {
        for (auto i = tatums.size(); i-- > 0;) {
            const float time = tatums[i].frame / 50.f;
            if (states[best].beat) result.beats.push_back(time);
            if (states[best].downbeat) result.downbeats.push_back(time);
            best = history[i][best];
        }
        std::reverse(result.beats.begin(), result.beats.end());
        std::reverse(result.downbeats.begin(), result.downbeats.end());
    }
    return result;
}

ExploreThis::ExploreThis(const std::filesystem::path& path, int threads, Acceleration* acceleration)
    : model_(path, threads, acceleration, Network::Explore)
{
}

std::vector<Tatum> ExploreThis::predict(const Matrix& spectrogram)
{
    constexpr int window = 1500, bins = 128;
    if (!spectrogram.rows || spectrogram.columns != bins ||
        spectrogram.rows > (std::numeric_limits<int>::max)() - window ||
        spectrogram.values.size() != spectrogram.rows * bins)
        throw std::invalid_argument("Expected a non-empty 128-bin rhythm spectrogram");
    const int frames = static_cast<int>(spectrogram.rows);
    std::vector<Tatum> result;
    std::vector<float> input(window * bins);
    // Each full window has 30 one-second grids. Give peaks near a
    // window edge one second of context on each side of the join.
    constexpr int border = 50;
    for (int start = 0, first = 0; ; ) {
        const auto count = std::min(window, frames - start);
        std::copy_n(spectrogram.values.data() + std::size_t(start) * bins, count*bins, input.data());
        const auto outputs = model_.run(input, {1,window,bins});
        if (outputs.size() != 2 || outputs[0].name != "tatum" || outputs[1].name != "states" ||
            outputs[0].values.size() != window || outputs[1].values.size() != window * states.size())
            throw std::runtime_error("Invalid Explore This outputs");
        const auto next = std::min(start + window - 2 * border, frames - window);
        const int end = next > start ? (next - start + window) / 2 : count;
        for (int i = first; i < end; ++i) {
            if (outputs[0].values[i] == 0.f) continue;
            if (outputs[0].values[i] != 1.f) throw std::runtime_error("Invalid Explore This mask");
            auto& point = result.emplace_back();
            point.frame = start+i;
            std::copy_n(outputs[1].values.data() + i * states.size(), states.size(), point.logits.begin());
        }
        if (next <= start) break;
        first = start + end - next;
        start = next;
    }
    return result;
}

} // namespace jamtaster::native
