#include "Jiang.hpp"

#include "fft.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace jamtaster::native {
namespace {

using Clock = std::chrono::steady_clock;
constexpr int rate = 22050;
constexpr int hop = 512;
constexpr int bins = 252;
constexpr int heads = 100; // 73 triads, 13 bass classes and 4/4/3/3 extension classes
constexpr int window = 1000;
constexpr double step = double(hop) / rate;

double elapsed(Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

// Fourier transform of a centred, unit-area Hann window, in cycles.
// The limit at +/-1 is 1/2.
double hannResponse(double x)
{
    if (std::abs(x) < 1.e-8) return 1;
    if (std::abs(std::abs(x)-1) < 1.e-8) return .5;
    const double angle = std::numbers::pi * x;
    return std::sin(angle) / (angle * (1 - x*x));
}

// Approximate the training hybrid CQT. The network crops 18 bins from
// either side of the eight-octave F#0 spectrum (288 bins), leaving seven octaves from C1.
// Downsample once per octave to keep the long wavelets inexpensive.
Matrix spectrum(std::vector<float> audio)
{
    constexpr int size = 1024;
    constexpr double c1 = 32.70319566257483;
    const double ratio = std::exp2(2./36);
    const double cycles = (ratio+1)/(ratio-1);
    const auto rows = 1 + audio.size()/hop;
    Matrix features{rows, bins, std::vector<float>(rows*bins)};
    signalsmith::linear::SimpleFFT<float> fft(size);
    std::array<std::complex<float>,size> time{}, frequency{};
    std::array<float,size> hann{};
    for (int i = 0; i < size; ++i)
        hann[i] = float(.5 - .5*std::cos(2*std::numbers::pi*i/size));

    struct Kernel {
        int column, first;
        std::vector<float> weights;
    };
    int column = bins-1;
    for (int band = -1; column >= 0; ++band) {
        const bool magnitudeOnly = band < 0;
        const int factor = 1 << std::max(0, band);
        if (band > 0) audio = halfRate(audio);
        std::vector<Kernel> filters;
        for (; column >= 0; --column) {
            const double hz = c1 * std::exp2(column / 36.);
            const double length = cycles * rate / hz;
            if (length > (magnitudeOnly ? hop : size*factor)) break;
            const double centre = hz * size * factor / rate;
            const double width = size * factor / length;
            const double gain = magnitudeOnly ? length / (size*std::sqrt(double(size))) :
                                               std::sqrt(length) / size;
            Kernel filter{column, std::max(0,int(std::ceil(centre-5*width))), {}};
            for (int k = filter.first; k <= size/2 && k <= centre+5*width; ++k) {
                const double weight = gain * hannResponse((k-centre)/width);
                filter.weights.push_back(float(magnitudeOnly ? std::abs(weight) : weight));
            }
            filters.push_back(std::move(filter));
        }
        for (std::size_t frame = 0; frame < rows; ++frame) {
            const auto centre = frame*(hop/factor);
            for (int i = 0; i < size; ++i) {
                const auto j = centre + i - size/2;
                const float sample = j < audio.size() ? audio[j] : 0;
                time[(i+size/2)%size] = magnitudeOnly ? sample*hann[i] : sample;
            }
            fft.fft(time.data(), frequency.data());
            if (magnitudeOnly)
                for (int k = 0; k <= size/2; ++k) frequency[k] = std::abs(frequency[k]);
            for (const auto& filter : filters) {
                std::complex<float> sum{};
                int k = filter.first;
                for (float weight : filter.weights) sum += weight*frequency[k++];
                features.at(frame,filter.column) = std::abs(sum);
            }
        }
    }
    return features;
}

// Existing voicing and beat-chroma routines use a log scale, two bins per
// semitone and a 2048-sample hop. Reuse the same audio transform.
Matrix chromaInput(const Matrix& cqt)
{
    const auto rows = (cqt.rows+3)/4;
    Matrix output{rows, 144, std::vector<float>(rows*144)};
    for (std::size_t t = 0; t < rows; ++t) {
        for (int k = 0; k < 144; ++k) {
            const int bin = 3*k/2;
            float value = cqt.at(4*t,bin);
            if (k%2) value = .5F*(value + cqt.at(4*t,bin+1));
            output.at(t,k) = std::log(value+1.e-6F);
        }
    }
    return output;
}

// Music X Lab's extended dictionary and sequence decoder, adapted to
// Jam2 chord names. See MODEL_NOTICES.md. Bass is a semitone offset.
struct Quality {
    const char* suffix;
    int triad, bass, seventh, ninth, eleventh, thirteenth;
};
constexpr Quality dictionary[] = {
    {"",1,5}, {"",1,2}, {"7sus4",25,0,2}, {"sus2",37}, {"sus4",25},
    {"13",1,0,2,1,1,1}, {"11",1,0,2,1,1}, {"m9",13,0,2,1},
    {"9",1,0,2,1}, {"maj9",1,0,1,1}, {"dim7",49,0,3},
    {"m7b5",49,0,2}, {"m7",13,0,2}, {"7",1,0,2}, {"maj7",1,0,1},
    {"m6",13,0,0,0,0,1}, {"6",1,0,0,0,0,1}, {"m",13,7},
    {"m",13,3}, {"",1,7}, {"",1,4}, {"dim",49}, {"aug",61}, {"m",13}, {"",1}
};
constexpr int states = 1 + 12*std::size(dictionary);
struct State {
    std::string label;
    int triad, bass, seventh, ninth, eleventh, thirteenth;
};
const auto& vocabulary()
{
    static const auto table = [] {
        constexpr const char* names[]{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
        std::array<State, states> result{};
        result[0] = {"N",0,73};
        int i = 1;
        for (const auto& q : dictionary) {
            for (int root = 0; root < 12; ++root) {
                const int bass = (root+q.bass)%12;
                // Jam2 reads C#11 as C with a raised eleventh. Use flats
                // for the black keys when spelling dominant elevenths.
                constexpr const char* flats[]{"C","Db","D","Eb","E","F","Gb","G","Ab","A","Bb","B"};
                std::string name = std::string(q.eleventh && !q.thirteenth ? flats[root] : names[root]) + q.suffix;
                if (q.bass) name += std::string("/") + names[bass];
                result[i++] = {name,q.triad+root,74+bass,86+q.seventh,90+q.ninth,
                               94+q.eleventh,97+q.thirteenth};
            }
        }
        return result;
    }();
    return table;
}

} // namespace

Jiang::Jiang(const std::filesystem::path& path, int threads, Acceleration* acceleration)
    : model_(path, threads, acceleration, Network::Jiang) {}

JiangPrediction Jiang::predict(const AudioBuffer& audio, Matrix* chromaFeatures)
{
    if (audio.sampleRate <= 0 || audio.channels <= 0 || !audio.frames() ||
        audio.samples.size()%audio.channels)
        throw std::invalid_argument("Invalid audio for Jiang");
    auto started = Clock::now();
    JiangPrediction result;
    result.duration = double(audio.frames())/audio.sampleRate;
    const auto features = spectrum(audio.sampleRate == 44100 ? halfRate(audio.mono()) :
                                   resampleSinc(audio.mono(),audio.sampleRate,rate));
    if (chromaFeatures) *chromaFeatures = chromaInput(features);
    result.preprocessingSeconds = elapsed(started);
    started = Clock::now();
    const auto n = features.rows;
    result.probabilities = Matrix{n,heads,std::vector<float>(n*heads)};
    std::vector<float> input(window*bins);
    // Keep context on both sides of internal seams. Mirror short excerpts
    // instead of changing the instance normalization with trailing silence.
    for (std::size_t first = 0; first < n;) {
        const auto start = std::min(first > 100 ? first-100 : 0, n > window ? n-window : 0);
        const auto stop = start+window >= n ? n : start+window-100;
        for (int t = 0; t < window; ++t) {
            const auto frame = start+t;
            const auto mirrored = frame % (2*n);
            const auto source = mirrored < n ? mirrored : 2*n-1-mirrored;
            std::copy_n(features.values.data()+source*bins,bins,input.data()+t*bins);
        }
        const auto output = model_.run(input,{1,window,bins});
        if (output.size()!=1 || output[0].shape != std::vector<std::int64_t>{window,heads} ||
            output[0].name!="probabilities")
            throw std::runtime_error("Invalid Jiang output");
        std::copy_n(output[0].values.data()+(first-start)*heads,(stop-first)*heads,
                    result.probabilities.values.data()+first*heads);
        first = stop;
    }
    result.inferenceSeconds = elapsed(started);
    return result;
}

ChordAnalysis Jiang::decode(const JiangPrediction& prediction)
{
    const auto started = Clock::now();
    const auto& matrix = prediction.probabilities;
    const auto n = matrix.rows;
    if (matrix.columns!=heads || !n || n!=matrix.values.size()/heads || matrix.values.size()%heads ||
        !std::isfinite(prediction.duration) || prediction.duration<=0)
        throw std::invalid_argument("Invalid Jiang prediction");
    const auto& table = vocabulary();
    double strength = 0, voiced = 0, sevenths = 0;
    for (std::size_t t = 0; t < n; ++t) {
        const float* p = matrix.values.data()+t*heads;
        if (!std::all_of(p,p+heads,[](float v){return v >= 0 && v <= 1.00001F;}))
            throw std::runtime_error("Invalid Jiang probability");
        strength += *std::max_element(p,p+73);
        voiced += 1-p[0];
        sevenths += (1-p[0])*(1-p[86]);
    }
    // Uncertain, fast harmony gets a lower change cost. Estimate the
    // prevalence of sevenths independently of the root and the style.
    const float cost = 25.F*std::clamp(float(2*(strength/n-.25)),.35F,1.25F);
    const float extension = std::clamp(float(4*(sevenths/std::max(1.,voiced)-.35)),-.45F,1.2F);
    const auto observations = [&](std::size_t t, auto& values) {
        std::array<float,heads> logp;
        for (int j = 0; j < heads; ++j)
            logp[j] = std::log(std::max(1.e-12F,matrix.at(t,j)));
        // N only has two heads. Offset the missing extension terms when
        // silence is ambiguous, retaining clear no-chord observations.
        values[0] = logp[0]+logp[73] - (matrix.at(t,0)<.95F ? 2.F : 0.F);
        for (int i = 1; i < states; ++i) {
            const auto& s = table[i];
            values[i] = logp[s.triad]+logp[s.bass]+logp[s.seventh]+logp[s.ninth]+
                logp[s.eleventh]+logp[s.thirteenth]+(s.seventh>86 ? extension : 0.F);
        }
    };
    // All changes cost the same within a recording, so one bit per
    // state suffices to reconstruct the path from the frame winners.
    std::vector<std::bitset<states>> stay(n);
    std::vector<int> path(n);
    std::array<float,states> score{}, values{};
    for (std::size_t t = 0; t < n; ++t) {
        observations(t, values);
        const float best = t ? score[path[t-1]] : 0;
        for (int i = 0; i < states; ++i) {
            const float same = score[i]-best;
            stay[t][i] = same > -cost;
            score[i] = std::max(same,-cost)+values[i];
        }
        path[t] = int(std::max_element(score.begin(),score.end())-score.begin());
    }
    for (auto t = n-1; t > 0; --t)
        if (stay[t][path[t]]) path[t-1] = path[t];

    ChordAnalysis result;
    result.featureFrames = n;
    result.preprocessingSeconds = prediction.preprocessingSeconds;
    result.inferenceSeconds = prediction.inferenceSeconds;
    for (std::size_t first = 0; first < n;) {
        std::size_t stop = first+1;
        while (stop<n && path[stop]==path[first]) ++stop;
        const double end = stop==n ? prediction.duration : std::min(prediction.duration,stop*step);
        if (first*step < end) {
            // Compare complete voicings over the event, independent of
            // the transition penalty. Recompute to avoid a dense lattice.
            score.fill(0);
            for (auto t = first; t < stop; ++t) {
                observations(t,values);
                for (int i = 0; i < states; ++i) score[i] += values[i];
            }
            const int winner = path[first];
            const float total = score[winner];
            score[winner] = -std::numeric_limits<float>::infinity();
            const auto other = int(std::max_element(score.begin(),score.end())-score.begin());
            result.chords.push_back({first*step,end,table[winner].label,
                (total-score[other])/float(stop-first),table[other].label});
        }
        first = stop;
    }
    result.postprocessingSeconds = elapsed(started);
    return result;
}

} // namespace jamtaster::native
