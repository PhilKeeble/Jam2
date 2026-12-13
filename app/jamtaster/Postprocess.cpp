#include "Postprocess.hpp"
#include "ChordAnalysis.hpp"
#include "../ChordVocabulary.hpp"
#include "BeatThis.hpp"
#include "Dsp.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <numeric>
#include <set>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <tuple>

namespace jamtaster::native {
namespace {

double median(std::vector<double> values)
{
    if (values.empty()) return 0.0;
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    if (values.size() % 2) return *middle;
    const double upper = *middle;
    return 0.5 * (upper + *std::max_element(values.begin(), middle));
}

int nearestBeat(const std::vector<double>& beats, double value)
{
    return static_cast<int>(std::distance(beats.begin(), std::min_element(
        beats.begin(), beats.end(), [value](double a, double b) {
            return std::abs(a - value) < std::abs(b - value);
        })));
}

const TimedLabel* labelAt(const std::vector<TimedLabel>& labels, double time)
{
    const auto found = std::find_if(labels.begin(), labels.end(), [time](const auto& item) {
        return item.start <= time && time < item.end;
    });
    return found == labels.end() ? nullptr : &*found;
}

int rootPc(const std::string& raw)
{
    static const std::map<std::string, int> roots{{"C",0},{"B#",0},{"C#",1},{"Db",1},
        {"D",2},{"D#",3},{"Eb",3},{"E",4},{"Fb",4},{"F",5},{"E#",5},
        {"F#",6},{"Gb",6},{"G",7},{"G#",8},{"Ab",8},{"A",9},{"A#",10},
        {"Bb",10},{"B",11}};
    const std::string chord = normalizeChord(raw);
    if (chord == "-") return -1;
    const std::string key = chord.substr(0, jam2::harmony::rootLength(chord));
    const auto found = roots.find(key);
    return found == roots.end() ? -1 : found->second;
}

const std::map<std::string, std::vector<int>>& chordTones()
{
    static const auto tones = [] {
        std::map<std::string, std::vector<int>> result;
        for (const auto& q : jam2::harmony::qualities) {
            auto& values = result[std::string(q.suffix)];
            for (int interval : q.semitones) values.push_back(interval % 12);
        }
        return result;
    }();
    return tones;
}

std::array<int, 12> chordIntervals(const std::string& raw)
{
    std::array<int, 12> result{};
    const auto chord = normalizeChord(raw);
    const int root = rootPc(chord);
    if (root < 0) return result;
    const auto offset = jam2::harmony::rootLength(chord);
    const auto quality = chord.substr(0, jam2::harmony::bassSeparator(chord)).substr(offset);
    const auto found = chordTones().find(quality);
    if (found != chordTones().end())
        for (int interval : found->second) result[(root + interval) % 12] = 1;
    return result;
}

double correlation(const std::array<double,12>& values,const std::array<double,12>& profile,int root)
{
    double mean=std::accumulate(values.begin(),values.end(),0.0)/12.0;
    double profileMean=std::accumulate(profile.begin(),profile.end(),0.0)/12.0;
    double dot=0,left=0,right=0;for(int i=0;i<12;++i){const double a=values[i]-mean;const double b=profile[(i-root+12)%12]-profileMean;dot+=a*b;left+=a*a;right+=b*b;}
    return left>0&&right>0?dot/std::sqrt(left*right):0.0;
}

using Features = std::map<std::string, double>;

double featureDistance(const Features& left, const Features& right)
{
    if (left.empty() && right.empty()) return 0.0;
    double dot = 0.0, ln = 0.0, rn = 0.0;
    for (const auto& [key, value] : left) {
        ln += value * value;
        const auto found = right.find(key);
        if (found != right.end()) dot += value * found->second;
    }
    for (const auto& [key, value] : right) rn += value * value;
    if (ln == 0.0 || rn == 0.0) return ln == rn ? 0.0 : 1.0;
    return std::clamp(1.0 - dot / std::sqrt(ln * rn), 0.0, 1.0);
}

Features meanFeatures(const std::vector<Features>& rows, int first, int last)
{
    Features result;
    first = std::max(0, first);
    last = std::min(static_cast<int>(rows.size()), last);
    for (int index = first; index < last; ++index)
        for (const auto& [key, value] : rows[static_cast<std::size_t>(index)]) result[key] += value;
    const double scale = last > first ? 1.0 / (last - first) : 1.0;
    for (auto& [key, value] : result) value *= scale;
    return result;
}

double barRmsDb(const AudioBuffer& audio, double start, double end)
{
    if (audio.sampleRate <= 0 || audio.frames() == 0) return -120.0;
    const auto first = std::min(audio.frames(), static_cast<std::size_t>(std::max(0.0,
        std::round(start * audio.sampleRate))));
    const auto last = std::min(audio.frames(), static_cast<std::size_t>(std::max(0.0,
        std::round(end * audio.sampleRate))));
    if (last <= first) return -120.0;
    double square = 0.0;
    for (auto index = first; index < last; ++index) {
        double sample = 0;
        for (int c = 0; c < audio.channels; ++c)
            sample += audio.samples[index * audio.channels + c];
        sample /= audio.channels;
        square += sample * sample;
    }
    return 20.0 * std::log10(std::max(1.0e-8, std::sqrt(square / (last - first))));
}

} // namespace

void refineCompoundPulse(std::vector<double>& beats, const std::vector<double>& downbeats)
{
    // Only collapse a partial triplet grid when the bar starts and every
    // main pulse are already present. Preserve their actual played times.
    if (downbeats.size() < 5 || beats.empty() || beats.front() != downbeats.front() ||
        beats.back() != downbeats.back()) return;
    const double bar = (downbeats.back() - downbeats.front()) / (downbeats.size() - 1);
    if (bar <= 0) return;
    for (int pulses : {2, 3, 4}) {
        const double pulse = bar / pulses;
        if (pulse < .36 || pulse > 1.1) continue;
        std::vector<double> main;
        std::size_t first = 0;
        int partialBars = 0;
        std::size_t initialCount = 0;
        bool varyingCount = false;
        for (std::size_t i = 1; i < downbeats.size(); ++i) {
            const double start = downbeats[i - 1], end = downbeats[i];
            if (std::abs(end - start - bar) > .08 * bar) return;
            const double unit = (end - start) / (3 * pulses);
            const auto before = main.size();
            const auto begin = first;
            int last = -1;
            while (first < beats.size() && beats[first] < end) {
                const double position = (beats[first] - start) / unit;
                const int slot = static_cast<int>(std::lround(position));
                if (slot <= last || slot >= 3 * pulses || std::abs(position - slot) > .20) break;
                last = slot;
                if (slot % 3 == 0) main.push_back(beats[first]);
                ++first;
            }
            if (first == beats.size() || beats[first] != end || main.size() - before != pulses)
                break;
            const int count = static_cast<int>(first - begin);
            if (count > pulses && count < 3 * pulses) ++partialBars;
            if (i == 1) initialCount = first;
            else varyingCount |= first - begin != initialCount;
        }
        // A consistent subdivision count could be a deliberate fast meter.
        if (varyingCount && first == beats.size() - 1 && main.size() == pulses * (downbeats.size() - 1) &&
            partialBars * 2 >= int(downbeats.size() - 1) && beats.size() >= 2 * main.size()) {
            main.push_back(beats.back());
            beats = std::move(main);
            return;
        }
    }
}

double estimateBpm(const std::vector<double>& beats)
{
    std::vector<double> intervals;
    for (std::size_t index = 1; index < beats.size(); ++index) {
        const double value = beats[index] - beats[index - 1];
        if (value >= 0.2 && value <= 2.0) intervals.push_back(value);
    }
    if (intervals.empty()) throw std::runtime_error("beat tracker returned no regular intervals");
    // The tracker samples at 50 Hz. Taking a median of adjacent spacings
    // quantizes the tempo even on a perfect click. Fit time versus beat index
    // over locally continuous runs, then take the typical fitted period.
    const double period = median(std::move(intervals));
    std::vector<double> slopes;
    std::size_t start = 0;
    for (std::size_t i = 1; i < beats.size(); ++i) {
        const double delta = beats[i] - beats[i - 1];
        if (!std::isfinite(delta) || std::abs(delta - period) > .20 * period) {
            start = i;
            continue;
        }
        const std::size_t span = std::min<std::size_t>(32, i - start);
        if (span < 3) continue;
        const double midpoint = .5 * span;
        double numerator = 0, denominator = 0;
        for (std::size_t j = 0; j <= span; ++j) {
            const double x = j - midpoint;
            numerator += x * (beats[i - span + j] - beats[i - span]);
            denominator += x * x;
        }
        slopes.push_back(numerator / denominator);
    }
    return 60.0 / (slopes.empty() ? period : median(std::move(slopes)));
}

void refinePulseGrid(std::vector<double>& beats, std::vector<double>& downbeats,
    const std::vector<float>& logits)
{
    refineCompoundPulse(beats, downbeats);
    if (beats.size() < 16 || downbeats.size() < 4) return;
    const double period = 60.0 / estimateBpm(beats);
    const auto regular = [period](double gap) { return std::abs(gap / period - 1) < .15; };
    std::size_t steady = 0;
    for (std::size_t i = 1; i < beats.size(); ++i)
        steady += regular(beats[i] - beats[i-1]);
    if (steady < .70 * (beats.size() - 1)) return;

    // Only suppress subdivisions when the bar tracker also starts firing
    // on consecutive pulses. A clean double-time passage can be intentional.
    int crowded = 0;
    for (std::size_t i = 1; i < downbeats.size(); ++i)
        crowded += downbeats[i] - downbeats[i-1] < 1.25 * period;
    const bool subdivisions = crowded >= 3 && inferMeter(beats, downbeats) >= 3 &&
        pulseRegions(beats, downbeats).size() <= 1;
    std::vector<double> pulses{beats.front()};
    for (std::size_t i = 1; i < beats.size(); ++i) {
        const double gap = (beats[i] - pulses.back()) / period;
        if (gap > 1.88 && gap < 2.12 && i + 1 < beats.size() &&
            regular(beats[i+1] - beats[i]) && (i == 1 || regular(beats[i-1] - beats[i-2]))) {
            // Recover the actual sub-threshold peak when present. A gap in
            // the activations can be a break, especially at a phrase end.
            const double middle = (pulses.back() + beats[i]) * .5;
            if (logits.empty()) pulses.push_back(middle);
            else {
                const int frame = static_cast<int>(std::lround(middle * 50));
                if (frame >= 3 && frame + 3 < static_cast<int>(logits.size())) {
                    const auto peak = std::max_element(logits.begin()+frame-2, logits.begin()+frame+3);
                    if (*peak > -3.f && *peak > peak[-1] && *peak > peak[1])
                        pulses.push_back(std::lerp(middle, (peak-logits.begin()) / 50., .5));
                }
            }
        } else if (subdivisions && gap < .75) {
            // Seek an observed main pulse. Never move a played attack.
            const double expected = pulses.back() + period;
            for (std::size_t next = i + 1; next < beats.size() && beats[next] < expected + .15 * period; ++next)
                if (regular(beats[next] - pulses.back()) &&
                    std::abs(beats[next] - expected) < std::abs(beats[i] - expected)) i = next;
        }
        pulses.push_back(beats[i]);
    }
    beats = std::move(pulses);
    if (!subdivisions) return;
    const int meter = inferMeter(beats, downbeats);
    if (meter < 3) return;
    // Require a recurring bar phase across the recording before repairing
    // noisy stretches. Leave coherent changes of meter alone.
    std::vector<int> votes(meter);
    for (double t : downbeats) {
        const int index = nearestBeat(beats, t);
        if (std::abs(beats[index] - t) < .15 * period) ++votes[index % meter];
    }
    const auto best = std::max_element(votes.begin(), votes.end());
    const int phase = static_cast<int>(best - votes.begin());
    const int support = *best;
    votes[phase] = 0;
    if (support < 6 || support * meter < .65 * beats.size() ||
        support < 2 * *std::max_element(votes.begin(), votes.end())) return;
    std::vector<double> bars;
    for (std::size_t i = phase; i < beats.size(); i += meter) {
        if (!bars.empty() && !regular((beats[i] - bars.back()) / meter)) return;
        bars.push_back(beats[i]);
    }
    downbeats = std::move(bars);
}

int inferMeter(const std::vector<double>& beats, const std::vector<double>& downbeats, int fallback)
{
    if (beats.size() < 3 || downbeats.size() < 2) return fallback;
    std::map<int, int> counts;
    int previous = nearestBeat(beats, downbeats.front());
    for (std::size_t index = 1; index < downbeats.size(); ++index) {
        const int current = nearestBeat(beats, downbeats[index]);
        const int spacing = current - previous;
        if (spacing >= 2 && spacing <= 12) ++counts[spacing];
        previous = current;
    }
    if (counts.empty()) return fallback;
    return std::max_element(counts.begin(), counts.end(), [](const auto& a, const auto& b) {
        return a.second < b.second;
    })->first;
}

namespace {
// Compare the fraction of timbre variation explained by each grouping.
// Correct for the number of phase means so more phases do not win by default.
bool supportsOddPulse(std::span<const double> contrast, int meter)
{
    const int n = static_cast<int>(contrast.size());
    const double average = std::accumulate(contrast.begin(), contrast.end(), 0.) / n;
    double variance = 0;
    for (double value : contrast) variance += (value - average) * (value - average);
    if (variance < .04 * n) return false;
    const auto periodicity = [&](int period) {
        double residual = 0;
        for (int phase = 0; phase < period; ++phase) {
            double mean = 0;
            int count = 0;
            for (int i = phase; i < n; i += period) { mean += contrast[i]; ++count; }
            mean /= count;
            for (int i = phase; i < n; i += period)
                residual += (contrast[i] - mean) * (contrast[i] - mean);
        }
        return 1 - residual / variance * (n - 1) / (n - period);
    };
    const double odd = periodicity(meter);
    return odd >= .45 && odd >= .30 + std::max({periodicity(2), periodicity(3), periodicity(4)});
}
} // namespace

void refineBarAccents(const AudioBuffer& audio, const std::vector<double>& beats,
    std::vector<double>& downbeats)
{
    // A run of alternating accents can fool the tracker into restarting
    // every two beats. Require an independently repeating timbre pattern
    // and a clear bass accent before overriding that interpretation.
    if (beats.size() < 31 || audio.sampleRate < 8000 || !audio.frames()) return;
    std::vector<double> contrast, lows;
    const double lowCut = 1 - std::exp(-6.283185307 * 160 / audio.sampleRate);
    const double highCut = 1 - std::exp(-6.283185307 * 3300 / audio.sampleRate);
    for (std::size_t i = 1; i < beats.size(); ++i) {
        const auto frame = [&](double offset) {
            return std::min(audio.frames(), static_cast<std::size_t>(
                std::max(0., (beats[i-1] + offset) * audio.sampleRate)));
        };
        const auto first = frame(-.025), last = frame(.090);
        if (first >= last) return;
        double low = 0, high = 0, low2 = 0, high2 = 0, bottom = 0, top = 0;
        for (auto j = first; j < last; ++j) {
            double sample = 0;
            for (int c = 0; c < audio.channels; ++c) sample += audio.samples[j * audio.channels + c];
            sample /= audio.channels;
            low += lowCut * (sample - low);
            low2 += lowCut * (low - low2);
            high += highCut * (sample - high);
            high2 += highCut * (sample - high - high2);
            bottom += low2 * low2;
            const double treble = sample - high - high2;
            top += treble * treble;
        }
        lows.push_back(std::sqrt(bottom / (last - first)));
        contrast.push_back(std::log((.001 + lows.back()) / (.001 + std::sqrt(top / (last-first)))));
    }
    const int n = static_cast<int>(contrast.size());
    const auto regular = [&](int start, int end) {
        const double step = (beats[end] - beats[start]) / (end - start);
        if (step < .2 || step > 2.) return false;
        for (int i = start; i < end; ++i)
            if (std::abs((beats[i+1] - beats[i]) / step - 1.) > .15) return false;
        return true;
    };
    const bool duple = inferMeter(beats, downbeats) == 2;
    for (int meter : {5, 7}) {
        if (!duple || n < 6 * meter || !regular(0, n) || !supportsOddPulse(contrast, meter)) continue;
        std::vector<double> accents(meter);
        for (int i = 0; i < n / meter * meter; ++i) accents[i % meter] += lows[i];
        const auto strongest = std::max_element(accents.begin(), accents.end());
        if (*strongest < 1.2 * std::accumulate(accents.begin(), accents.end(), 0.) / meter) continue;
        const auto phase = static_cast<std::size_t>(strongest - accents.begin());
        downbeats.clear();
        for (std::size_t j = phase; j < beats.size(); j += meter) downbeats.push_back(beats[j]);
        return;
    }

    // A stable tempo may hide a change of bar length. Look for overlapping
    // six-bar windows with the same bass phase. Replace only downbeats
    // between confirmed boundaries, never the measured pulse times.
    struct Run { int start, end, meter; };
    std::vector<Run> runs;
    for (int meter : {5, 7}) {
        const int length = 6 * meter;
        for (int start = 0; start + length <= n; ++start) {
            const int end = start + length;
            if (!regular(start, end)) continue;
            std::array<double, 7> energy{};
            for (int i = start; i < end; ++i) energy[(i-start)%meter] += lows[i];
            if (energy[0] <= *std::max_element(energy.begin()+1, energy.end()) ||
                std::min(lows[start], lows[end-meter]) < .5*energy[0]/6 ||
                energy[0]*meter < 1.5*std::accumulate(energy.begin(), energy.end(), 0.) ||
                !supportsOddPulse(std::span(contrast).subspan(start,length), meter)) continue;
            if (!runs.empty() && runs.back().meter == meter && start <= runs.back().end &&
                (start-runs.back().start)%meter == 0) runs.back().end = end;
            else runs.push_back({start,end,meter});
        }
    }
    for (auto run : runs) {
        const auto marked = [&](int i) {
            return std::binary_search(downbeats.begin(), downbeats.end(), beats[i]);
        };
        // A window may straddle the change by a bar. Prefer the first
        // and last corroborated bar starts on the established phase.
        if (run.start >= run.meter && !marked(run.start)) run.start += run.meter;
        if (run.end+run.meter <= n && !marked(run.end)) run.end -= run.meter;
        if (run.end-run.start < 7*run.meter ||
            (run.start >= run.meter && !marked(run.start)) ||
            (run.end+run.meter <= n && !marked(run.end))) continue;
        const auto first = std::lower_bound(downbeats.begin(), downbeats.end(), beats[run.start]);
        const auto last = std::upper_bound(first, downbeats.end(), beats[run.end]);
        std::vector<double> bars;
        for (int j = run.start; j <= run.end; j += run.meter) bars.push_back(beats[j]);
        const auto position = downbeats.erase(first, last);
        downbeats.insert(position, bars.begin(), bars.end());
    }
}

namespace {

float attackAt(const std::vector<float>& flux, double t)
{
    const int frame = static_cast<int>(std::lround(t * 50));
    const int lo = std::max(0, frame - 2), hi = std::min(int(flux.size()), frame + 4);
    return lo < hi ? *std::max_element(flux.begin()+lo, flux.begin()+hi) : 0.f;
}

void refineFastPulse(const std::vector<float>& flux, std::vector<double>& beats,
    std::vector<double>& downbeats)
{
    if (beats.size() < 17 || downbeats.size() < 5 || flux.empty()) return;
    const int meter = inferMeter(beats, downbeats);
    if (meter != 2 && meter != 4) return;
    const double period = 60. / estimateBpm(beats);
    if (period < .5 || period > .85 || (meter == 4 && period < .6)) return;
    const auto attack = [&](double t) { return attackAt(flux, t); };
    int typical = 0, run = 0, longest = 0, supported = 0, shortSteps = 0;
    std::array<double,4> strength{};
    std::vector<double> candidate{beats.front()};
    for (std::size_t i = 1; i < beats.size(); ++i) {
        const double start = beats[i-1], length = beats[i] - start;
        const int steps = static_cast<int>(std::lround(2 * length / period));
        if (steps < 1 || steps > 3 || std::abs(length / period - .5 * steps) > .10) return;
        if (steps == 1) ++shortSteps;
        run = steps == 1 ? run + 1 : 0;
        longest = std::max(run, longest);
        if (steps == 2) {
            ++typical;
            for (int j = 0; j < 4; ++j) strength[j] += attack(start + length * j / 4);
            supported += attack(start + .5 * length) > .5 * attack(start);
        }
        for (int j = 1; j < steps; ++j) candidate.push_back(start + j * length / steps);
        candidate.push_back(beats[i]);
    }
    if (typical < 16 || supported < .60 * typical || strength[0] < .03 * typical) return;
    // Require the shorter pulse to be observed in another phrase of
    // duple material. In four, require distinctly stronger intervening
    // attacks than the current pulse and both neighbouring subdivisions.
    if (meter == 2) {
        // A fast passage may already have several pairs of measured
        // short beats spread across the song instead of one continuous run.
        const bool recurring = shortSteps >= 8 && shortSteps * 4 >= int(beats.size()-1) &&
            strength[2] > 1.15 * std::max(strength[1],strength[3]);
        if ((longest < 6 && !recurring) || strength[2] < .8 * strength[0]) return;
    } else if (typical + 1 != beats.size() || strength[2] < 1.25 * strength[0] ||
               strength[2] < 1.10 * std::max(strength[1], strength[3])) return;
    std::array<int,4> votes{};
    for (double t : downbeats) ++votes[nearestBeat(candidate,t) % 4];
    const auto strongest = std::max_element(votes.begin(), votes.end());
    if (*strongest < .80 * downbeats.size() || *strongest * 2 * meter < .80 * (candidate.size()-1))
        return;
    downbeats.clear();
    for (std::size_t i = strongest - votes.begin(); i < candidate.size(); i += 4)
        downbeats.push_back(candidate[i]);
    beats = std::move(candidate);
}

} // namespace

std::vector<PulseRegion> pulseRegions(const std::vector<double>& beats,
    const std::vector<double>& downbeats)
{
    // A region is supported by at least four complete, consecutive bars.
    // Report only observations. Do not infer a written denominator from
    // the pulse rate or apply a source change to the transport.
    std::vector<PulseRegion> regions;
    if (beats.size() < 9 || downbeats.size() < 5) return regions;
    int start = nearestBeat(beats, downbeats.front()), previous = start;
    int meter = 0, count = 0;
    double period = 0;
    const auto finish = [&] {
        if (count < 4 || count * meter < 12) return;
        const double bpm = estimateBpm({beats.begin()+start, beats.begin()+previous+1});
        if (!regions.empty() && regions.back().pulses == meter &&
            std::abs(bpm / regions.back().bpm - 1) < .08) {
            // A short gap in beat evidence can split a steady passage.
            // Use both measurements for its tempo while retaining the start.
            auto& last = regions.back();
            last.bpm = (last.bpm * last.supportingBars + bpm * count) / (last.supportingBars + count);
            last.supportingBars += count;
            return;
        }
        regions.push_back({beats[start], bpm, meter, count});
    };
    for (std::size_t i = 1; i < downbeats.size(); ++i) {
        const int current = nearestBeat(beats, downbeats[i]);
        const int pulses = current - previous;
        const double interval = pulses > 0 ? (beats[current] - beats[previous]) / pulses : 0;
        bool regular = pulses >= 2 && pulses <= 12 && interval >= .2 && interval <= 2;
        for (int j = previous; regular && j < current; ++j) {
            const double gap = beats[j+1] - beats[j];
            regular = gap >= .2 && gap <= 2 && std::abs(gap / interval - 1) < .20;
        }
        // Compare against the average of the established run. A single
        // slow or fast bar must not establish a new region by itself.
        bool transition = false;
        if (regular && pulses == meter && count >= 4 && i+3 < downbeats.size() &&
            std::abs(interval / period - 1) > .05) {
            const int end = nearestBeat(beats, downbeats[i+3]);
            if (end-previous == 4*pulses) {
                const double nextPeriod = (beats[end]-beats[previous]) / (4*pulses);
                transition = std::abs(nextPeriod / period - 1) >= .075 &&
                    std::abs(interval - nextPeriod) < std::abs(interval - period);
            }
        }
        if (!regular || meter != pulses || transition || std::abs(interval / period - 1) > .12) {
            finish();
            start = previous;
            count = 0;
            period = interval;
            meter = regular ? pulses : 0;
        }
        if (regular) {
            ++count;
            period = (beats[current] - beats[start]) / (current - start);
        }
        previous = current;
    }
    finish();
    return regions;
}

namespace {
void removeExtraHalfBars(const std::vector<double>& beats, std::vector<double>& bars)
{
    if (bars.size() < 17 || beats.empty()) return;
    // A few midpoint detections within otherwise uninterrupted four-beat
    // bars can look like a change to duple meter. Require both sides of
    // the passage, every original bar, and no shift in phase or tempo.
    std::vector<double> full{bars.front()};
    int previous = nearestBeat(beats, bars.front());
    int extra = 0;
    for (std::size_t j = 1; j < bars.size(); ++j) {
        int current = nearestBeat(beats, bars[j]);
        if (current - previous == 2) {
            if (j <= 2 || j+3 >= bars.size() || ++extra > 4) return;
            current = nearestBeat(beats, bars[++j]);
        } else extra = 0;
        if (current - previous != 4) return;
        full.push_back(bars[j]);
        previous = current;
    }
    if (full.size() == bars.size() || full.size() < .90*bars.size()) return;
    const double bar = (full.back() - full.front()) / (full.size()-1);
    for (std::size_t i = 1; i < full.size(); ++i)
        if (std::abs((full[i]-full[i-1])/bar - 1.) > .10) return;
    bars = std::move(full);
}

void removeIsolatedSubdivisions(std::vector<double>& beats, std::vector<double>& bars)
{
    // Some duplicate subdivisions are also labelled as downbeats. Drop
    // the second label only when it would split one regularly spaced bar
    // and the adjacent bars agree on pulse count and duration.
    if (bars.size() >= 6 && !beats.empty()) {
        for (int i = static_cast<int>(bars.size()) - 3; i >= 2; --i) {
            const int prior = nearestBeat(beats, bars[i-1]);
            const int current = nearestBeat(beats, bars[i]);
            const int next = nearestBeat(beats, bars[i+1]);
            const int width = prior - nearestBeat(beats, bars[i-2]);
            if (width < 2 || width > 12 || current != prior+1 || next-current != width ||
                nearestBeat(beats, bars[i+2])-next != width) continue;
            const double length = bars[i+1]-bars[i-1];
            if (length <= 0 || (bars[i]-bars[i-1])*width > .55*length ||
                std::abs((bars[i-1]-bars[i-2])/length-1) > .06 ||
                std::abs((bars[i+2]-bars[i+1])/length-1) > .06) continue;
            bool stable = true;
            for (int k = 1; k < width; ++k)
                if (std::abs((beats[current+k]-bars[i-1])*width/length-k) > .12) stable = false;
            if (!stable) continue;
            bars.erase(bars.begin()+i);
            beats.erase(beats.begin()+current);
        }
    }
    // An isolated extra onset inside a stable bar should not disable all
    // subsequent bar anchors. Require every main pulse to be present, and
    // the same duration and pulse count in two bars on either side.
    if (beats.empty() || bars.size() < 6) return;
    std::vector<int> positions;
    for (double t : bars) positions.push_back(nearestBeat(beats, t));
    for (int i = static_cast<int>(bars.size()) - 4; i >= 2; --i) {
        const int meter = positions[i] - positions[i-1];
        if (meter < 2 || meter > 12 || positions[i+1] - positions[i] != meter+1) continue;
        const double length = bars[i+1] - bars[i];
        if (length <= 0) continue;
        bool stable = true;
        for (int j : {i-2, i-1, i+1, i+2})
            if (positions[j+1]-positions[j] != meter ||
                std::abs((bars[j+1]-bars[j])/length - 1) > .06) stable = false;
        if (!stable) continue;
        int extra = -1, slot = 1;
        for (int k = positions[i]+1; k < positions[i+1]; ++k) {
            const double phase = (beats[k] - bars[i])*meter/length;
            if (std::abs(phase - slot) < .12 && slot < meter) ++slot;
            else if (std::abs(phase - std::round(phase)) > .2) extra = k;
        }
        if (slot == meter && extra >= 0) beats.erase(beats.begin()+extra);
    }
}

// If the tracker fires far more often than its own measured tempo,
// check for one sustained grid across the whole excerpt. Discard a
// hypothesis when coherent local changes or a gap contradict it.
bool recoverCrowdedPulses(const AudioBuffer& source, std::vector<double>& beats,
    std::vector<double>& bars)
{
    if (beats.size() < 33 || bars.size() < 8 || pulseRegions(beats,bars).size() > 1) return false;
    const double span = beats.back()-beats.front();
    const double period = 60./estimateBpm(beats);
    const int n = static_cast<int>(std::round(span/period));
    if (n < 32 || beats.size() < 1.06*n || beats.size() > 1.6*n) return false;
    const double step = span/n;
    if (std::abs(step/period-1) > .01) return false;
    const auto phase = [&](double t){ return (t-beats.front())/step; };
    int aligned = 0, run = 0;
    std::vector<double> pulse;
    for (int i = 0; i <= n; ++i) {
        const double t = beats.front() + i*step;
        const double closest = beats[nearestBeat(beats,t)];
        if (std::abs(closest-t) < .18*step) { ++aligned; run = 0; }
        else if (++run > 3) return false;
        pulse.push_back(std::abs(closest-t) < .22*step ? std::lerp(t,closest,.25) : t);
    }
    if (aligned < .75*(n+1)) return false;

    std::vector<int> marks;
    for (double t : bars) {
        const int i = static_cast<int>(std::round(phase(t)));
        if (i >= 0 && i <= n && std::abs(phase(t)-i) < .18 &&
            (marks.empty() || marks.back() != i)) marks.push_back(i);
    }
    if (marks.size() < 8) return false;
    const int even = static_cast<int>(std::count_if(marks.begin(),marks.end(),[](int i){return i%2 == 0;}));
    if (aligned > .9*n && step <= .75 && std::max(even, int(marks.size())-even) > .95*marks.size() &&
        marks.size() > .32*n) {
        // Frequent "downbeats" can be the slower pulse. Require independent
        // repeating spectral contrast and a strong low-frequency bar accent.
        std::vector<double> slow, odd;
        for (int i = 2*even >= int(marks.size()) ? 0 : 1; i <= n; i+=2)
            slow.push_back(pulse[i]);
        for (std::size_t i = 0; i < slow.size(); i+=2) odd.push_back(slow[i]);
        refineBarAccents(source, slow, odd);
        const int meter = inferMeter(slow, odd);
        if (meter != 5 && meter != 7) return false;
        beats = std::move(slow);
        bars = std::move(odd);
        return true;
    }
    const int meter = inferMeter(beats,bars);
    if (meter < 3 || meter > 7 || n < 8*meter) return false;
    std::array<int,7> votes{};
    for (int i : marks) ++votes[i%meter];
    const int best = static_cast<int>(std::max_element(votes.begin(),votes.end())-votes.begin());
    if (votes[best] < .65*marks.size() || votes[best]*meter < .80*n) return false;
    beats = std::move(pulse);
    bars.clear();
    for (int i=best; i<=n; i+=meter) bars.push_back(beats[i]);
    return true;
}

// Half-time playing need not halve the clock. Only bridge an enclosed
// passage when both outer grids agree in phase, every existing beat
// still fits and the missing attacks stand out from their surroundings.
bool restoreEnclosedPulse(Analysis& result, const std::vector<float>& flux)
{
    const auto& regions = result.pulseRegions;
    auto& beats = result.beats;
    auto& bars = result.downbeats;
    bool changed = false;
    for (std::size_t i = 1; i+1 < regions.size() && !flux.empty(); ++i) {
        const auto& left = regions[i-1];
        const auto& middle = regions[i];
        const auto& right = regions[i+1];
        if (left.pulses != right.pulses || left.pulses != middle.pulses ||
            left.supportingBars < 8 || right.supportingBars < 8 ||
            std::abs(left.bpm / right.bpm - 1) > .02 ||
            std::abs(2*middle.bpm / left.bpm - 1) > .02) continue;
        const double span = right.start - left.start;
        const int count = static_cast<int>(std::round(span * left.bpm / 60.));
        if (count <= 0 || count%left.pulses || std::abs(span*left.bpm/60.-count) > .2) continue;
        const double step = span/count;
        const int first = nearestBeat(beats,left.start);
        const int last = nearestBeat(beats,right.start);
        std::vector<double> grid{beats[first]};
        int missing = 0, supported = 0;
        double on = 0, off = 0;
        for (int j = first+1; j <= last; ++j) {
            const double phase = (beats[j]-left.start)/step;
            if (std::abs(phase-grid.size()-1) < .1) {
                const double t = .5*(beats[j]+beats[j-1]);
                const double attack = attackAt(flux,t);
                const double background = .5*(attackAt(flux,t-.25*step)+attackAt(flux,t+.25*step));
                if (attack < .05) break;
                ++missing;
                supported += attack > background;
                on += attack;
                off += background;
                grid.push_back(t);
            }
            if (std::abs(phase-grid.size()) >= .1) break;
            grid.push_back(beats[j]);
        }
        if (grid.size() != std::size_t(count+1) || missing < 8 ||
            3*supported < 2*missing || on < 1.5*off) continue;
        const auto where = beats.erase(beats.begin()+first,beats.begin()+last);
        beats.insert(where,grid.begin(),grid.end()-1);
        std::vector<double> starts;
        for (int k = 0; k < count; k += left.pulses) starts.push_back(grid[k]);
        const auto bar = bars.erase(std::lower_bound(bars.begin(),bars.end(),left.start),
            std::lower_bound(bars.begin(),bars.end(),right.start));
        bars.insert(bar,starts.begin(),starts.end());
        changed = true;
    }
    return changed;
}

// The first few bars of a new tempo can inherit the previous tempo in the
// model context. Bridge only a disordered span between two stable passages,
// when the new pulse independently aligns with strong attacks throughout.
bool bridgePulseChange(Analysis& result, const std::vector<float>& flux)
{
    if (flux.empty()) return false;
    auto& beats = result.beats;
    auto& bars = result.downbeats;
    const auto attack = [&](double t) { return attackAt(flux, t); };
    bool changed = false;
    for (std::size_t i = 1; i < result.pulseRegions.size(); ++i) {
        const auto& r = result.pulseRegions[i];
        const auto& old = result.pulseRegions[i-1];
        if (std::abs(old.bpm/r.bpm - 1) < .12) continue;
        const double pulse = 60. / r.bpm;
        const double oldBar = old.pulses * 60. / old.bpm;
        for (std::size_t j = 4; j < bars.size() && bars[j] < r.start; ++j) {
            const double start = bars[j];
            const double span = r.start - start;
            if (bars[j-4] < old.start || span > 12.1 * r.pulses * pulse) continue;
            const int count = static_cast<int>(std::lround(span/pulse));
            if (count < 2*r.pulses || count%r.pulses || std::abs(span/pulse-count) > .12) continue;
            bool stable = true;
            for (auto k = j - 4; k < j; ++k)
                if (std::abs((bars[k+1]-bars[k])/oldBar-1) > .07) stable = false;
            if (!stable) continue;
            const double step = span / count;
            int disordered = 0, supported = 0, accented = 0;
            double strong = 0, weak = 0, even = 0, odd = 0;
            for (int k = 0; k < count; ++k) {
                const double t = start + k*step;
                if (std::abs(beats[nearestBeat(beats,t)]-t) > .10 * step) ++disordered;
                const double on = attack(t);
                const double off = (attack(t+.25*step)+attack(t+.5*step)+attack(t+.75*step))/3.;
                strong += on;
                weak += off;
                if (k%2) odd += on;
                else {
                    even += on;
                    accented += on > 1.5 * off && on > .1;
                }
                supported += on > 1.3 * off && on > .05;
            }
            if (disordered < .25*count) continue;
            if (supported < .75*count || strong < 2*weak) {
                // In syncopated duple grooves the weaker pulse may have
                // no attack. Demand a sustained alternate accent and a
                // clear advantage over continuing the previous tempo.
                if (count < 16 || r.pulses%2 || accented < .4*count ||
                    even < 2*odd || strong < 1.5*weak) continue;
                double prior = 0;
                int samples = 0;
                for (double t = start; t < r.start-.1*pulse; t += 60./old.bpm) {
                    prior += attack(t);
                    ++samples;
                }
                if (strong*samples < 1.5*prior*count) continue;
            }
            for (auto* sequence : {&beats, &bars}) {
                std::vector<double> replacement;
                for (int k = 1; k < count; ++k)
                    if (sequence == &beats || k%r.pulses == 0) replacement.push_back(start + k*step);
                const auto first = std::upper_bound(sequence->begin(), sequence->end(), start);
                const auto last = std::lower_bound(first, sequence->end(), r.start);
                const auto where = sequence->erase(first,last);
                sequence->insert(where,replacement.begin(),replacement.end());
            }
            changed = true;
            break;
        }
    }
    return changed;
}
} // namespace

// A repeating timbre can reveal a missing bar length even when both
// downbeat detectors prefer four. Examine sustained, nearly metronomic
// passages between measured downbeats. The changes here are timing
// evidence only. They do not request section cuts.
namespace
{
using Bands = std::array<double, 8>;

double phaseContrast(const std::vector<Bands>& values, int period)
{
    const int n = static_cast<int>(values.size());
    if (n <= period) return 0;
    Bands mean {};
    for (const auto& v : values)
        for (std::size_t i = 0; i < v.size(); ++i)
            mean[i] += v[i] / n;
    double variance = 0, grouped = 0;
    for (int phase = 0; phase < period; ++phase) {
        Bands sums {};
        int count = 0;
        for (int j = phase; j < n; j += period) {
            ++count;
            for (std::size_t i = 0; i < sums.size(); ++i) {
                const double d = values[j][i] - mean[i];
                variance += d * d;
                sums[i] += d;
            }
        }
        for (double d : sums)
            grouped += d * d / count;
    }
    if (variance < .05 * n) return 0;
    return 1 - (1 - grouped / variance) * (n - 1) / (n - period);
}

struct Passage {
    int first, last, count, pulses;
    double strength;
};

int closestPulse(const std::vector<double>& values, double t)
{
    auto it = std::lower_bound(values.begin(), values.end(), t);
    if (it != values.begin() && (it == values.end() || t - it[-1] < *it - t)) --it;
    return static_cast<int>(it - values.begin());
}
} // namespace

bool recoverMeterPassages(const Matrix& mel, const std::vector<float>& flux, Analysis& base, const Analysis* other)
{
    if (mel.columns != 128 || mel.rows < 1000 || flux.size() != mel.rows || base.beats.size() < 32
        || base.downbeats.size() < 6)
        return false;
    if (mel.values.size() != mel.rows * mel.columns) return false;
    // A repeating subdivision alone cannot overturn an uninterrupted grid.
    if (base.pulseRegions.size() == 1
        && base.pulseRegions.front().supportingBars + 1 == int(base.downbeats.size()))
        return false;
    // Do not extend an already well-supported change into its neighbours.
    if (base.pulseRegions.size() > 1 || (!base.pulseRegions.empty() && base.pulseRegions.front().pulses % 2)) {
        int observed = 0;
        for (const auto& r : base.pulseRegions)
            observed += r.pulses * r.supportingBars;
        if (observed >= .85 * base.beats.size()) return false;
    }
    const int frames = static_cast<int>(mel.rows);
    std::vector<Bands> prefix(frames + 1);
    for (int i = 0; i < frames; ++i) {
        auto& s = prefix[i + 1];
        s = prefix[i];
        for (int j = 0; j < 128; ++j)
            s[j / 16] += mel.at(i, j) / 16.;
    }
    const auto features = [&](double t) {
        const int frame = std::clamp(int(std::lround(t * 50)), 0, frames);
        const int a = std::max(0, frame - 1), b = std::min(frames, frame + 5);
        Bands result {};
        for (int j = 0; j < 8; ++j)
            result[j] = (prefix[b][j] - prefix[a][j]) / (b - a);
        return result;
    };
    // Compare one, two and four seconds around each bar start.
    const auto distance = [&](double t) {
        const int i = int(std::lround(t * 50));
        if (i < 200 || i + 200 >= frames) return 0.;
        double product = 1;
        for (int w : { 50, 100, 200 }) {
            double sum = 0;
            for (int j = 0; j < 8; ++j) {
                const double d = (prefix[i + w][j] + prefix[i - w][j] - 2 * prefix[i][j]) / w;
                sum += d * d;
            }
            product *= sum;
        }
        return std::pow(product, 1. / 6);
    };
    const auto novelty = [&](double t) { return std::max({ distance(t - .5), distance(t), distance(t + .5) }); };
    const auto& beats = base.beats;
    std::vector<double> contrast;
    for (double t : base.downbeats)
        contrast.push_back(novelty(t));
    const double typical = median(contrast);
    std::vector<int> anchors;
    for (std::size_t j = 0; j < contrast.size(); ++j) {
        const int index = closestPulse(beats, base.downbeats[j]);
        if (index < 16 || index + 16 >= int(beats.size()) || contrast[j] < std::max(.85, 1.25 * typical)) continue;
        if (!anchors.empty() && beats[index] - beats[anchors.back()] < 1.) {
            if (contrast[j] > novelty(beats[anchors.back()])) anchors.back() = index;
        } else
            anchors.push_back(index);
    }
    Passage best {};
    for (int first : anchors) {
        const double start = beats[first];
        for (auto pos = std::upper_bound(anchors.begin(), anchors.end(), first); pos != anchors.end(); ++pos) {
            const int last = *pos;
            const double duration = beats[last] - start;
            if (duration > 120.) break;
            if (duration < 12.) continue;
            std::set<int> counts { last - first };
            auto addCounts = [&](const Analysis& grid) {
                const auto& regions = grid.pulseRegions;
                auto it = std::lower_bound(regions.begin(), regions.end(), start,
                    [](const PulseRegion& r, double t) { return r.start < t; });
                if (it != regions.begin()) --it;
                for (; it != regions.end() && it->start < beats[last]; ++it) {
                    const auto& region = *it;
                    if (region.bpm <= 0
                        || region.start + 60. * region.supportingBars * region.pulses / region.bpm <= start)
                        continue;
                    const double n = duration * region.bpm / 60.;
                    if (std::abs(n - std::round(n)) < .45) counts.insert(int(std::round(n)));
                }
            };
            // The detector may drop a few pulses near a change. Allow
            // a second count from the median spacing in the passage.
            std::vector<double> gaps;
            for (int j = first; j < last; ++j)
                gaps.push_back(beats[j + 1] - beats[j]);
            const double gap = median(gaps);
            if (gap > .2) counts.insert(int(std::round(duration / gap)));
            addCounts(base);
            if (other && !other->beats.empty()) {
                addCounts(*other);
                counts.insert(closestPulse(other->beats, beats[last]) - closestPulse(other->beats, start));
            }
            for (int n : counts) {
                const double step = duration / std::max(1, n);
                if (n < 24 || step < .24 || step > 1.3 || (n % 3 && n % 5 && n % 7)) continue;
                std::vector<Bands> accents;
                int covered = 0, missing = 0, run = 0, longest = 0;
                double on = 0, off = 0, head = 0, tail = 0;
                for (int k = 0; k < n; ++k) {
                    const double t = start + k * step;
                    const auto agrees = [&](const std::vector<double>& pulses) {
                        return !pulses.empty()
                            && std::abs(pulses[closestPulse(pulses, t)] - t) < std::min(.07, .16 * step);
                    };
                    const double attack = attackAt(flux, t);
                    if (agrees(beats) || (other && agrees(other->beats))) {
                        ++covered;
                        run = 0;
                    } else {
                        longest = std::max(longest, ++run);
                        if (attack < .05) ++missing;
                    }
                    on += attack;
                    const double between = attackAt(flux, t + .5 * step);
                    off += between;
                    if (k < 8) head += attack - 1.4 * between;
                    if (n - k <= 8) tail += attack - 1.4 * between;
                    accents.push_back(features(t));
                }
                if (covered < .7 * n || longest > 4 || missing > .05 * n || on < 1.2 * off || on < .08 * n)
                    continue;
                std::array<double, 8> periodicity {};
                for (int p : { 2, 3, 4, 5, 7 })
                    periodicity[p] = phaseContrast(accents, p);
                for (int p : { 3, 5, 7 }) {
                    if (n % p || n < 8 * p) continue;
                    double competitor = 0.;
                    for (int q : { 2, 3, 4, 5, 7 })
                        if (q != p) competitor = std::max(competitor, periodicity[q]);
                    const auto supports = [&](const Analysis& a) {
                        const auto& regions = a.pulseRegions;
                        auto it = std::lower_bound(regions.begin(), regions.end(), start - .07,
                            [](const PulseRegion& r, double t) { return r.start < t; });
                        for (; it != regions.end() && it->start < start + .5 * duration; ++it) {
                            if (it->pulses == p && it->supportingBars >= 7
                                && std::abs(it->bpm * step / 60. - 1) < .02)
                                return true;
                        }
                        return false;
                    };
                    const bool confirmed = supports(base) || (other && supports(*other));
                    // At unchanged speed, repeating accents can be subdivisions
                    // of the original bar. Require independent meter support
                    // before overturning a mostly regular reading.
                    if (!confirmed && base.pulseRegions.size() == 1) {
                        const auto& prior = base.pulseRegions.front();
                        if (prior.pulses * prior.supportingBars >= .68 * beats.size()
                            && std::abs(prior.bpm * step / 60. - 1) < .02)
                            continue;
                    }
                    if ((periodicity[p] < .23 || periodicity[p] < competitor + .15)
                        && !(confirmed && on > 2 * off && head > 0 && tail > 0))
                        continue;
                    int right = 0;
                    for (int k = 0; k < n; k += p) {
                        const double t = start + k * step;
                        right += std::abs(base.downbeats[closestPulse(base.downbeats, t)] - t) < .07;
                    }
                    if (right * p >= .9 * n && n == last - first) continue;
                    const double strength
                        = duration * (1 + periodicity[p]) * std::sqrt(novelty(start) * novelty(beats[last]));
                    if (strength > best.strength) best = { first, last, n, p, strength };
                }
            }
        }
    }
    if (best.count == 0) return false;
    const double start = beats[best.first], end = beats[best.last];
    const double step = (end - start) / best.count;
    std::vector<double> pulse, bars;
    for (int k = 0; k < best.count; ++k) {
        const double t = start + k * step;
        const double old = beats[closestPulse(beats, t)];
        const double chosen = std::abs(t - old) < .10 * step ? old : t;
        pulse.push_back(chosen);
        if (k % best.pulses == 0) bars.push_back(chosen);
    }
    auto it = base.beats.erase(base.beats.begin() + best.first, base.beats.begin() + best.last);
    base.beats.insert(it, pulse.begin(), pulse.end());
    auto& down = base.downbeats;
    auto at = down.erase(
        std::lower_bound(down.begin(), down.end(), start), std::lower_bound(down.begin(), down.end(), end));
    down.insert(at, bars.begin(), bars.end());
    base.pulseRegions = pulseRegions(base.beats, down);
    if (bridgePulseChange(base, flux)) base.pulseRegions = pulseRegions(base.beats, down);
    base.detectedBpm = estimateBpm(base.beats);
    base.beatsPerBar = inferMeter(base.beats, down);
    return true;
}

// Skip a second session when the primary grid is already well supported.
// An apparently slow, regular pulse is worth checking only if attacks
// between beats are even stronger than the existing ones.
bool needsSecondGrid(const Analysis& base, const std::vector<float>& flux)
{
    if (base.beats.size() < 14 || base.detectedBpm <= 0) return false;
    const double span = base.beats.back() - base.beats.front();
    if (span <= 0) return false;
    double established = 0;
    for (const auto& r : base.pulseRegions)
        if (r.bpm > 0) established += r.supportingBars * r.pulses * 60. / r.bpm;
    if (established < .68 * span) return true;
    // Give the primary model the same six-bar protection as the
    // competing grid. Strong subdivisions alone cannot double that tempo.
    if (base.beatsPerBar != 4 || base.detectedBpm > 122 || base.pulseRegions.size() != 1
        || base.pulseRegions.front().supportingBars >= 6)
        return false;
    double existing = 0, added = 0;
    for (std::size_t i = 1; i < base.beats.size(); ++i) {
        existing += attackAt(flux, base.beats[i - 1]);
        added += attackAt(flux, .5 * (base.beats[i] + base.beats[i - 1]));
    }
    return added > existing && added > .04 * (base.beats.size() - 1);
}

// Require the denser grid to explain the measured pulses and have
// independent attack support between them. A double-time hi-hat by
// itself is weak evidence of a tempo error.
bool preferExploreGrid(const Analysis& base, const Analysis& alternate, const std::vector<float>& flux)
{
    if (alternate.pulseRegions.size() != 1 || base.beats.size() < 14 || alternate.beats.empty()
        || base.detectedBpm <= 0 || alternate.detectedBpm <= 0)
        return false;
    const auto& region = alternate.pulseRegions.front();
    const double span = base.beats.back() - base.beats.front();
    const auto length
        = [](const PulseRegion& r) { return r.bpm > 0 ? r.supportingBars * r.pulses * 60. / r.bpm : 0.; };
    if (span <= 0 || region.supportingBars < 6 || region.pulses < 2 || region.bpm <= 0) return false;
    // Keep the first observed bar when it coincides with the start of the
    // recording. The alternative can miss a whole bar but must agree on
    // its phase. A pickup without a bar label has no such constraint.
    if (!base.downbeats.empty() && base.downbeats.front() <= .07) {
        const double offset = (region.start - base.downbeats.front()) * region.bpm / 60.;
        if (std::abs(std::remainder(offset, double(region.pulses))) > .25) return false;
    }
    // Subdividing four into two creates equally regular bars, so
    // regularity alone cannot justify introducing those extra starts.
    if (region.pulses == 2 && base.beatsPerBar == 4) return false;
    const double ratio = alternate.detectedBpm / base.detectedBpm;
    const bool twice = std::abs(ratio - 2) <= .04;
    // If the primary detector cannot sustain even four bars, require a
    // long stable alternative and several shared bar anchors. A regular
    // sequence on a different phase must not win through regularity alone.
    if (base.pulseRegions.empty() && region.pulses == 4 && !alternate.downbeats.empty()) {
        int shared = 0;
        for (double t : base.downbeats)
            shared += std::abs(alternate.downbeats[closestPulse(alternate.downbeats, t)] - t) < .07;
        if (shared >= 4 && length(region) >= .72 * span && (base.beatsPerBar == 2 || !twice)
            && shared >= .35 * alternate.downbeats.size())
            return true;
    }
    if (length(region) < .73 * span) return false;
    if (!twice && std::abs(ratio - 1) > .02) return false;
    const double period = 60. / alternate.detectedBpm;
    const auto aligned = [&](double t) {
        return std::abs(alternate.beats[closestPulse(alternate.beats, t)] - t) < std::min(.07, .2 * period);
    };
    if (std::count_if(base.beats.begin(), base.beats.end(), aligned) < .86 * base.beats.size()) return false;
    if (!twice) {
        // Prefer an uninterrupted reading over intermittent bar starts.
        // Preserve coherent meter and tempo changes, including odd meters.
        double established = 0;
        for (const auto& prior : base.pulseRegions) {
            established += length(prior);
            if ((prior.pulses % 2 && prior.pulses != region.pulses) || std::abs(prior.bpm / region.bpm - 1) > .04)
                return false;
        }
        return established < .68 * span && length(region) > established + .18 * span;
    }
    if (base.beatsPerBar != 4 || region.pulses != 4 || flux.empty() || base.pulseRegions.size() > 1
        || alternate.detectedBpm > 240)
        return false;
    double existing = 0, added = 0, between = 0;
    int supported = 0;
    for (std::size_t j = 1; j < base.beats.size(); ++j) {
        const double start = base.beats[j - 1], end = base.beats[j];
        const double mid = .5 * (start + end);
        if (!aligned(mid) || std::abs((end - start) / period - 2) > .25) continue;
        existing += attackAt(flux, start);
        added += attackAt(flux, mid);
        between += .5 * (attackAt(flux, .5 * (start + mid)) + attackAt(flux, .5 * (mid + end)));
        ++supported;
    }
    return supported >= .8 * (base.beats.size() - 1) && added > existing && added > 1.12 * between
        && added > .04 * supported;
}

void trackPulse(const AudioBuffer& source, const BeatAnalysis& raw, Analysis& result)
{
    result.beats.assign(raw.beats.begin(), raw.beats.end());
    result.downbeats.assign(raw.downbeats.begin(), raw.downbeats.end());
    refinePulseGrid(result.beats, result.downbeats, raw.beatLogits);
    if (!recoverCrowdedPulses(source, result.beats, result.downbeats)) {
        refineBarAccents(source, result.beats, result.downbeats);
        refineFastPulse(raw.onsetStrength, result.beats, result.downbeats);
    }
    removeIsolatedSubdivisions(result.beats, result.downbeats);
    removeExtraHalfBars(result.beats, result.downbeats);
    result.pulseRegions = pulseRegions(result.beats, result.downbeats);
    if (restoreEnclosedPulse(result, raw.onsetStrength))
        result.pulseRegions = pulseRegions(result.beats, result.downbeats);
    if (bridgePulseChange(result, raw.onsetStrength))
        result.pulseRegions = pulseRegions(result.beats, result.downbeats);
    result.detectedBpm = estimateBpm(result.beats);
    result.beatsPerBar = inferMeter(result.beats, result.downbeats);
}

std::vector<TimedLabel> chordLabels(const ChordAnalysis& analysis)
{
    std::vector<TimedLabel> result;
    for (const auto& chord : analysis.chords)
        result.push_back({chord.start, chord.end, chord.label, chord.confidenceMargin, chord.alternative});
    return result;
}

namespace {

bool weakTail(const TimedLabel& held, const TimedLabel& tail)
{
    const double length = tail.end - tail.start;
    return length > 0 && length <= 2 && held.end - held.start >= length * .5 &&
           std::abs(held.end - tail.start) <= .05 && tail.confidence < 1.25 &&
           held.confidence >= tail.confidence + .4 && rootPc(held.label) >= 0 && rootPc(tail.label) >= 0 &&
           rootPc(held.label) != rootPc(tail.label);
}

// Require the same flanking harmony and a similar total duration. A
// recurring short chord or a strong independent attack wins over a vote.
bool repeatedHold(const std::vector<TimedLabel>& chords, size_t i)
{
    if (i < 2 || i + 1 >= chords.size()) return false;
    const auto& held = chords[i - 1];
    const auto& tail = chords[i];
    const auto& next = chords[i + 1];
    const double length = tail.end - held.start;
    if (chords[i - 2].label != next.label || rootPc(next.label) < 0 ||
        (tail.end - tail.start) > 2. * length / 3. || held.confidence < 1.5)
        return false;
    const auto a = chordIntervals(held.label), b = chordIntervals(tail.label);
    if (std::inner_product(a.begin(), a.end(), b.begin(), 0) < 2) return false;
    int clean = 0, interrupted = 0;
    for (size_t j = 1; j + 1 < chords.size(); ++j) {
        const auto& other = chords[j];
        if (other.label != held.label || chords[j - 1].label != next.label) continue;
        if (chords[j + 1].label == tail.label && j + 2 < chords.size() && chords[j + 2].label == next.label)
            ++interrupted;
        if (chords[j + 1].label == next.label && other.confidence >= 1. &&
            std::abs((other.end - other.start) / length - 1.) <= .18)
            ++clean;
    }
    const bool longerThanHold = tail.end - tail.start > held.end - held.start;
    return clean >= 2 && clean > interrupted &&
           (!longerThanHold || (clean >= 4 && held.confidence >= 2 * tail.confidence));
}

} // namespace

// Only reconsider a triad if the original is unanimous following the
// same two chords, and two of those occurrences agree across mixes.
int reconcileRepeatedTriads(std::vector<TimedLabel>& chords, const std::vector<TimedLabel>& original)
{
    if (original.empty()) return 0;
    std::vector<std::pair<size_t, std::string>> edits;
    for (size_t i = 2; i < chords.size(); ++i) {
        const auto& c = chords[i];
        const auto* mix = labelAt(original, (c.start + c.end) / 2);
        if (!mix || c.confidence >= 2 || std::abs(mix->start - c.start) > .16 ||
            std::abs(mix->end - c.end) > .16 || rootPc(c.label) < 0)
            continue;
        const auto root = c.label.substr(0, jam2::harmony::rootLength(c.label));
        if (!((c.label == root && mix->label == root + "m") || (c.label == root + "m" && mix->label == root)))
            continue;
        const auto& first = chords[i - 2].label;
        const auto& second = chords[i - 1].label;
        if (rootPc(first) < 0 || rootPc(second) < 0 || first == second) continue;
        int clean = 0, matches = 0;
        for (size_t j = 2; j < original.size(); ++j) {
            const auto& ref = original[j];
            if (original[j - 2].label != first || original[j - 1].label != second ||
                rootPc(ref.label) != rootPc(c.label))
                continue;
            if (ref.label != mix->label) {
                clean = 0;
                break;
            }
            ++matches;
            const auto* stem = labelAt(chords, (ref.start + ref.end) / 2);
            if (stem && stem->label == ref.label && ref.confidence >= .8 &&
                std::abs(stem->start - ref.start) < .16)
                ++clean;
        }
        if (clean >= 2 && matches >= 3) edits.emplace_back(i, mix->label);
    }
    for (const auto& [i, label] : edits) chords[i].label = label;
    return static_cast<int>(edits.size());
}

bool needsOriginalChordCheck(const std::vector<TimedLabel>& chords)
{
    for (size_t i = 1; i < chords.size(); ++i)
        if (weakTail(chords[i - 1], chords[i])) return true;
    for (size_t i = 2; i < chords.size(); ++i)
        for (size_t j = 2; j < i; ++j)
            if (chords[i - 1].label == chords[j - 1].label && chords[i - 2].label == chords[j - 2].label &&
                chords[i].label != chords[j].label && rootPc(chords[i].label) == rootPc(chords[j].label))
                return true;
    return false;
}

int resolvePassingChords(std::vector<TimedLabel>& chords, const std::vector<TimedLabel>& original)
{
    std::vector<size_t> remove;
    for (size_t i = 1; i < chords.size(); ++i) {
        const auto& held = chords[i - 1];
        const auto& tail = chords[i];
        if (!weakTail(held, tail) || (!remove.empty() && remove.back() == i - 1)) continue;
        const double length = tail.end - tail.start;
        const auto* mix = labelAt(original, tail.start + .5 * length);
        const bool sustained = length <= 1.5 && held.end - held.start >= length && mix &&
                               mix->label == held.label && mix->start <= tail.start - .15 &&
                               mix->end >= tail.end - .16 * length &&
                               mix->confidence >= tail.confidence + .45;
        // Do not swallow a short contrasting chord between equal chords.
        const bool returns = i + 1 < chords.size() && chords[i + 1].label == held.label;
        const bool confirmed = mix && mix->label == tail.label && mix->confidence >= 1.;
        if (!confirmed && !returns && (sustained || repeatedHold(chords, i))) remove.push_back(i);
    }
    // Decide from the untouched sequence so that one correction cannot
    // supply evidence for another.
    for (auto it = remove.rbegin(); it != remove.rend(); ++it) {
        chords[*it - 1].end = chords[*it].end;
        chords.erase(chords.begin() + *it);
    }
    return static_cast<int>(remove.size());
}

int chordRoot(const std::string& label) { return rootPc(label); }

std::string normalizeChord(const std::string& raw)
{
    std::string value = raw;
    value.erase(std::remove_if(value.begin(), value.end(), [](unsigned char c) {
        return std::isspace(c) != 0;
    }), value.end());
    if (value.empty() || value == "N" || value == "X" || value == "NO_CHORD") return "-";
    if (value[0] >= 'a' && value[0] <= 'g') value[0] -= 'a' - 'A';
    if (value[0] < 'A' || value[0] > 'G') return "-";
    const auto slash = jam2::harmony::bassSeparator(value);
    std::string inversion;
    if (slash != std::string::npos) {
        inversion = value.substr(slash + 1);
        value.resize(slash);
        if (inversion.empty() || inversion.size() > 2 || inversion[0] < 'A' || inversion[0] > 'G' ||
            (inversion.size() == 2 && inversion[1] != '#' && inversion[1] != 'b')) return "-";
    }
    const auto size = jam2::harmony::rootLength(value);
    const auto root = value.substr(0, size);
    auto quality = value.substr(size);
    if (quality.starts_with(':')) quality.erase(0, 1);
    std::transform(quality.begin(), quality.end(), quality.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (const auto* definition = jam2::harmony::quality(quality))
        quality = definition->suffix;
    else
        quality = quality.starts_with('m') && !quality.starts_with("maj") ? "m" : "";
    return root + quality + (inversion.empty() ? "" : "/" + inversion);
}

std::string refineVoicing(const Matrix& cqt, const std::string& label, double start, double end,
    VoicingSource source)
{
    const auto name = normalizeChord(label);
    const int root = rootPc(name);
    if (root < 0 || cqt.columns != 144 || end-start < .6 || start < 0) return label;
    const auto length = jam2::harmony::rootLength(name);
    const auto quality = name.substr(length);
    if (source == VoicingSource::Mix && quality != "7" && !quality.empty()) return label;
    // Look for sustained, separate peaks from C2 through B5. Excluding
    // the lowest octave reduces the influence of a dominant bass part.
    constexpr double fps = 22050. / 2048.;
    const auto first = static_cast<std::size_t>(std::ceil((start+.10)*fps));
    const auto stop = std::min(cqt.rows,static_cast<std::size_t>(std::ceil((end-.10)*fps)));
    if (stop < first+5) return label;
    std::array<std::vector<double>,12> profiles;
    for (std::size_t frame = first; frame < stop; ++frame) {
        std::array<double,12> levels{};
        for (int bin = 24; bin < 120; bin += 2) {
            const float value = cqt.at(frame,bin);
            if (value <= cqt.at(frame,bin-2) || value <= cqt.at(frame,bin+2)) continue;
            auto& level = levels[(bin/2-root)%12];
            level = std::max(level, std::exp(double(value)) - 1.e-6);
        }
        const double peak = *std::max_element(levels.begin(),levels.end());
        for (int i = 0; i < 12; ++i) profiles[i].push_back(peak > .001 ? levels[i]/peak : 0.);
    }
    // Picked fifths need not sound simultaneously. A strong third in
    // even part of the phrase is enough to keep the model's triad.
    if (source == VoicingSource::Guitar && (quality.empty() || quality == "m") &&
        stop - first >= 10) {
        int rootFrames = 0, fifthFrames = 0, competing = 0, thirds = 0, minorThirds = 0;
        for (std::size_t t = 0; t < stop-first; ++t) {
            rootFrames += profiles[0][t] >= .6;
            fifthFrames += profiles[7][t] >= .5;
            // A quiet minor third can confirm the model even under a
            // loud root. The major third is also a common overtone.
            minorThirds += profiles[3][t] >= .1;
            thirds += std::max(profiles[3][t], profiles[4][t]) >= .25;
            for (int pc = 1; pc < 12; ++pc) {
                if (pc != 7 && profiles[pc][t] >= .25) {
                    ++competing;
                    break;
                }
            }
        }
        const int n = static_cast<int>(stop-first);
        if (rootFrames * 2 >= n && fifthFrames * 4 >= n && competing * 6 <= n &&
            thirds * 10 <= n && (quality != "m" || minorThirds * 5 < n))
            return name.substr(0,length) + "5";
    }
    std::array<double,12> note{};
    for (int i = 0; i < 12; ++i) note[i] = median(std::move(profiles[i]));
    if (source == VoicingSource::Guitar && note[0] >= .4 && quality.find('/') == std::string::npos) {
        // A clearly voiced extension can override the sequence prior on
        // isolated guitar. Require the defining pitches and reject
        // competing peaks. Ninth voicings often omit the perfect fifth.
        for (const auto& [suffix, tones] : chordTones()) {
            if (suffix == "#11" || (tones.size() < 4 && suffix != "sus2" && suffix != "sus4")) continue;
            const bool optionalFifth = tones.size() == 5 && suffix.ends_with('9') &&
                suffix != "6/9" && suffix != "m6/9";
            bool match = true;
            for (int pc = 0; pc < 12; ++pc) {
                if (optionalFifth && pc == 7) continue;
                const bool present = std::find(tones.begin(),tones.end(),pc) != tones.end();
                if (present ? note[pc] < .4 : note[pc] > .11) {
                    match = false;
                    break;
                }
            }
            if (match) return name.substr(0,length)+suffix;
        }
        // Bare fifths can have a weak major third in their overtone series.
        if (quality.empty() && end-start >= 1.5 && note[7] >= .65 && note[3] < .04 && note[4] < .04) {
            bool bare = true;
            for (int pc = 1; pc < 12; ++pc)
                if (pc != 7 && note[pc] > .11) bare = false;
            if (bare) return name+"5";
        }
    }
    if (quality == "7" && note[0] >= .10 && note[4] >= .18 && note[10] >= .25) {
        if (note[3] > .35 && note[3] > 2*note[2]) return name+"#9";
        if (note[2] > std::max({.12, 1.4*note[7], note[1], note[3]}))
            return name.substr(0,length)+"9";
    }
    if (quality.empty() && end-start >= 1.5 && note[0] >= .25 && note[7] > .85 &&
        note[3] < .04 && note[4] < .04 && note[10] < .05 && note[11] < .05)
        return name+"5";
    return label;
}

std::pair<std::vector<TimedLabel>, std::vector<ChordEvidence>> analyzeChromaChords(
    const Matrix& cqt, const std::vector<double>& beats, double duration)
{
    if (beats.empty() || cqt.rows == 0) return {};
    std::vector<double> bounds=beats;const double final=beats.size()>1?beats.back()-beats[beats.size()-2]:.5;
    bounds.push_back(std::min(duration, beats.back()+final));
    static const std::array<const char*,12> names{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    static const std::array<std::pair<const char*,std::vector<int>>,7> qualities{{
        {"",{0,4,7}},{"m",{0,3,7}},{"7",{0,4,7,10}},{"maj7",{0,4,7,11}},
        {"m7",{0,3,7,10}},{"dim",{0,3,6}},{"m7b5",{0,3,6,10}}}};
    std::vector<TimedLabel> labels;std::vector<ChordEvidence> evidence;
    for(std::size_t cell=1;cell<bounds.size();++cell){const double start=bounds[cell-1],end=bounds[cell];
        const int first=std::max(0,static_cast<int>(std::ceil(start*22050.0/2048.0)));
        const int last=std::min(static_cast<int>(cqt.rows),static_cast<int>(std::ceil(end*22050.0/2048.0)));
        if(last<=first)continue;ChordEvidence row;row.start=start;row.end=end;
        // Recover linear magnitudes from log(magnitude + epsilon).
        // Split the quarter-tone bins between adjacent pitch classes.
        std::array<std::vector<double>, 12> profiles;
        for (int frame = first; frame < last; ++frame) {
            std::array<double, 12> energy{};
            for (std::size_t bin = 0; bin < cqt.columns; ++bin) {
                const double amplitude = std::max(0., std::exp(double(cqt.at(frame, bin))) - 1.e-6);
                const double split = bin % 2 ? .5 : 0;
                const auto pc = bin / 2 % 12;
                energy[pc] += (1 - split) * amplitude;
                energy[(pc + 1) % 12] += split * amplitude;
            }
            for (int pc = 0; pc < 12; ++pc) profiles[pc].push_back(energy[pc]);
        }
        for (int pc = 0; pc < 12; ++pc) row.profile[pc] = median(std::move(profiles[pc]));
        const double total=std::accumulate(row.profile.begin(),row.profile.end(),0.0);if(total<=1e-8){row.label="N";}
        else{for(auto& value:row.profile)value/=total;for(int root=0;root<12;++root)for(const auto&[quality,intervals]:qualities){double inside=0;for(int interval:intervals)inside+=row.profile[(root+interval)%12];const double score=inside-.45*(1.0-inside)-.012*(intervals.size()-3);row.candidates.emplace_back(std::string(names[root])+quality,score);}std::sort(row.candidates.begin(),row.candidates.end(),[](const auto&a,const auto&b){return a.second>b.second;});row.label=row.candidates.front().first;row.confidence=row.candidates.front().second-row.candidates[1].second;}
        evidence.push_back(row);if(!labels.empty()&&labels.back().label==row.label)labels.back().end=end;else labels.push_back({start,end,row.label,row.confidence});}
    return {labels,evidence};
}

std::vector<TimedLabel> fuseChordsWithBass(const std::vector<TimedLabel>& chords,
    const std::vector<NoteEvent>& bass)
{
    static constexpr std::array<const char*,12> names{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    auto result = chords;
    for (auto& chord : result) {
        const int root = rootPc(chord.label);
        if (root < 0 || chord.end <= chord.start || jam2::harmony::bassSeparator(chord.label) != std::string::npos) continue;
        const double window = std::min(1.5, chord.end - chord.start);
        std::array<double,12> support{};
        for (const auto& note : bass) {
            if (note.midi < 0 || note.end <= chord.start || note.start >= chord.start + window) continue;
            support[note.midi % 12] += std::min(note.end, chord.start + window) - std::max(note.start, chord.start);
        }
        const int low = static_cast<int>(std::max_element(support.begin(), support.end()) - support.begin());
        if (root == low || support[low] < .55 * window || support[root] > .15 * window) continue;
        auto tones = chordIntervals(chord.label);
        if (tones[low]) {
            if (support[low] >= .75 * window) chord.label = normalizeChord(chord.label) + "/" + names[low];
            continue;
        }
        // Only reinterpret a triad when the sustained bass supplies the
        // exact missing tone of a seventh chord. Never discard a played tone.
        if (std::count(tones.begin(), tones.end(), 1) != 3) continue;
        tones[low] = 1;
        for (const auto* suffix : {"7", "maj7", "m7", "m7b5", "dim7"}) {
            const std::string candidate = std::string(names[low]) + suffix;
            if (chordIntervals(candidate) == tones) {
                chord.label = candidate;
                break;
            }
        }
    }
    return result;
}

std::vector<TimedLabel> stabilizeChords(std::vector<TimedLabel> chords, double duration)
{
    chords.erase(std::remove_if(chords.begin(), chords.end(), [](const auto& item) {
        return item.end <= item.start;
    }), chords.end());
    std::sort(chords.begin(), chords.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
    for (auto& chord : chords) chord.label = normalizeChord(chord.label);
    for (std::size_t index = 0; index < chords.size(); ++index) {
        if (chords[index].end - chords[index].start > 0.45 || chords[index].confidence >= .5) continue;
        const int root = rootPc(chords[index].label);
        if (index && root == rootPc(chords[index - 1].label)) chords[index].label = chords[index - 1].label;
        else if (index + 1 < chords.size() && root == rootPc(chords[index + 1].label))
            chords[index].label = chords[index + 1].label;
    }
    for (std::size_t index = 0; index < chords.size(); ++index) {
        if (index == 0 && chords[index].start <= 0.25) chords[index].start = 0.0;
        if (index + 1 < chords.size() && chords[index + 1].start - chords[index].end > 0.0 &&
            chords[index + 1].start - chords[index].end <= 0.25) chords[index].end = chords[index + 1].start;
        if (index + 1 == chords.size() && duration - chords[index].end > 0.0 &&
            duration - chords[index].end <= 0.25) chords[index].end = duration;
    }
    return chords;
}

std::vector<NoteEvent> contextualizeBass(std::vector<NoteEvent> notes,
    const std::vector<TimedLabel>& chords)
{
    std::sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) {
        return std::tie(a.start, a.midi) < std::tie(b.start, b.midi);
    });
    std::vector<NoteEvent> result;
    for (auto note : notes) {
        if (note.end - note.start < 0.055) continue;
        if (!result.empty() && std::abs(note.start - result.back().start) <= 0.055) {
            const auto* chord = labelAt(chords, note.start);
            const int root = chord ? rootPc(chord->label) : -1;
            const double oldScore = (result.back().midi % 12 == root ? .3 : 0.0) + result.back().velocity / 127.0;
            const double newScore = (note.midi % 12 == root ? .3 : 0.0) + note.velocity / 127.0;
            if (newScore > oldScore) result.back() = note;
            continue;
        }
        if (!result.empty() && note.start < result.back().end)
            result.back().end = std::max(result.back().start + .03, note.start);
        result.push_back(note);
    }
    return result;
}

// A strong second harmonic can win over the actual bass fundamental.
// Check only uncertain notes, after attack alignment and overlap removal.
// A lower fundamental alone could belong to another instrument. Require
// its third harmonic too, and use only the sustained part of this note.
void correctBassOctaves(std::vector<NoteEvent>& notes, const AudioBuffer& bass, int minimumMidi)
{
    if (bass.sampleRate < 8000 || bass.channels <= 0 || bass.frames() == 0) return;
    constexpr double tau = 6.283185307179586;
    for (auto& note : notes) {
        if (note.confidence <= 0 || note.confidence >= .55 || note.midi - 12 < minimumMidi ||
            note.start < 0 || !(note.end > note.start)) continue;
        const auto frame = [&](double t) {
            return static_cast<std::size_t>(std::min(static_cast<double>(bass.frames()), t * bass.sampleRate));
        };
        const auto start = frame(note.start + .01);
        const auto end = frame(std::min(note.end, note.start + .21));
        const double fundamental = 440. * std::exp2((note.midi-81)/12.);
        if (end <= start || (end-start)*fundamental < 4. * bass.sampleRate) continue;
        // Goertzel power at the lower note and the next two harmonics.
        std::array<double,3> coefficient{}, previous{}, older{};
        for (int k = 0; k < 3; ++k)
            coefficient[k] = 2. * std::cos(tau * (k+1) * fundamental / bass.sampleRate);
        for (auto i = start; i < end; ++i) {
            double sample = 0;
            for (int c = 0; c < bass.channels; ++c) sample += bass.samples[i*bass.channels+c];
            sample *= (.5 - .5*std::cos(tau*(i-start)/(end-start-1))) / bass.channels;
            for (int k = 0; k < 3; ++k) {
                const double next = sample + coefficient[k]*previous[k] - older[k];
                older[k] = previous[k];
                previous[k] = next;
            }
        }
        const auto power = [&](int k) {
            return previous[k]*previous[k] + older[k]*older[k] - coefficient[k]*previous[k]*older[k];
        };
        const double second = power(1);
        const double floor = .0001 * (end-start);
        if (second > floor*floor && power(0) > .09*second && power(2) > .01*second &&
            second > .25*std::max(power(0),power(2))) note.midi -= 12;
    }
}

void alignBassAttacks(std::vector<NoteEvent>& notes, const AudioBuffer& bass)
{
    if (notes.empty() || bass.sampleRate <= 0 || bass.frames() == 0) return;
    // Basic Pitch can identify a sustained pitch after its pluck. Look for
    // an independently audible attack, retaining the original timing when
    // the envelope is flat. Cumulative powers permit constant-time windows.
    const std::size_t hop = std::max(1, (bass.sampleRate + 100) / 200);
    const auto size = bass.frames() / hop;
    if (size < 12) return;
    struct Power { double signal = 0, difference = 0; };
    std::vector<Power> levels(size + 1);
    for (std::size_t i = 0; i < size; ++i) {
        Power frame;
        double previous = 0;
        for (std::size_t j = 0; j < hop; ++j) {
            double x = 0;
            for (int c = 0; c < bass.channels; ++c) x += bass.samples[(i*hop+j)*bass.channels+c];
            x /= bass.channels;
            frame.signal += x*x;
            if (j) frame.difference += (x - previous) * (x - previous);
            previous = x;
        }
        levels[i+1] = {levels[i].signal + frame.signal, levels[i].difference + frame.difference};
    }
    const double step = double(hop) / bass.sampleRate;
    const double floor = 1.e-7 * hop * 6;
    for (std::size_t i = 0; i < notes.size(); ++i) {
        auto& note = notes[i];
        const double earliest = std::max(note.start - .15, i ? notes[i-1].start + .07 : 0.);
        const auto first = std::max<std::size_t>(6, static_cast<std::size_t>(std::ceil(earliest / step)));
        const auto last = std::min(size - 6, static_cast<std::size_t>((note.start + .015) / step));
        double best = 1.5;
        double onset = note.start;
        for (auto j = first; j <= last; ++j) {
            const auto rise = [&](double Power::*field) {
                return std::log((floor + (levels[j+6].*field - levels[j].*field)) /
                                (floor + (levels[j].*field - levels[j-6].*field)));
            };
            const double score = rise(&Power::signal) + .4 * rise(&Power::difference);
            if (score > best) { best = score; onset = j * step; }
        }
        if (onset < note.end - .04) note.start = onset;
        if (i) notes[i-1].end = std::min(notes[i-1].end, note.start);
    }
}

namespace {
void refineRepeatedQualities(std::vector<TimedLabel>& chords, double pulse)
{
    // Use only original, independent decisions as votes. A short weak
    // event can inherit a seventh from the same progression, never a
    // different root or third. A conflicting confident take vetoes it.
    struct Occurrence {
        int root;
        std::string before, after;
    };
    std::vector<Occurrence> context;
    for (const auto& chord : chords) context.push_back({rootPc(chord.label), {}, {}});
    for (std::size_t i = 1; i < chords.size(); ++i) {
        if (chords[i].start > chords[i-1].end + .5*pulse) continue;
        context[i].before = context[i].root == context[i-1].root ?
            context[i-1].before : chords[i-1].label;
    }
    for (std::size_t i = chords.size(); i > 1; --i) {
        if (chords[i-1].start > chords[i-2].end + .5*pulse) continue;
        context[i-2].after = context[i-2].root == context[i-1].root ?
            context[i-1].after : chords[i-1].label;
    }
    std::vector<std::pair<std::size_t,std::string>> changes;
    for (std::size_t i = 0; i < chords.size(); ++i) {
        const auto& c = chords[i];
        const auto& here = context[i];
        if (here.root < 0 || c.confidence >= 1 || c.end-c.start < pulse ||
            c.end-c.start > 4.5*pulse) continue;
        const auto length = jam2::harmony::rootLength(c.label);
        const auto suffix = c.label.substr(length);
        if (!suffix.empty() && suffix != "m") continue;
        const auto seventh = c.label + "7", major = c.label + "maj7";
        std::map<std::string,int> votes;
        double last = -1.e6;
        for (std::size_t j = 0; j < chords.size(); ++j) {
            const auto& ref = chords[j];
            if (here.root != context[j].root || ref.confidence < .55 || ref.end-ref.start < pulse ||
                std::abs(c.start-ref.start) < 3*pulse || std::abs(c.start-ref.start) > 64*pulse) continue;
            if (!(here.before.ends_with("7") && here.before == context[j].before) &&
                !(here.after.ends_with("7") && here.after == context[j].after)) continue;
            if (ref.label == c.label && ref.confidence >= 1. &&
                std::abs(ref.end-ref.start-(c.end-c.start)) < pulse*.5) ++votes[c.label];
            if (ref.start >= last+3*pulse &&
                (ref.label == seventh || (suffix.empty() && ref.label == major))) {
                ++votes[ref.label];
                last = ref.start;
            }
        }
        if (votes.size() == 1 && votes.begin()->second >= 2 && votes.begin()->first != c.label)
            changes.emplace_back(i, votes.begin()->first);
    }
    for (auto& [i, label] : changes) chords[i].label = std::move(label);
}
} // namespace

std::vector<TimedLabel> contextualizeChords(const std::vector<TimedLabel>& primary,
    const std::vector<ChordEvidence>& chroma, const std::vector<NoteEvent>& bass,
    const std::vector<double>& beats, double duration)
{
    if (primary.empty() || beats.size() < 2) return primary;
    std::vector<double> intervals;
    for (std::size_t i = 1; i < beats.size(); ++i) intervals.push_back(beats[i] - beats[i-1]);
    const double pulse = median(std::move(intervals));
    const double tolerance = std::min(.17, .32 * pulse);
    const auto snap = [&](double time) {
        const double beat = beats[nearestBeat(beats, time)];
        return std::abs(time - beat) <= tolerance ? std::clamp(beat, 0., duration) : time;
    };
    std::vector<TimedLabel> result;
    for (std::size_t i = 0; i < primary.size(); ++i) {
        auto current = primary[i];
        current.label = normalizeChord(current.label);
        const auto other = normalizeChord(current.alternative);
        // A low-margin alternative must have independent support from
        // nearby voicings or the bass. Strong and syncopated attacks stay.
        if (current.confidence < 1 && other != "-" && other != current.label && current.label != "-") {
            const auto fit = [&](const std::string& name) {
                const auto tones = chordIntervals(name);
                const int root = rootPc(name);
                double score = 0, weight = 0;
                std::array<double, 12> nearby{};
                for (const auto& frame : chroma) {
                    const double dt = std::min(current.end,frame.end) - std::max(current.start,frame.start);
                    if (dt > 0) {
                        score += dt * std::inner_product(tones.begin(), tones.end(), frame.profile.begin(), 0.);
                        weight += dt;
                    }
                    if (frame.start < current.end + 8*pulse && frame.end > current.start - 8*pulse)
                        for (int pc = 0; pc < 12; ++pc) nearby[pc] += frame.profile[pc];
                }
                // Penalize the additional coverage obtained just by adding tones.
                score = weight > 0 ? 4 * (score / weight - .08 * std::count(tones.begin(), tones.end(), 1)) : 0;
                static constexpr std::array<double,12> major{6.35,2.23,3.48,2.33,4.38,4.09,2.52,5.19,2.39,3.66,2.29,2.88};
                static constexpr std::array<double,12> minor{6.33,2.68,3.52,5.38,2.60,3.53,2.54,4.75,3.98,2.69,3.34,3.17};
                score += .15 * correlation(nearby, tones[(root+3)%12] ? minor : major, root);
                for (const auto& note : bass)
                    if (note.midi % 12 == root && note.start <= current.start + .12 && note.end > current.start + .18)
                        return score + .45;
                return score;
            };
            double advantage = fit(other) - fit(current.label);
            if (i > 0 && i+1 < primary.size() && current.end - current.start <= pulse &&
                normalizeChord(primary[i-1].label) == other && normalizeChord(primary[i+1].label) == other)
                advantage += .25;
            if (advantage > .15 + std::max(0., current.confidence))
                std::swap(current.label, current.alternative);
        }
        const double start = snap(current.start), end = snap(current.end);
        if (end > start && (result.empty() || start >= result.back().end)) {
            current.start = start;
            current.end = end;
        }
        if (!result.empty() && current.start < result.back().end) current.start = result.back().end;
        if (current.end <= current.start) continue;
        current.label = normalizeChord(current.label);
        if (!result.empty() && current.label == result.back().label && current.start <= result.back().end + .05)
            result.back().end = current.end;
        else result.push_back(std::move(current));
    }
    refineRepeatedQualities(result, pulse);
    if (!result.empty() && result.back().end < duration)
        result.push_back({result.back().end, duration, "-", 0});
    return result;
}

std::vector<DrumHit> repairDrums(const std::vector<DrumHit>& detected,
    const std::vector<DrumHit>& candidates, const std::vector<double>& beats,
    double bpm,int beatsPerBar,int division,int minimumRepeats,int neighborhoodBars,bool rimMode)
{
    if (beats.empty() || bpm <= 0 || beatsPerBar < 1 || division < 1) return detected;
    const double beatDuration = 60.0 / bpm;
    const int cellsPerBar = beatsPerBar * division;
    auto cell = [&](const DrumHit& hit) {
        const auto upper = std::upper_bound(beats.begin(), beats.end(), hit.time);
        const auto i = upper == beats.begin() ? 0 : static_cast<std::size_t>(upper - beats.begin() - 1);
        const double local = i + 1 < beats.size() ? beats[i+1] - beats[i] : beatDuration;
        return static_cast<int>(std::lround((i + (hit.time - beats[i]) / std::max(1.e-6, local)) * division));
    };
    if(rimMode){std::map<int,std::set<int>> kickPositions;for(const auto& hit:detected)if(hit.lane=="Kick"){const int position=cell(hit);kickPositions[position%cellsPerBar].insert(position/cellsPerBar);}int peak=0;for(const auto&[position,bars]:kickPositions)peak=std::max(peak,static_cast<int>(bars.size()));std::set<int> stable;for(const auto&[position,bars]:kickPositions)if(static_cast<int>(bars.size())>=std::max(3,static_cast<int>(std::ceil(peak*.9))))stable.insert(position);
        std::vector<DrumHit> retained;for(auto hit:detected){const bool keptKick=hit.lane=="Kick"&&stable.contains(cell(hit)%cellsPerBar);if(keptKick){hit.velocity=122;retained.push_back(hit);continue;}if(hit.lane=="Kick")continue;const bool nearKick=std::any_of(detected.begin(),detected.end(),[&](const auto& other){return other.lane=="Kick"&&stable.contains(cell(other)%cellsPerBar)&&std::abs(other.time-hit.time)<=.06;});const bool nearRim=std::any_of(detected.begin(),detected.end(),[&](const auto& other){return other.lane=="Cross-stick / Rim"&&std::abs(other.time-hit.time)<=.06;});if(hit.lane=="Cross-stick / Rim"&&nearKick)continue;if((hit.lane=="Closed HH"||hit.lane=="Crash")&&(nearKick||nearRim))continue;if(hit.lane=="Snare"&&nearRim)continue;retained.push_back(hit);}std::sort(retained.begin(),retained.end(),[](const auto&a,const auto&b){return std::tie(a.time,a.lane)<std::tie(b.time,b.lane);});return retained;}
    // ADTOF can assign weak tom evidence to the same snare, hat or kick.
    // Filter both detections and candidates before counting repetitions.
    // Keep independent attacks and strong simultaneous tom evidence.
    const auto duplicate = [&](const DrumHit& hit) {
        if (hit.lane != "Mid Tom" || hit.confidence >= .50 || hit.energyRatio >= .85) return false;
        return std::any_of(detected.begin(), detected.end(), [&](const DrumHit& other) {
            const bool competingAttack = other.lane == "Snare" ||
                ((other.lane == "Kick" || other.lane == "Closed HH") &&
                 hit.confidence < .4 && hit.energyRatio < .6);
            return competingAttack && other.confidence > hit.confidence &&
                std::abs(other.time - hit.time) < (other.lane == "Snare" ? .04 : .035);
        });
    };
    std::map<std::pair<std::string,int>, DrumHit> occupied;
    std::vector<DrumHit> result;
    for (const auto& hit : detected) {
        if (duplicate(hit)) continue;
        occupied[{hit.lane, cell(hit)}] = hit;
        result.push_back(hit);
    }
    for (auto hit : candidates) {
        const int position = cell(hit);
        if (position < 0 || occupied.contains({hit.lane, position})) continue;
        if ((hit.lane != "Snare" && hit.lane != "Mid Tom") || duplicate(hit)) continue;
        int support = 0;
        int nearby = 0;
        bool adjacent = false;
        for (const auto& [key, other] : occupied) {
            if (key.first != hit.lane) continue;
            const double delta = std::abs(other.time-hit.time);
            if (delta < .055) adjacent = true;
            if (other.provenance.starts_with("repaired_")) continue;
            if (delta < 2.) ++nearby;
            if (key.second % cellsPerBar == position % cellsPerBar &&
                std::abs(key.second / cellsPerBar - position / cellsPerBar) > 0 &&
                std::abs(key.second / cellsPerBar - position / cellsPerBar) <= neighborhoodBars) ++support;
        }
        // At fast tempos a swung ghost note can land in different
        // subdivision cells across neighbouring bars. Require a recurring
        // position and an active snare passage, and never invent an attack.
        const bool ghost = hit.lane == "Snare" && beatDuration <= .40 && !adjacent &&
            hit.energyRatio > 0 && hit.energyRatio < .20 && nearby >= 6 && support >= 1;
        if (support >= minimumRepeats || ghost) {
            hit.provenance = support >= minimumRepeats ? "repaired_repetition" : "repaired_ghost";
            result.push_back(hit); occupied[{hit.lane, position}] = hit;
        }
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return std::tie(a.time, a.lane) < std::tie(b.time, b.lane);
    });
    return result;
}

std::vector<DrumHit> shapeDrumDynamics(const std::vector<DrumHit>& hits,
    const std::vector<double>& beats, const std::vector<double>& downbeats,
    double bpm, int beatsPerBar, int division)
{
    if (beats.empty() || beatsPerBar != 4) return hits;
    const double anchor = downbeats.empty() ? beats.front() : downbeats.front();
    const int anchorBeat = nearestBeat(beats, anchor);
    std::vector<DrumHit> result = hits;
    for (auto& hit : result) {
        if (hit.lane != "Snare") continue;
        auto upper = std::upper_bound(beats.begin(), beats.end(), hit.time);
        int beatIndex = std::clamp(static_cast<int>(upper - beats.begin()) - 1, 0,
            std::max(0, static_cast<int>(beats.size()) - 2));
        const double local = beats.size() > 1 ? std::max(1.0e-6, beats[beatIndex + 1] - beats[beatIndex]) : 60.0 / bpm;
        const int step = static_cast<int>(std::lround((hit.time - beats[beatIndex]) / local * division));
        const int position = ((beatIndex - anchorBeat) * division + step) % (beatsPerBar * division);
        // The grid is a weak prior only. Preserve accented fills and quiet
        // backbeats when the audio contradicts the usual 4/4 pattern.
        const bool backbeat = position == division || position == 3 * division;
        if (hit.energyRatio <= .45) hit.velocity = 38;
        else if (hit.energyRatio >= .85) hit.velocity = 122;
        else if (backbeat && hit.energyRatio >= .75) hit.velocity = 122;
        else if (!backbeat && hit.energyRatio <= .5) hit.velocity = 38;
        else hit.velocity = 91;
    }
    return result;
}

std::vector<DrumHit> classifyCymbals(const std::vector<DrumHit>& drums,
    const std::vector<double>& beats, const std::vector<double>& downbeats,
    const std::vector<TimedLabel>& structures)
{
    if (beats.size() < 2) return drums;
    std::vector<double> intervals;
    for (std::size_t i=1;i<beats.size();++i) intervals.push_back(beats[i]-beats[i-1]);
    const double beat = median(std::move(intervals));
    const std::vector<TimedLabel> regions = structures.empty()
        ? std::vector<TimedLabel>{{beats.front(), beats.back() + beat, "song", 0.0}} : structures;
    std::vector<DrumHit> result = drums;
    for (const auto& region : regions) {
        std::vector<std::size_t> indices;
        for (std::size_t i=0;i<result.size();++i)
            if (result[i].lane == "Crash" && result[i].time >= region.start && result[i].time < region.end) indices.push_back(i);
        if (indices.size() < 5) continue;
        int regular = 0;
        for (std::size_t i=1;i<indices.size();++i) {
            const double delta = result[indices[i]].time - result[indices[i-1]].time;
            if (delta >= .20 * beat && delta <= 1.35 * beat) ++regular;
        }
        if (regular < std::max(3, static_cast<int>(std::ceil((indices.size()-1)*.55)))) continue;
        for (const auto index : indices) {
            const bool boundary = std::any_of(downbeats.begin(), downbeats.end(), [&](double value) {
                return std::abs(result[index].time - value) <= std::min(.10, beat * .16);
            });
            if (!(boundary && result[index].velocity >= 91)) {
                result[index].lane = "Ride";
                result[index].provenance += "_ride_context";
            }
        }
    }
    return result;
}

namespace {
// At the same pulse speed, alternating bar labels may simply mark
// mid-bar accents. Use the same standard for musical cuts and export.
bool ambiguousGrouping(const PulseRegion& prior, const PulseRegion& current)
{
    return (current.pulses == 2*prior.pulses || 2*current.pulses == prior.pulses) &&
        prior.bpm > 0 && std::abs(current.bpm/prior.bpm-1) < .05;
}
} // namespace

std::vector<TimedLabel> inferSongSections(const Analysis& analysis, double duration,
    const std::map<std::string, AudioBuffer>& stems, int minimumInternalBars,
    int maximumSections)
{
    constexpr int contextBars = 4;
    constexpr std::size_t maximumUnsplitBars = 32;
    const auto& beats = analysis.beats;
    const int meter = std::max(1, analysis.beatsPerBar);
    const std::size_t beatIntervals = beats.empty() ? 0 : beats.size() - 1U;
    const std::size_t detectedBars =
        (beatIntervals + static_cast<std::size_t>(meter) - 1U) /
        static_cast<std::size_t>(meter);
    const bool shortPiece = detectedBars <= maximumUnsplitBars;
    if (maximumSections <= 1 ||
        (shortPiece && (detectedBars < 24 || analysis.pulseRegions.size() < 2)))
        return {{0.0, duration, "Section A", 0.0}};
    if (beats.size() < static_cast<std::size_t>(meter * 2)) return {{0,duration,"Section A",0}};
    std::vector<int> downbeatIndices;
    for (const auto value : analysis.downbeats) downbeatIndices.push_back(nearestBeat(beats, value));
    std::sort(downbeatIndices.begin(), downbeatIndices.end());
    downbeatIndices.erase(std::unique(downbeatIndices.begin(), downbeatIndices.end()), downbeatIndices.end());
    if (downbeatIndices.size() < 3) {
        downbeatIndices.clear();
        for (int i=0;i<static_cast<int>(beats.size());i+=meter) downbeatIndices.push_back(i);
    }
    std::vector<int> clean;
    for (const int value : downbeatIndices)
        if (clean.empty() || value - clean.back() >= std::max(2, meter - 1)) clean.push_back(value);
    // Dividing the whole excerpt by its opening meter can overcount
    // bars after a switch to longer measures. Require enough actual
    // bar starts as well before splitting shorter recordings.
    if (shortPiece && clean.size() < 24) return {{0, duration, "Section A", 0}};
    std::vector<std::pair<double,double>> bars;
    for (std::size_t i=1;i<clean.size();++i)
        if (beats[clean[i]] > beats[clean[i-1]]) bars.emplace_back(beats[clean[i-1]], std::min(duration, beats[clean[i]]));
    if (bars.size() < static_cast<std::size_t>(contextBars * 2))
        return {{0, duration, "Section A", 0}};
    std::vector<Features> chords(bars.size()), drums(bars.size()), bass(bars.size());
    std::map<std::string, std::vector<double>> energy;
    for (std::size_t bar=0;bar<bars.size();++bar) {
        const auto [start,end] = bars[bar];
        std::vector<std::string> labels;
        for (int offset=0;offset<meter;++offset) {
            const double time = start + (end-start)*(offset+.5)/meter;
            const auto* event = labelAt(analysis.chords,time);
            const std::string label = event ? normalizeChord(event->label) : "-";
            labels.push_back(label); chords[bar]["position:"+std::to_string(offset)+":"+label] += 1.4;
            chords[bar]["chord:"+label] += .5;
        }
        for (std::size_t i=1;i<labels.size();++i) chords[bar]["cadence:"+labels[i-1]+">"+labels[i]] += .8;
        for (const auto& hit : analysis.drums) if (hit.time >= start && hit.time < end) {
            const int slot = std::clamp(static_cast<int>(std::lround((hit.time-start)/(end-start)*16)),0,15);
            drums[bar][hit.lane+":"+std::to_string(slot)] += .6 + hit.velocity/127.0;
            drums[bar]["lane:"+hit.lane] += .2;
        }
        for (const auto& note : analysis.bass) if (note.start >= start && note.start < end) {
            const int slot=std::clamp(static_cast<int>(std::lround((note.start-start)/(end-start)*8)),0,7);
            bass[bar]["pitch:"+std::to_string(note.midi%12)] += .6;
            bass[bar]["position:"+std::to_string(slot)+":"+std::to_string(note.midi%12)] += .8;
        }
        for (const auto& [name,audio] : stems) energy[name].push_back(barRmsDb(audio,start,end));
    }
    struct Candidate { int bar; double score; bool corroborated; };
    std::vector<Candidate> candidates;
    std::vector<double> contrasts;
    for (int index=contextBars; index<=static_cast<int>(bars.size())-contextBars; ++index) {
        // Compare phrases, then check that the contrast persists beyond the
        // neighbouring bars. An eight-bar cycle has similar outer and inner
        // phrases on opposite sides of the proposed cut.
        const auto contrast = [index](const std::vector<Features>& rows) {
            const auto left = meanFeatures(rows, index - contextBars, index);
            const auto right = meanFeatures(rows, index, index + contextBars);
            double change = 2 * featureDistance(left, right);
            int weight = 2;
            if (index >= 2 * contextBars) {
                const auto before = meanFeatures(rows, index - 2 * contextBars, index - contextBars);
                change += featureDistance(before, right) - featureDistance(before, left);
                ++weight;
            }
            if (index + 2 * contextBars <= static_cast<int>(rows.size())) {
                const auto after = meanFeatures(rows, index + contextBars, index + 2 * contextBars);
                change += featureDistance(left, after) - featureDistance(right, after);
                ++weight;
            }
            return std::max(0.0, change / weight);
        };
        const double chordChange = contrast(chords);
        const double drumChange = contrast(drums);
        const double bassChange = contrast(bass);
        double energyChange = 0, onsetChange = 0;
        int aligned = 0;
        bool rhythmEntry = false, entry = false, exit = false;
        for (const auto& [name,values] : energy) {
            const double left = median({values.begin()+index-contextBars, values.begin()+index});
            const double right = median({values.begin()+index, values.begin()+index+contextBars});
            const double delta = right - left;
            energyChange += std::min(1.0,std::abs(delta)/12.0);
            const double edge = values[index] - values[index-1];
            // Prefer the actual entry or exit of the instruments when it
            // agrees with the sustained change on both sides. A single
            // crash or a quiet bar cannot supply that evidence on its own.
            if (std::abs(delta) >= 4 && std::abs(edge) >= 4 && delta * edge > 0) {
                ++aligned;
                if (std::abs(edge) >= 12 && std::abs(delta) >= 12 && std::max(left,right) > -45) {
                    entry |= delta > 0;
                    exit |= delta < 0;
                }
                if ((name == "bass" || name == "drums") && std::abs(edge) >= 12)
                    rhythmEntry = true;
                onsetChange += std::min(1., std::min(std::abs(edge), std::abs(delta))/12.);
            }
        }
        if (!energy.empty()) energyChange/=energy.size();
        // Rank only the measured musical change. A boundary need not land on a
        // four-bar phrase when the supplied recording begins or ends mid-song.
        const double contrastScore = .30*chordChange+.35*drumChange+.10*bassChange+.25*energyChange;
        const double bonus = rhythmEntry && aligned >= 2 ? .05 * std::min(2., onsetChange) : 0.;
        // Two audible parts exchanging places is strong evidence even
        // over one repeating groove. Overall volume changes cannot do this.
        const bool exchange = entry && exit;
        // A confirmed change of pulse may corroborate a change of
        // material. It cannot create a candidate by itself.
        const auto startTime = bars[index].first;
        const auto& regions = analysis.pulseRegions;
        const auto current = std::lower_bound(regions.begin(), regions.end(), startTime-.08,
            [](const auto& region, double t) { return region.start < t; });
        const bool timing = current != regions.begin() && current != regions.end() &&
            current->supportingBars >= 4 && std::abs(current->start - startTime) < .08 &&
            !ambiguousGrouping(*std::prev(current), *current);
        // A phrase can return with almost the same accompaniment. Only
        // accept this weaker contrast when the speed and the actual
        // material match an earlier stable passage.
        bool returning = false;
        if (timing && chordChange >= .5 && bassChange >= .4 && drumChange >= .1 &&
            std::abs(current->bpm-std::prev(current)->bpm) >= .08*current->bpm) {
            for (auto prior = regions.begin(); prior != std::prev(current); ++prior) {
                if (prior->supportingBars < 4 || prior->pulses != current->pulses ||
                    std::abs(prior->bpm-current->bpm) > .03*current->bpm) continue;
                const auto first = std::lower_bound(bars.begin(),bars.end(),prior->start-.08,
                    [](const auto& bar, double t) { return bar.first < t; });
                const int j = static_cast<int>(first-bars.begin());
                if (j+2*contextBars > index || std::abs(first->first-prior->start) >= .08) continue;
                const auto repeats = [&](const std::vector<Features>& rows) {
                    return featureDistance(meanFeatures(rows,j,j+contextBars),
                        meanFeatures(rows,index,index+contextBars)) <= .15;
                };
                if (repeats(chords) && repeats(bass) && repeats(drums)) {
                    returning = true;
                    break;
                }
            }
        }
        contrasts.push_back(contrastScore);
        // On shorter material require a supported clock change, strong
        // independent contrasts and enough useful music on both sides.
        if (shortPiece && (!timing || contrastScore < .45 || drumChange < .30 || std::max(chordChange,bassChange) < .5 ||
            index < 8 || index+8 > static_cast<int>(bars.size()) ||
            startTime < 12. || duration-startTime < 12.)) continue;
        const bool musicalChange = returning ||
            (timing && drumChange >= .30 && std::max(chordChange,bassChange) >= .32);
        const double score = contrastScore + bonus + (exchange ? .22 : 0.) + (musicalChange ? .08 : 0.);

        // A chord progression and its moving bass line often describe
        // the same event. Require a second independent musical change.
        const bool harmony = std::max(chordChange,bassChange) >= .24;
        const bool accompaniment = drumChange >= .24 || energyChange >= .24 ||
            drumChange + energyChange >= .30;
        const bool supported = (harmony && accompaniment) || (drumChange >= .24 && energyChange >= .24);
        // Detailed voicings can raise the usual variation within a
        // passage. A sustained change in all three independent cues
        // corroborates a boundary even without a sudden instrument entry.
        const bool combined = chordChange >= .5 && drumChange >= .5 && energyChange >= .24;
        if (score >= .32 && (exchange || (contrastScore >= .27 && (supported || returning))))
            candidates.push_back({index, score, exchange || bonus > 0 || combined || musicalChange});
    }
    // In continuously changing music even an ordinary bar can cross the
    // absolute threshold. Require a peak above this recording's usual
    // contrast, robust to a few very pronounced entries or exits.
    const double baseline = median(contrasts);
    for (auto& value : contrasts) value = std::abs(value - baseline);
    // Near the edges only three of four context windows are available.
    // A 4/3 increase from that shorter comparison alone is insufficient.
    const double deviation = median(std::move(contrasts));
    std::stable_sort(candidates.begin(),candidates.end(),[](const auto&a,const auto&b){return a.score>b.score;});
    std::vector<int> selected;
    for (const auto& candidate : candidates) {
        const double margin = (candidate.corroborated ? 2. : 3.) * deviation;
        if (candidate.score < baseline + std::max({.10, .4*baseline, margin})) continue;
        if (std::any_of(selected.begin(), selected.end(), [&](int b) {
                return std::abs(b-candidate.bar) < minimumInternalBars ||
                    std::abs(bars[b].first-bars[candidate.bar].first) < 12.;
            })) continue;
        selected.push_back(candidate.bar); if(selected.size()>=static_cast<std::size_t>(maximumSections-1)) break;
    }
    std::sort(selected.begin(),selected.end());
    std::vector<int> bounds{0}; bounds.insert(bounds.end(),selected.begin(),selected.end()); bounds.push_back(static_cast<int>(bars.size()));
    std::vector<TimedLabel> result;
    for(std::size_t i=1;i<bounds.size();++i) result.push_back({bars[bounds[i-1]].first,bars[bounds[i]-1].second,
        "Section "+std::string(1,static_cast<char>('A'+i-1)),0.0});
    result.front().start = 0;
    result.back().end = duration;
    return result;
}

namespace {
// Convert only complete, tempo-consistent runs. An observed pulse is a
// countable unit, not evidence for a particular written denominator.
std::vector<SectionPulse> sectionPulses(const Analysis& a, double start, double end, int first, int last)
{
    if (!a.allowTimingMap || a.pulseRegions.size() < 2 || last <= first || last-first > 512 ||
        std::abs(a.beats[first]-start) > .075) return {};
    // A cleanly trimmed recording can end on the next barline without
    // an attack there. Use EOF only for the final boundary. Never add a
    // beat to the detector or infer an interior anchor from duration.
    const bool atEnd = last == static_cast<int>(a.beats.size());
    if (atEnd) {
        const double gap = end-a.beats.back();
        if (!(gap > 0 && std::abs(gap*a.pulseRegions.back().bpm/60. - 1.) <= .07)) return {};
    } else if (std::abs(a.beats[last]-end) > .075) return {};
    std::vector<SectionPulse> points;
    int bar = 0, cursor = first;
    for (std::size_t i = 0; i < a.pulseRegions.size(); ++i) {
        const auto& r = a.pulseRegions[i];
        const int begin = nearestBeat(a.beats, r.start);
        const int until = i+1 < a.pulseRegions.size() ?
            std::min(last, nearestBeat(a.beats, a.pulseRegions[i+1].start)) : last;
        if (until <= cursor) continue;
        if (begin > cursor || r.supportingBars < 4 || r.pulses < 2 || r.pulses > 12 ||
            !(r.bpm >= 30 && r.bpm <= 300) || (cursor-begin)%r.pulses ||
            (until-cursor)%r.pulses || until-begin > (r.supportingBars+1)*r.pulses) return {};
        const int bpm = static_cast<int>(std::round(r.bpm));
        const double ratio = r.bpm / a.bpm;
        if (ratio < .70 || ratio > 1.40) return {}; // unresolved half/double time
        if (i && ambiguousGrouping(a.pulseRegions[i-1], r)) return {};
        for (int k = cursor; k < until; k += r.pulses) {
            const double boundary = k+r.pulses == last ? end : a.beats[k+r.pulses];
            const double elapsed = boundary-a.beats[k];
            if (std::abs(elapsed * bpm / (60.*r.pulses) - 1.) > .07) return {};
        }
        points.push_back({cursor-first, bar, bpm, r.pulses});
        bar += (until-cursor)/r.pulses;
        cursor = until;
        if (cursor == last) break;
    }
    if (cursor != last) return {};
    return points;
}
} // namespace

std::vector<SectionChoice> chooseSections(const Analysis& analysis, double duration, bool timeStretch)
{
    if (analysis.beats.size() < 2) throw std::runtime_error("at least two beats are required");
    const int meter = analysis.beatsPerBar;
    if (duration <= 0 || analysis.bpm <= 0 || meter < 1 || meter > 512)
        throw std::runtime_error("invalid section timing");
    const double period = 60.0 / (analysis.detectedBpm > 0 ? analysis.detectedBpm : analysis.bpm);
    const int capacity = (512 / meter) * meter;
    std::vector<SectionChoice> result;
    double start = 0;
    const auto append = [&](double end, int count, const std::string& label) {
        if (result.size() == 12) throw std::runtime_error("arrangement exceeds twelve sections");
        const bool fallback = analysis.structures.empty();
        const auto role = fallback ? "full" :
            "section-" + std::string(1, static_cast<char>('a' + result.size()));
        result.push_back({role, label, start, end, nearestBeat(analysis.beats, start), count});
        start = end;
    };
    // Internal cuts are shared. Independently snapping an end to a different
    // downbeat than the following start can lose or repeat several bars.
    const auto size = std::max<std::size_t>(1, analysis.structures.size());
    for (std::size_t i = 0; i < size; ++i) {
        const double end = i + 1 == size ? duration :
            analysis.beats[nearestBeat(analysis.beats, analysis.structures[i+1].start)];
        if (end <= start || end > duration) throw std::runtime_error("invalid section boundary");
        const auto label = analysis.structures.empty() ? "Full Sample" : analysis.structures[i].label;
        const int first = nearestBeat(analysis.beats, start);
        const int last = nearestBeat(analysis.beats, end);
        const int boundary = i+1 == size && end-analysis.beats.back() > .075 ? last+1 : last;
        auto timing = timeStretch ? sectionPulses(analysis, start, end, first, boundary) : std::vector<SectionPulse>{};
        if (!timing.empty()) {
            append(end, boundary - first, label);
            result.back().timing = std::move(timing);
            continue;
        }
        const int detected = last - first;
        const double expected = (end - start) / period;
        int count = std::max(1, static_cast<int>(std::lround(expected / meter))) * meter;
        if (analysis.beats[first] == start && analysis.beats[last] == end &&
            detected > 0 && detected % meter == 0) {
            if (std::abs(detected - expected) < .10 * expected) count = detected;
            // A proven local tempo can disagree with the main tempo. Preserve
            // its actual pulse count only for a complete, stretchable phrase
            // that also fits whole bars on the unchanged destination grid.
            if (timeStretch && analysis.pulseRegions.size() > 1 &&
                std::abs(detected / expected - 1.) <= .25) {
                for (const auto& region : analysis.pulseRegions) {
                    if (region.start != start || region.pulses < 2 || detected % region.pulses ||
                        (region.supportingBars+1) * region.pulses < detected ||
                        std::abs((end-start)*region.bpm/60. - detected) > .25) continue;
                    count = detected;
                    break;
                }
            }
        }
        while (count > capacity) {
            // A physical bank limit is the only reason to divide a single
            // musical section. Require a real beat near the intended cut.
            const int part = (count / meter / 2) * meter;
            const int length = std::min(capacity, part);
            const double target = start + (end - start) * length / count;
            const double cut = analysis.beats[nearestBeat(analysis.beats, target)];
            if (cut <= start || cut >= end || std::abs(cut - target) > period)
                throw std::runtime_error("no reliable boundary within 512 beat section limit");
            append(cut, length, label);
            count -= length;
        }
        append(end, count, label);
    }
    return result;
}

} // namespace jamtaster::native
