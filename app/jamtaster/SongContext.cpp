#include "SongContext.hpp"
#include "../ChordVocabulary.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <utility>

namespace jamtaster::native {
namespace {

template<size_t N>
double dot(const std::array<double,N>& a, const std::array<double,N>& b)
{
    return std::inner_product(a.begin(), a.end(), b.begin(), 0.);
}

double nearest(const std::vector<double>& times, double t)
{
    const auto it = std::lower_bound(times.begin(), times.end(), t);
    if (it == times.begin()) return *it;
    if (it == times.end() || t-it[-1] < *it-t) return it[-1];
    return *it;
}

using Frame = std::array<double,3>;
using Levels = std::vector<Frame>;
constexpr int rate = 25;

Levels levels(const std::map<std::string,AudioBuffer>& stems, double duration)
{
    Levels result(static_cast<size_t>(duration*rate));
    int channel = 0;
    for (const auto* name : {"drums","other","bass"}) {
        const auto it = stems.find(name);
        if (it == stems.end()) return {};
        const auto& audio = it->second;
        if (audio.channels <= 0 || audio.sampleRate < rate) return {};
        result.resize(std::min(result.size(), audio.frames()*rate/audio.sampleRate));
        for (size_t j = 0; j < result.size(); ++j) {
            const auto first = j*audio.sampleRate/rate, last = (j+1)*audio.sampleRate/rate;
            double sum = 0;
            for (auto k = first; k < last; ++k) {
                double sample = 0;
                for (int c = 0; c < audio.channels; ++c)
                    sample += audio.samples[k*audio.channels+c];
                sum += sample*sample;
            }
            result[j][channel] = std::log(.002+std::sqrt(sum/(last-first))/audio.channels);
        }
        ++channel;
    }
    return result;
}

// Compare relative instrument balance and dynamics, ignoring overall gain.
double contrast(const Levels& levels, double time)
{
    constexpr int width = rate*10;
    const int at = std::lround(time*rate);
    if (at < width || at+width > static_cast<int>(levels.size())) return 0;
    auto describe = [&](int first) {
        std::array<double,6> x{};
        for (int c = 0; c < 3; ++c) {
            for (int j = first; j < first+width; ++j) {
                const double v = levels[j][c];
                x[c] += v/width;
                x[c+3] += v*v/width;
            }
            x[c+3] = std::sqrt(std::max(0., x[c+3]-x[c]*x[c]));
        }
        const double mean = (x[0]+x[1]+x[2])/3;
        for (int c = 0; c < 3; ++c) x[c] -= mean;
        return x;
    };
    auto x = describe(at-width);
    const auto y = describe(at);
    for (size_t j = 0; j < x.size(); ++j) x[j] -= y[j];
    return std::sqrt(dot(x,x));
}

struct Return {
    int first, end, lag;
    double similarity;
    double score() const { return (end-first)*(similarity-.8); }
};

// Find the strongest continuous match on each diagonal without storing
// a song-by-song matrix. Local centering removes slow changes of level.
std::vector<Return> returns(const Levels& f)
{
    const int n = static_cast<int>(f.size());
    Levels z(n);
    std::vector<double> power(n);
    for (int j = 0; j < n; ++j) {
        const int lo = std::max(0,j-12), hi = std::min(n,j+13);
        z[j] = f[j];
        for (int k = lo; k < hi; ++k)
            for (int c = 0; c < 3; ++c) z[j][c] -= f[k][c]/(hi-lo);
        power[j] = dot(z[j],z[j]);
    }
    constexpr int minLength = rate*12;
    std::vector<Return> matches;
    for (int lag = minLength*2; lag <= std::min(n-minLength,rate*600); ++lag) {
        int start = 0;
        Return best{};
        double sum = 0, weight = 0, peak = 2, whole = 0, energy = 0;
        for (int j = 0; j < n-lag; ++j) {
            const double w = (power[j]+power[j+lag])*.5;
            const double xy = dot(z[j],z[j+lag]);
            whole += xy;
            energy += w;
            sum += xy-.85*w;
            weight += w;
            if (sum <= 0) {
                sum = weight = 0;
                start = j+1;
            } else if (sum > peak) {
                best = {start,j+1,lag,.85+sum/weight};
                peak = sum;
            }
        }
        // A strongly periodic recording can have many coincidental
        // submatches. An edge-to-edge return can instead recover a
        // weak pickup before (or tail after) the best local match.
        if (lag*2 <= n && energy>2 && whole>.90*energy) return {};
        if (2*lag-n>=minLength && energy>2 && whole>.8*energy && best.similarity>=.89)
            best = {0,n-lag,lag,best.similarity};
        const int length = best.end-best.first;
        if (length < minLength || lag-length < minLength-10 || best.similarity < .89) continue;
        // A loop repeated three times has no contrasting middle passage.
        bool loop = false;
        for (int shift = lag/2-1; shift <= lag/2+1; ++shift) {
            double xy = 0, xx = 0;
            for (int j = best.first; j < best.end; ++j) {
                xy += dot(z[j],z[j+shift]);
                xx += (power[j]+power[j+shift])*.5;
            }
            if (xy > .75*xx) loop = true;
        }
        if (!loop) matches.push_back(best);
    }
    std::sort(matches.begin(), matches.end(), [](auto& a, auto& b){ return a.score()>b.score(); });
    return matches;
}

std::vector<double> returnBoundaries(const Analysis& a, const Levels& f, double duration)
{
    std::vector<double> cuts;
    std::vector<Return> used;
    for (const auto& m : returns(f)) {
        if (std::any_of(used.begin(),used.end(),[&](const Return& r) {
            return std::abs(r.lag-m.lag)<rate ||
                (std::min(m.end,r.end)-std::max(m.first,r.first) > std::min(m.end-m.first,r.end-r.first)/2 &&
                std::min(m.end+m.lag,r.end+r.lag)-std::max(m.first+m.lag,r.first+r.lag) >
                    std::min(m.end-m.first,r.end-r.first)/2);
        })) continue;
        used.push_back(m);
        const double start = nearest(a.downbeats,m.first/double(rate));
        const double end = nearest(a.downbeats,m.end/double(rate));
        const double back = nearest(a.downbeats,(m.first+m.lag)/double(rate));
        if (back-end < 12 || end < 12 || duration-back < 12) continue;
        if (start>=3 && end-start<20) continue;
        const auto add = [&](double t) {
            if (std::none_of(cuts.begin(), cuts.end(), [&](double other){return std::abs(other-t)<12;}))
                cuts.push_back(t);
        };
        const double exit = contrast(f,end), entry = contrast(f,back);
        if (exit >= .3 && entry >= .3 && (std::max(exit,entry)>=.5 || (m.similarity>=.93 && std::max(exit,entry)>=.4))) {
            if (start >= 12 && contrast(f,start) >= .4 && m.similarity >= .93) add(start);
            add(end);
            add(back);
        }
        if (used.size() >= 12) break;
    }
    std::sort(cuts.begin(),cuts.end());
    return cuts;
}

// For a proposed pulse train measure how much of the variation in the
// three envelopes repeats at the same position in a bar. Adjust for the
// extra parameters of longer meters. Compare whole bars only.
double grouping(const Levels& f, double start, double step, int count, int meter)
{
    double total = 0, explained = 0;
    for (int slot = 0; slot < 8; ++slot) {
        Frame all{};
        std::array<Frame,7> groups{};
        for (int j = 0; j < count; ++j) {
            const auto idx = std::min(f.size()-1,static_cast<size_t>((start+(j+slot/8.)*step)*rate));
            const auto& x = f[idx];
            total += dot(x,x);
            for (int c = 0; c < 3; ++c) {
                groups[j%meter][c] += x[c];
                all[c] += x[c];
            }
        }
        total -= dot(all,all)/count;
        explained -= dot(all,all)/count;
        for (int k = 0; k < meter; ++k)
            explained += dot(groups[k],groups[k])/((count+meter-k-1)/meter);
    }
    return total > .01 ? 1-(1-explained/total)*(count-1)/(count-meter) : 0.;
}

struct Grid {
    double start, step;
    int count, meter;
    double score;
};

struct Attacks {
    std::vector<double> drum, bass;
};

double alignment(const std::vector<double>& attacks, double start, double end, double step)
{
    int count = 0, matched = 0;
    for (const auto time : attacks) {
        if (time < start-.07 || time >= end-.07) continue;
        ++count;
        if (std::abs(std::remainder(time-start,step)) <= .07) ++matched;
    }
    return count >= 8 ? double(matched)/count : 0;
}

std::vector<Grid> candidates(const Analysis& a, const Levels& f, const Attacks& hits,
    double start, double end)
{
    std::vector<Grid> options;
    if (end-start < 12 || end-start > 240) return options;
    const auto first = std::lower_bound(a.beats.begin(),a.beats.end(),start-.07);
    const int observed = static_cast<int>(std::lower_bound(first,a.beats.end(),end-.07)-first);
    if (observed < 16) return options;
    for (int count = std::max(18,observed/2-2); count <= std::min(512,observed*2+2); ++count) {
        const double step = (end-start)/count;
        if (step < .27 || step > 1.18) continue;
        int matched = 0;
        for (int j = 0; j < count; ++j) {
            const double t = start+j*step;
            if (std::abs(nearest(a.beats,t)-t) <= .07) ++matched;
        }
        const double recall = double(matched)/count, precision = double(matched)/observed;
        if (recall < .46 || precision < .46) continue;
        const double drum = alignment(hits.drum,start,end,step);
        const double bass = alignment(hits.bass,start,end,step);
        const double support = drum+bass;
        // Demand independent support for changing density. In a guitar
        // recording we can retain an observed pulse but cannot double it.
        if (recall < .8 && (support < 1.3 || precision < .73)) continue;
        if (precision < .8 && (support < .65 || recall < .79) && (precision < .73 || support < 1.6)) continue;
        if (recall+precision < 1.34) continue;
        int bars[8]{};
        double periodic[8]{};
        for (int meter : {2,3,4,5,7}) {
            for (int j = 0; j < count; j += meter) {
                const double t = start+j*step;
                if (std::abs(nearest(a.downbeats,t)-t) <= .07) ++bars[meter];
            }
            periodic[meter] = grouping(f,start,step,count,meter);
        }
        for (int meter : {2,3,4,5,7}) {
            if (count%meter || count/meter < 6) continue;
            const double agreement = double(bars[meter]*meter)/count;
            const double strength = periodic[meter];
            double competing = 0;
            for (int other : {2,3,4,5,7})
                if (other != meter) competing = std::max(competing,periodic[other]);
            const bool attacksAgree = support >= 1.6 && agreement >= .55 && strength>competing+.025;
            if (!attacksAgree && agreement < .82 && (strength < .08 || strength-competing < .045 || support < .65)) continue;
            if (agreement < .5 && strength < .12) continue;
            if (!attacksAgree && recall < .8 && strength < .045) continue;
            // Two and four often share the same backbeat. Require explicit
            // bar support before choosing the shorter interpretation.
            if (meter == 2 && (agreement < .9 || periodic[4] > strength+.025)) continue;
            const double score = recall+precision+.35*support+2*strength+.14*agreement;
            options.push_back({start,step,count,meter,score});
        }
    }
    return options;
}

// Give an ambiguous pulse count a second source of support only if
// another passage matches acoustically AND has a steady measured grid.
double corroboration(const Grid& g, const Analysis& a, const Levels& f,
    const std::vector<double>& cuts, double duration)
{
    const double length = g.step*g.count;
    // Fill missing pulses only. Borrowing the sparser reading in the
    // opposite direction swaps the two errors instead of resolving them.
    const auto local = std::lower_bound(a.beats.begin(),a.beats.end(),g.start+length-.07) -
        std::lower_bound(a.beats.begin(),a.beats.end(),g.start-.07);
    if (g.count <= local*1.25) return 0;
    for (size_t k = 0; k <= cuts.size(); ++k) {
        const double t = k ? cuts[k-1] : a.beats.front();
        const double end = k<cuts.size() ? cuts[k] : duration;
        if (std::abs(t-g.start)<length-.1 || std::abs(end-t-length)>.1) continue;
        const int offset = std::lround((t-g.start)*rate);
        double error = 0, power = 0;
        const int first = std::lround(g.start*rate);
        for (int j = first+1; j < first+int(length*rate)-2; ++j) {
            if (j+offset<1 || std::max(j,j+offset)>=static_cast<int>(f.size())) break;
            for (int c = 0; c < 3; ++c) {
                const double x = f[j][c]-f[j-1][c], y = f[j+offset][c]-f[j+offset-1][c];
                error += (x-y)*(x-y);
                power += x*x+y*y;
            }
        }
        if (power<1 || error>.25*power) continue;
        const auto count = [&](const std::vector<double>& times) {
            return std::lower_bound(times.begin(),times.end(),end-.07) -
                std::lower_bound(times.begin(),times.end(),t-.07);
        };
        if (std::abs(count(a.beats)-g.count)>1 || std::abs(count(a.downbeats)-g.count/g.meter)>1) continue;
        int matched = 0;
        for (int j = 0; j < g.count; ++j) {
            const double time = t+j*g.step;
            if (std::abs(nearest(a.beats,time)-time)<=.07) ++matched;
        }
        if (matched >= g.count*.9) return .75;
    }
    return 0;
}

// Keep several interpretations at each boundary until the next passage
// can disambiguate them. Never splice just the successful parts of a path.
std::vector<Grid> rhythmPath(const Analysis& a, const Levels& f,
    const std::vector<double>& cuts, double duration)
{
    if (a.beats.front() > .07 || a.downbeats.front() > .07 || cuts.empty() || cuts.size()>10) return {};
    Attacks hits;
    for (const auto& hit : a.drums)
        if (hit.provenance == "detected" && (hit.lane=="Kick" || hit.lane=="Snare"))
            hits.drum.push_back(hit.time);
    for (const auto& note : a.bass) hits.bass.push_back(note.start);
    struct Path {
        std::vector<Grid> grids;
        double score = 0;
    };
    std::vector<Path> paths(1);
    for (size_t j = 0; j <= cuts.size(); ++j) {
        const double end = j < cuts.size() ? cuts[j] : duration;
        const auto choices = candidates(a,f,hits,j ? cuts[j-1] : a.beats.front(),end);
        std::vector<Path> next;
        for (const auto& option : choices) {
            Path best;
            const double bonus = choices.size()>1 ? corroboration(option,a,f,cuts,duration) : 0;
            for (const auto& path : paths) {
                double score = path.score + option.score + bonus;
                if (j) {
                    const auto& previous = path.grids.back();
                    if (previous.meter != option.meter) score -= .08;
                    const double ratio = std::max(previous.step/option.step,option.step/previous.step);
                    if (ratio>1.08) score -= ratio>1.6 ? .22 : .08;
                }
                if (score > best.score) {
                    best = path;
                    best.score = score;
                    best.grids.push_back(option);
                }
            }
            next.push_back(std::move(best));
        }
        if (next.empty()) return {};
        paths = std::move(next);
    }
    return std::max_element(paths.begin(),paths.end(),[](const Path& x,const Path& y){
        return x.score<y.score;
    })->grids;
}

int applyPath(Analysis& a, const std::vector<Grid>& path, double duration)
{
    std::vector<double> beats, bars;
    int changed = 0;
    for (const auto& g : path) {
        const double end = g.start+g.step*g.count;
        const auto count = [&](const std::vector<double>& times) {
            return std::lower_bound(times.begin(),times.end(),end-.07) -
                std::lower_bound(times.begin(),times.end(),g.start-.07);
        };
        bool different = count(a.beats)!=g.count || count(a.downbeats)!=g.count/g.meter;
        for (int j = 0; j < g.count; ++j) {
            const double t = g.start+j*g.step;
            const double measured = nearest(a.beats,t);
            beats.push_back(std::abs(measured-t) <= .045 ? measured : t);
            if (j%g.meter == 0) {
                if (std::abs(nearest(a.downbeats,t)-t) > .07) different = true;
                bars.push_back(beats.back());
            }
        }
        if (different) ++changed;
    }
    if (!changed) return 0;
    if (std::abs(a.beats.back()-duration) <= .07) {
        beats.push_back(a.beats.back());
        if (std::abs(a.downbeats.back()-a.beats.back()) < .07) bars.push_back(a.beats.back());
    }
    const auto regions = pulseRegions(beats,bars);
    if (regions.empty()) return 0;
    // A proposed meter must survive the normal complete-bar checks.
    // Reject paths that would silently leave a passage unsupported.
    for (const auto& g : path) {
        auto it = std::upper_bound(regions.begin(),regions.end(),g.start+.07,
            [](double t,const PulseRegion& r){return t<r.start;});
        if (it==regions.begin() || it[-1].pulses!=g.meter ||
            std::abs(it[-1].bpm*g.step/60.-1)>.08) return 0;
    }
    a.beats = std::move(beats);
    a.downbeats = std::move(bars);
    a.detectedBpm = estimateBpm(a.beats);
    a.bpm = std::round(a.detectedBpm);
    a.beatsPerBar = inferMeter(a.beats,a.downbeats,a.beatsPerBar);
    a.pulseRegions = regions;
    a.warnings.emplace_back("Full analysis revised the pulse grid using repeated passages and instrument attacks.");
    return changed;
}

using Profile = std::array<double,12>;
void normalize(Profile& values)
{
    const double norm = std::sqrt(dot(values,values));
    if (norm > 1e-8) for (double& v : values) v /= norm;
}

struct Fingerprint {
    Profile pitch{}, bass{}, percussion{};
    int chord = -1;
};

std::vector<Fingerprint> fingerprints(const Analysis& a)
{
    std::vector<Fingerprint> data;
    size_t chord = 0, note = 0, hit = 0;
    for (const auto& window : a.chordEvidence) {
        if (window.end <= window.start) return {};
        Fingerprint x;
        x.pitch = window.profile;
        const double mean = std::accumulate(x.pitch.begin(),x.pitch.end(),0.)/12;
        for (double& v : x.pitch) v -= mean;
        normalize(x.pitch);
        const double mid = (window.start+window.end)/2;
        while (chord < a.chords.size() && a.chords[chord].end < mid) ++chord;
        if (chord < a.chords.size() && a.chords[chord].start <= mid) x.chord = static_cast<int>(chord);
        while (note < a.bass.size() && a.bass[note].end <= window.start) ++note;
        for (size_t k = note; k < a.bass.size() && a.bass[k].start < window.end; ++k) {
            const auto& n = a.bass[k];
            if (n.midi >= 0) x.bass[n.midi%12] += std::max(0.,std::min(n.end,window.end)-std::max(n.start,window.start));
        }
        while (hit < a.drums.size() && a.drums[hit].time <= window.end) {
            const auto& h = a.drums[hit++];
            if (h.time < window.start || h.provenance != "detected") continue;
            const int lane = h.lane=="Kick" ? 0 : h.lane=="Snare" ? 1 : 2;
            const int slot = std::lround(4*(h.time-window.start)/(window.end-window.start))%4;
            ++x.percussion[lane*4+slot];
        }
        normalize(x.bass);
        normalize(x.percussion);
        data.push_back(x);
    }
    return data;
}

struct Votes {
    double weight = 0, peak = 0;
    int last = -1, count = 0, position = 0;
};

// A repeated riff can clarify a weak quality. Do not borrow another
// root or inversion, erase a clearly heard extension or fill silence.
bool supported(const std::string& old, const std::string& proposed, const Profile& p, double bass)
{
    const int root = chordRoot(proposed);
    if (root < 0 || old == proposed) return false;
    if (old == "-") return bass >= .65 && p[root] >= .12 && p[(root+7)%12] >= .07;
    if (root != chordRoot(old)) return false;
    const auto oldQuality = old.substr(jam2::harmony::rootLength(old));
    const auto quality = proposed.substr(jam2::harmony::rootLength(proposed));
    if (oldQuality=="7" || oldQuality=="m7")
        return quality+"7" == oldQuality && p[(root+10)%12] < .08;
    if (!((oldQuality=="m" && quality.empty()) || (oldQuality.empty() && quality=="m"))) return false;
    const double minor = p[(root+3)%12], major = p[(root+4)%12];
    return quality=="m" ? minor+.02 >= major : major+.02 >= minor;
}
} // namespace

int reviewRepeatedChords(Analysis& a)
{
    if (a.chordEvidence.size()<32 || a.chords.size()<3 || a.chordEvidence.back().end<30 ||
        (!a.downbeats.empty() && a.downbeats.size()<12)) return 0;
    const auto data = fingerprints(a);
    const int n = static_cast<int>(data.size());
    struct Span {
        int windows = 0;
        Profile pitch{}, bass{};
        std::map<std::string,int> proposals;
    };
    std::vector<Span> spans(a.chords.size());
    std::vector<std::string> labels;
    for (const auto& c : a.chords) labels.push_back(c.label.substr(0,jam2::harmony::bassSeparator(c.label)));
    for (int j = 0; j < n; ++j) {
        const int source = data[j].chord;
        if (source < 0 || a.chords[source].confidence > .8) continue;
        auto& span = spans[source];
        ++span.windows;
        for (int k = 0; k < 12; ++k) {
            span.pitch[k] += a.chordEvidence[j].profile[k];
            span.bass[k] += data[j].bass[k];
        }
        std::map<std::string,Votes> votes;
        for (int k = std::max(0,j-2048); k < std::min(n,j+2049); ++k) {
            const int other = data[k].chord;
            if (std::abs(j-k)<=8 || other<0 || other==source || labels[other]=="-" ||
                dot(data[j].pitch,data[k].pitch)<.65) continue;
            const int lo = std::max({-4,-j,-k}), hi = std::min({4,n-1-j,n-1-k});
            double similarity = 0;
            for (int offset = lo; offset <= hi; ++offset) {
                const auto& x = data[j+offset];
                const auto& y = data[k+offset];
                similarity += .65*dot(x.pitch,y.pitch)+.2*dot(x.bass,y.bass)+.15*dot(x.percussion,y.percussion);
            }
            similarity /= hi-lo+1;
            if (similarity < .8) continue;
            auto& v = votes[labels[other]];
            if (v.last == other || (v.count>0 && k-v.position<=8)) continue;
            v.position = k;
            v.last = other;
            ++v.count;
            const double confidence = a.chords[other].confidence;
            v.weight += similarity*(.6+std::clamp(confidence,0.,1.));
            v.peak = std::max(v.peak,confidence);
        }
        const auto best = std::max_element(votes.begin(),votes.end(),[](auto& x,auto& y) {
            return x.second.weight < y.second.weight;
        });
        if (best != votes.end() && best->second.count>=2 && best->second.peak>=a.chords[source].confidence+.4)
            ++span.proposals[best->first];
    }
    int changes = 0;
    for (size_t j = 0; j < spans.size(); ++j) {
        auto& s = spans[j];
        if (s.windows < 2) continue;
        for (double& v : s.pitch) v /= s.windows;
        for (const auto& [label,count] : s.proposals) {
            if (count*2 <= s.windows) continue;
            const auto root = chordRoot(label);
            if (root<0 || !supported(labels[j],label,s.pitch,s.bass[root]/s.windows)) continue;
            auto& c = a.chords[j];
            c.alternative = c.label;
            c.label = label+c.label.substr(labels[j].size());
            ++changes;
        }
    }
    return changes;
}

// A sustained tempo transition can also mark a non-returning passage.
// Locate the separating bar by checking both flanks against measured beats.
static std::vector<double> tempoBoundaries(const Analysis& a, double duration, const Levels& f)
{
    if (a.pulseRegions.size()<3 || a.pulseRegions.size()>11 || a.pulseRegions.front().start>.07) return {};
    std::vector<double> cuts;
    for (size_t j = 1; j < a.pulseRegions.size(); ++j) {
        const auto& left = a.pulseRegions[j-1];
        const auto& right = a.pulseRegions[j];
        if (left.bpm<=0 || right.bpm<=0 || std::abs(left.bpm/right.bpm-1)<.12) continue;
        double best = 0, at = 0;
        for (double t : a.downbeats) {
            if (std::abs(t-right.start)>14 || t < (cuts.empty()?0:cuts.back())+14 || duration-t<14) continue;
            double score = 0;
            for (int k = 1; k <= 16; ++k) {
                for (double p : {t-k*60./left.bpm,t+k*60./right.bpm})
                    score += std::max(0.,1-std::abs(nearest(a.beats,p)-p)/.09);
            }
            score += 2*std::min(1.,contrast(f,t));
            if (score > best) {
                best = score;
                at = t;
            }
        }
        if (best>=18) cuts.push_back(at);
    }
    return cuts;
}

SongReview reviewSong(Analysis& a, double duration, const std::map<std::string,AudioBuffer>& stems)
{
    SongReview review;
    if (!(duration>=48 && duration<=1800) || a.beats.size()<32 || a.downbeats.size()<12 ||
        a.beats.front()<0 || a.beats.back()>duration+.07 || a.downbeats.front()<0 ||
        a.downbeats.back()>duration+.07 || !std::is_sorted(a.beats.begin(),a.beats.end()) || !std::is_sorted(a.downbeats.begin(),a.downbeats.end()))
        return review;
    const auto f = levels(stems,duration);
    if (f.size()+1 < static_cast<size_t>(duration*rate)) return review;
    review.boundaries = returnBoundaries(a,f,duration);
    if (!a.allowTimingMap) return review;
    if (review.boundaries.empty()) {
        const auto cuts = tempoBoundaries(a,duration,f);
        const auto path = rhythmPath(a,f,cuts,duration);
        if (path.size()>=3) {
            review.boundaries = cuts;
            review.rhythmChanges = applyPath(a,path,duration);
        }
    } else {
        review.rhythmChanges = applyPath(a,rhythmPath(a,f,review.boundaries,duration),duration);
    }
    return review;
}

void applyReturnBoundaries(Analysis& a, const std::vector<double>& boundaries, double duration)
{
    // Keep the stricter short-form policy in inferSongSections. A return
    // can still help the pulse decision without creating another bank.
    if (boundaries.empty() || a.structures.empty() || a.beatsPerBar<=0 ||
        a.beats.size()<=1+32*static_cast<size_t>(a.beatsPerBar) || a.downbeats.size()<24) return;
    std::vector<double> cuts;
    for (size_t k = 1; k < a.structures.size(); ++k) cuts.push_back(a.structures[k].start);
    for (double t : boundaries) {
        if (t<12 || duration-t<12) continue;
        const auto bar = [&](double v) {
            return std::lower_bound(a.downbeats.begin(),a.downbeats.end(),v-.07)-a.downbeats.begin();
        };
        // At slow tempos one bar can exceed the time tolerance. A
        // contrast peak on the adjacent measured bar is the same cut.
        const auto nearby = std::find_if(cuts.begin(),cuts.end(),[&](double v) {
            return std::abs(t-v)<=2.1 || (std::abs(bar(t)-bar(v))==1 &&
                std::abs(nearest(a.downbeats,t)-t)<=.07 && std::abs(nearest(a.downbeats,v)-v)<=.07);
        });
        if (std::any_of(cuts.begin(),cuts.end(),[&](double v){
            return (nearby==cuts.end() || v!=*nearby) && (std::abs(t-v)<12 || std::abs(bar(t)-bar(v))<8);
        })) continue;
        if (nearby!=cuts.end()) *nearby = t;
        else if (cuts.size()<10) cuts.push_back(t);
    }
    std::sort(cuts.begin(),cuts.end());
    cuts.push_back(duration);
    a.structures.clear();
    for (size_t k = 0; k < cuts.size(); ++k)
        a.structures.push_back({k ? cuts[k-1] : 0.,cuts[k],"Section "+std::string(1,static_cast<char>('A'+k)),0.});
}

} // namespace jamtaster::native
