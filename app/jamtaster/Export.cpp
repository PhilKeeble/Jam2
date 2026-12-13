#include "Export.hpp"

#include "FileSystem.hpp"
#include "Hash.hpp"
#include "Postprocess.hpp"
#include "Wav.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cmath>
#include <fstream>
#include <regex>
#include <set>
#include <stdexcept>
#include <tuple>

namespace jamtaster::native {
namespace {

void writeText(const std::filesystem::path& path, const std::string& value)
{
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
    const auto partial = path.string() + ".partial";
    { std::ofstream output(filesystemIoPath(partial), std::ios::binary | std::ios::trunc); output << value << '\n';
      if (!output) throw std::runtime_error("could not write " + path.string()); }
    std::error_code ignored;
    std::filesystem::remove(filesystemIoPath(path), ignored);
    std::filesystem::rename(filesystemIoPath(partial), filesystemIoPath(path));
}

std::string stableId(const std::string& value)
{
    std::string raw = sha256(value).substr(0, 32);
    raw[12] = '5';
    raw[16] = "89ab"[static_cast<unsigned>(raw[16]) % 4U];
    return raw.substr(0,8)+"-"+raw.substr(8,4)+"-"+raw.substr(12,4)+"-"+
        raw.substr(16,4)+"-"+raw.substr(20,12);
}

Json emptyStep(const std::string& state="rest")
{
    Json item=Json::object(); item["state"]=state; item["value"]=""; item["velocity"]=88;
    item["articulation"]=""; item["voicing"]=""; return item;
}

Json strings(int count, const std::string& value="")
{
    Json result=Json::array(); for(int i=0;i<count;++i) result.push(value); return result;
}

Json timing(double bpm, int meter, bool inherits)
{
    Json result=Json::object(); result["version"]=1; result["inherits_bank_a"]=inherits;
    result["bpm"]=static_cast<int>(std::lround(bpm)); result["beats_per_bar"]=meter;
    result["beat_unit"]=4; result["tempo_pulse_units"]=1; result["division"]=1;
    const std::uint64_t mask=(1ULL<<std::min(63,meter))-1ULL;
    result["play_mask_low"]=std::to_string(mask); result["play_mask_high"]="0";
    result["accent_mask_low"]="1"; result["accent_mask_high"]="0"; return result;
}

Json sectionTiming(const Analysis& analysis, const SectionChoice* choice, bool inherit)
{
    if (!choice || choice->timing.empty())
        return timing(analysis.bpm, analysis.beatsPerBar, inherit);
    const auto& points = choice->timing;
    auto result = timing(points.front().bpm, points.front().pulses, false);
    if (points.size() == 1) return result;
    Json changes = Json::array();
    for (std::size_t i = 1; i < points.size(); ++i) {
        const auto& p = points[i];
        Json c = Json::object();
        c["bar"] = p.bar+1;
        c["bpm"] = p.bpm;
        c["beats_per_bar"] = p.pulses;
        c["beat_unit"] = 4;
        c["tempo_pulse_units"] = 1;
        c["accents"] = 1;
        changes.push(c);
    }
    result["version"] = 2;
    result["meter_changes"] = changes;
    return result;
}

char drumState(int velocity) { return velocity<=40?'g':velocity>=101?'a':'x'; }

struct SectionGrid {
    std::vector<double> source;
    std::vector<double> target;
    std::vector<int> anchors;

    double position(double time) const
    {
        if (time <= source.front()) return 0;
        if (time >= source.back()) return static_cast<double>(source.size()-1);
        const auto upper = std::upper_bound(source.begin(), source.end(), time);
        const auto i = static_cast<std::size_t>(upper - source.begin() - 1);
        return i + (time - source[i]) / (source[i+1] - source[i]);
    }
};

std::pair<Json,Json> drumPatterns(const Analysis& analysis, const SectionChoice& section,
    const SectionGrid& grid)
{
    static const std::array<std::string,10> lanes{"Kick","Snare","Closed HH","Open HH",
        "Ride","Crash","High Tom","Mid Tom","Floor Tom","Cross-stick / Rim"};
    const int division=analysis.drumDivision;
    std::vector<std::array<std::string,10>> patterns(static_cast<std::size_t>(section.beats));
    for(auto& row:patterns) for(auto& lane:row) lane.assign(static_cast<std::size_t>(division),'.');
    struct Value { DrumHit hit; };
    std::map<std::tuple<int,int,int>,Value> assigned;
    for(const auto& hit:analysis.drums) {
        if(hit.time<section.start||hit.time>=section.end) continue;
        const int global=static_cast<int>(std::lround(grid.position(hit.time)*division));
        const int beat=global/division, step=((global%division)+division)%division;
        const auto lane=std::find(lanes.begin(),lanes.end(),hit.lane);
        if(beat<0||beat>=section.beats||lane==lanes.end()) continue;
        const auto key=std::make_tuple(beat,static_cast<int>(lane-lanes.begin()),step);
        const auto found=assigned.find(key);
        if(found==assigned.end()||std::tie(hit.provenance,hit.confidence,hit.energyRatio)>
            std::tie(found->second.hit.provenance,found->second.hit.confidence,found->second.hit.energyRatio)) assigned[key]={hit};
    }
    for(const auto& [key,value]:assigned) patterns[std::get<0>(key)][std::get<1>(key)][std::get<2>(key)]=drumState(value.hit.velocity);
    Json result=Json::array(),diagnostics=Json::array();
    for(const auto& row:patterns) { Json item=Json::object(); item["division"]=division; Json values=Json::array();
        for(const auto& lane:row) values.push(lane); item["lanes"]=values; result.push(item); }
    for(const auto& [key,value]:assigned) {
        const int beat=std::get<0>(key),step=std::get<2>(key);
        const double quantized=std::lerp(grid.source[beat], grid.source[beat+1], step/static_cast<double>(division));
        Json item=Json::object();item["time"]=value.hit.time;item["lane"]=value.hit.lane;
        item["state"]=std::string(1,drumState(value.hit.velocity));item["velocity"]=value.hit.velocity;
        item["confidence"]=value.hit.confidence;item["energy_ratio"]=value.hit.energyRatio;
        item["provenance"]=value.hit.provenance;item["quantized_time"]=quantized;
        item["beat_index"] = beat;
        item["step_index"] = step;
        item["residual_ms"]=std::round((value.hit.time-quantized)*1000000.0)/1000.0;
        diagnostics.push(item);
    }
    return {result,diagnostics};
}

std::string midiName(int midi)
{
    static const std::array<const char*,12> names{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    return std::string(names[static_cast<std::size_t>((midi%12+12)%12)])+std::to_string(midi/12-1);
}

bool hasBeatAnchors(const Analysis& analysis, const SectionChoice& section)
{
    return section.firstBeat >= 0 && section.beats > 0 &&
        static_cast<std::size_t>(section.firstBeat) + section.beats < analysis.beats.size() &&
        analysis.beats[section.firstBeat] == section.start &&
        analysis.beats[section.firstBeat + section.beats] == section.end;
}

SectionGrid sectionGrid(const Analysis& analysis, const SectionChoice& section, bool stretch)
{
    if (section.beats < 1 || section.beats > 512 || section.end <= section.start ||
        !std::isfinite(section.start) || !std::isfinite(section.end) ||
        !std::isfinite(analysis.bpm) || analysis.bpm <= 0 || analysis.beatsPerBar <= 0)
        throw std::runtime_error("invalid export grid");
    SectionGrid grid;
    grid.anchors.push_back(0);
    const double length = section.end - section.start;
    const double pulse = stretch ? length / section.beats : 60. / analysis.bpm;
    for (int i = 0; i <= section.beats; ++i)
        grid.source.push_back(section.start + i * pulse);
    if (stretch) grid.source.back() = section.end;
    // Use the exact same piecewise map for samples, drums and notes. The
    // audio renderer only warps at bar boundaries. Inside each bar timing
    // stays proportional, preserving swing and anticipations.
    if (stretch && !section.timing.empty()) {
        // Only internal barlines index the beat vector. The validated
        // section endpoint can be the end of the recording itself.
        if (section.firstBeat < 0 || static_cast<std::size_t>(section.firstBeat) + section.beats > analysis.beats.size())
            throw std::runtime_error("missing local beat anchors");
        grid.target.resize(section.beats+1);
        int bar = 0, beat = 0;
        for (std::size_t i = 0; i < section.timing.size(); ++i) {
            const auto& p = section.timing[i];
            const int end = i+1 < section.timing.size() ? section.timing[i+1].beat : section.beats;
            if (p.beat != beat || p.bar != bar || p.bpm < 1 || p.bpm > 400 || p.pulses < 1 ||
                p.pulses > 16 || end <= beat || end > section.beats || (end-beat)%p.pulses)
                throw std::runtime_error("invalid local timing");
            const double offset = grid.target[beat];
            while (beat < end) {
                beat += p.pulses;
                ++bar;
                grid.anchors.push_back(beat);
                grid.target[beat] = offset + (beat-p.beat)*(60.0/p.bpm);
            }
        }
    } else if (stretch && hasBeatAnchors(analysis, section)) {
        std::vector<int> bars;
        bool needsWarp = false;
        for (int i = analysis.beatsPerBar; i < section.beats; i += analysis.beatsPerBar) {
            const double t = analysis.beats[section.firstBeat + i];
            if (std::abs(t - grid.source[i]) * 60. / (analysis.bpm * pulse) > .045) needsWarp = true;
            bars.push_back(i);
        }
        if (needsWarp) grid.anchors.insert(grid.anchors.end(), bars.begin(), bars.end());
    }
    if (grid.target.empty()) grid.anchors.push_back(section.beats);
    if (grid.anchors.size() > 2) {
        for (std::size_t j = 1; j < grid.anchors.size(); ++j) {
            const int first = grid.anchors[j-1], last = grid.anchors[j];
            const double start = first == 0 ? section.start : analysis.beats[section.firstBeat + first];
            const double end = last == section.beats ? section.end : analysis.beats[section.firstBeat + last];
            if (!(end > start)) throw std::runtime_error("unordered export anchors");
            for (int i = first; i <= last; ++i)
                grid.source[i] = std::lerp(start, end, double(i-first)/(last-first));
        }
    }
    return grid;
}

std::tuple<Json,Json,Json> musicalPatterns(const Analysis& analysis, const SectionChoice& section,
    const SectionGrid& grid)
{
    constexpr int division=4;
    const int total=section.beats*division;
    std::vector<const TimedLabel*> chords(static_cast<std::size_t>(total),nullptr);
    std::vector<const NoteEvent*> bass(static_cast<std::size_t>(total),nullptr);
    std::set<int> chordOnsets,bassOnsets;
    const auto& sourceBeats = grid.source;
    const auto position = [&](double time) { return grid.position(time) * division; };
    for(const auto& chord:analysis.chords) {
        if(chord.end<=section.start||chord.start>=std::min(section.end,sourceBeats.back())) continue;
        const int first=std::clamp(static_cast<int>(std::lround(position(std::max(chord.start,section.start)))),0,total-1);
        const int last=std::clamp(static_cast<int>(std::lround(position(std::min(chord.end,section.end)))),first+1,total);
        for(int cell=first;cell<last;++cell) if(!chords[cell]||chord.confidence>chords[cell]->confidence) chords[cell]=&chord;
        chordOnsets.insert(first);
    }
    for(const auto& note:analysis.bass) {
        if(note.end<=section.start||note.start>=std::min(section.end,sourceBeats.back())) continue;
        const int first=std::clamp(static_cast<int>(std::lround(position(std::max(note.start,section.start)))),0,total-1);
        const int last=std::clamp(static_cast<int>(std::lround(position(std::min(note.end,section.end)))),first+1,total);
        for(int cell=first;cell<last;++cell) if(!bass[cell]||note.midi<bass[cell]->midi) bass[cell]=&note;
        bassOnsets.insert(first);
    }
    Json patterns=Json::array(),legacy=Json::array(),diagnostics=Json::array(); std::string previousChord="-"; int previousBass=-1;
    for(const auto& chord:analysis.chords) {
        if(chord.end<=section.start||chord.start>=std::min(section.end,sourceBeats.back()))continue;
        const int first=std::clamp(static_cast<int>(std::lround(position(std::max(chord.start,section.start)))),0,total-1);
        const int beat=first/division,step=first%division;
        const double fraction=step/static_cast<double>(division);
        const double quantized=sourceBeats[beat]+fraction*(sourceBeats[beat+1]-sourceBeats[beat]);
        const std::string normalized=normalizeChord(chord.label);Json item=Json::object();item["kind"]="chord";
        item["time"]=chord.start;item["quantized_time"]=quantized;item["residual_ms"]=std::round((chord.start-quantized)*1000000.0)/1000.0;
        item["raw"]=chord.label;item["jam2"]=normalized;item["approximated"]=normalized!=chord.label;diagnostics.push(item);
    }
    for(const auto& note:analysis.bass) {
        if(note.end<=section.start||note.start>=std::min(section.end,sourceBeats.back()))continue;
        const int first=std::clamp(static_cast<int>(std::lround(position(std::max(note.start,section.start)))),0,total-1);
        const int beat=first/division,step=first%division;
        const double fraction=step/static_cast<double>(division);
        const double quantized=sourceBeats[beat]+fraction*(sourceBeats[beat+1]-sourceBeats[beat]);
        Json item=Json::object();item["kind"]="bass";item["time"]=note.start;item["quantized_time"]=quantized;
        item["residual_ms"]=std::round((note.start-quantized)*1000000.0)/1000.0;item["midi"]=note.midi;
        item["jam2"]=midiName(note.midi);diagnostics.push(item);
    }
    for(int beat=0;beat<section.beats;++beat) {
        Json chordSteps=Json::array(),bassSteps=Json::array(),rests=Json::array(),support=Json::array();
        std::string firstOnset; bool anyChord=false;
        for(int step=0;step<division;++step) {
            const int cell=beat*division+step; const std::string chord=chords[cell]?normalizeChord(chords[cell]->label):"-";
            Json chordStep;
            if(chord=="-") chordStep=emptyStep();
            else if(chord!=previousChord||chordOnsets.contains(cell)) { chordStep=emptyStep("onset"); chordStep["value"]=chord; if(firstOnset.empty()) firstOnset=chord; anyChord=true; }
            else { chordStep=emptyStep("hold"); anyChord=true; }
            chordSteps.push(chordStep); previousChord=chord;
            Json bassStep;
            if(!bass[cell]) { bassStep=emptyStep(); previousBass=-1; }
            else if(bass[cell]->midi!=previousBass||bassOnsets.contains(cell)) { bassStep=emptyStep("onset"); bassStep["value"]=midiName(bass[cell]->midi); bassStep["velocity"]=bass[cell]->velocity; previousBass=bass[cell]->midi; }
            else bassStep=emptyStep("hold");
            bassSteps.push(bassStep); rests.push(emptyStep()); support.push(emptyStep());
        }
        legacy.push(!firstOnset.empty()?firstOnset:(anyChord?"":"-"));
        Json pattern=Json::object(); pattern["division"]=division; pattern["chords"]=chordSteps;
        pattern["melody"]=rests; pattern["bass"]=bassSteps; pattern["support"]=support; patterns.push(pattern);
    }
    return {patterns,legacy,diagnostics};
}

Json lane(const std::string& path,const std::string& hash,const std::string& name,
    int rate,std::size_t frames,const std::string& id)
{
    Json result=Json::object(); result["id"]=id; result["asset_path"]=path; result["asset_hash"]=hash;
    result["name"]=name; result["sample_rate"]=rate; result["source_frames"]=std::to_string(frames);
    result["start_frame"]="0"; result["stop_frame"]=std::to_string(frames); result["loop_start_frame"]="-1";
    result["loop_end_frame"]="-1"; result["loop_enabled"]=false; result["gain_db"]=0; result["muted"]=false;
    result["solo"]=false; result["local_only"]=false; result["origin_kind"]="imported"; result["reference_kind"]="";
    result["reference_source_signature"]=""; result["reference_bpm"]=0; result["reference_stale"]=false; return result;
}

Json track(double bpm,int meter)
{
    Json result=Json::object(); const int rounded=static_cast<int>(std::lround(bpm));
    result["file_path"]=""; result["file_name"]="No backing track"; result["sha256"]=""; result["file_bytes"]=0;
    result["duration_ms"]=0; result["sample_rate"]=0; result["guessed_bpm"]=0; result["accepted_bpm"]=rounded;
    result["key"]="Unknown"; result["speed"]=1; result["pitch_cents"]=0; result["loop_enabled"]=true;
    result["loop_start_seconds"]=-1; result["loop_end_seconds"]=-1; result["track_gain_db"]=-3;
    result["focus_enabled"]=false; result["focus_preset"]="custom"; result["focus_frequency_hz"]=120;
    result["focus_gain_db"]=12; result["focus_q"]=6; result["highpass_hz"]=40; result["lowpass_hz"]=400;
    result["metronome_bpm"]=rounded; result["metronome_beats"]=meter; result["metronome_beat_unit"]=4;
    result["metronome_tempo_pulse_units"]=1; result["metronome_division"]=1;
    Json enabled=Json::array(),accents=Json::array(); for(int i=0;i<meter;++i){enabled.push(true);accents.push(i==0);}
    result["metronome_click_enabled"]=enabled; result["metronome_click_accents"]=accents; return result;
}

Json emptySection(int index)
{
    const std::string label(1,static_cast<char>('A'+index)); Json item=Json::object();
    item["id"]=stableId("empty-section-"+std::to_string(index)); item["label"]=label; item["name"]="Unused "+label; item["beats"]=8;
    item["chords"]=strings(8,"-"); item["targets"]=strings(8); item["beat_notes"]=strings(8); item["lyrics"]=strings(8);
    Json drums=Json::array(),music=Json::array(); for(int i=0;i<8;++i){Json d=Json::object();d["division"]=4;d["lanes"]=strings(10,"....");drums.push(d);
        Json m=Json::object();m["division"]=1;Json r=Json::array();r.push(emptyStep());m["chords"]=r;m["melody"]=r;m["bass"]=r;m["support"]=r;music.push(m);}
    item["beat_patterns"]=drums; item["musical_patterns"]=music; item["drum_kit"]="acoustic"; item["generated_kind"]=""; return item;
}

AudioBuffer renderSection(const AudioBuffer& cropped, const Analysis& analysis,
    const SectionChoice& section, const SectionGrid& grid, bool stretch)
{
    if (!stretch) return cropped;
    const auto target = static_cast<std::size_t>(
        std::lround((grid.target.empty() ? section.beats * 60.0 / analysis.bpm :
            grid.target.back()) * cropped.sampleRate));
    if (grid.anchors.size() == 2) return stretchAudio(cropped, target);
    std::vector<std::size_t> input, output;
    for (const int offset : grid.anchors) {
        const auto frame = std::round((grid.source[offset] - section.start) * cropped.sampleRate);
        input.push_back(std::min(cropped.frames(), static_cast<std::size_t>(std::max(0., frame))));
        output.push_back(static_cast<std::size_t>(std::round(
            grid.target.empty() ? static_cast<double>(target) * offset / section.beats :
                grid.target[offset] * cropped.sampleRate)));
    }
    input.back() = cropped.frames();
    return stretchAudioAnchored(cropped, input, output);
}

} // namespace

Json pulseRegionsJson(const std::vector<PulseRegion>& regions)
{
    Json result = Json::array();
    for (const auto& r : regions) {
        Json item = Json::object();
        item["start"] = r.start;
        item["bpm"] = r.bpm;
        item["pulses"] = r.pulses;
        item["supporting_bars"] = r.supportingBars;
        result.push(item);
    }
    return result;
}

std::string portableSlug(const std::string& name)
{
    std::string result; bool separator=false;
    for(unsigned char c:name) {
        if(std::isalnum(c)) { result.push_back(static_cast<char>(c)); separator=false; }
        else if(!separator&&!result.empty()) { result.push_back('_'); separator=true; }
    }
    while(!result.empty()&&result.back()=='_') result.pop_back();
    return result.empty()?"Imported_Song":result.substr(0,96);
}

Json analysisJson(const Analysis& analysis,const std::vector<SectionChoice>& sections,
    const std::map<std::string,double>& timings,const std::filesystem::path& input,
    const std::string& sourceHash,int sampleRate,std::size_t frames,int channels,
    const Json& quantization)
{
    Json root=Json::object(); root["format"]=std::string(kAnalysisFormat); root["engine"]="native";
    Json inputValue=Json::object();inputValue["path"]=input.generic_string();inputValue["sha256"]=sourceHash;
    inputValue["sample_rate"]=sampleRate;inputValue["frames"]=frames;inputValue["channels"]=channels;
    inputValue["duration_seconds"]=sampleRate>0?static_cast<double>(frames)/sampleRate:0.0;
    inputValue["sample_width_bytes"]=2;root["input"]=inputValue;
    root["detected_bpm"]=analysis.detectedBpm;
    Json configuration=Json::object();configuration["device"]="cpu";configuration["arrangement_enabled"]=true;
    configuration["demucs_model"]="htdemucs_ft";configuration["beat_model"]="final0";
    root["configuration"]=configuration;
    auto labels=[](const std::vector<TimedLabel>& values){Json a=Json::array();for(const auto&i:values){Json o=Json::object();o["start"]=i.start;o["end"]=i.end;o["label"]=i.label;o["confidence"]=i.confidence;a.push(o);}return a;};
    Json values=Json::object();values["beats"]=jsonNumbers(analysis.beats);values["downbeats"]=jsonNumbers(analysis.downbeats);
    values["bpm"]=analysis.bpm;values["beats_per_bar"]=analysis.beatsPerBar;
    values["pulse_regions"] = pulseRegionsJson(analysis.pulseRegions);
    values["structures"]=labels(analysis.structures);values["chords"]=labels(analysis.chords);
    Json chroma=Json::array();for(const auto&i:analysis.chordEvidence){Json o=Json::object();o["start"]=i.start;o["end"]=i.end;o["label"]=i.label;o["confidence_margin"]=i.confidence;Json profile=Json::array();for(double value:i.profile)profile.push(value);o["profile"]=profile;Json candidates=Json::array();for(const auto&[label,score]:i.candidates){Json c=Json::object();c["label"]=label;c["score"]=score;candidates.push(c);}o["candidates"]=candidates;chroma.push(o);}root["chroma_chords"]=chroma;
    auto drumValues=[](const std::vector<DrumHit>& source){Json result=Json::array();for(const auto&i:source){Json o=Json::object();o["time"]=i.time;o["lane"]=i.lane;o["velocity"]=i.velocity;o["confidence"]=i.confidence;o["energy_ratio"]=i.energyRatio;o["provenance"]=i.provenance;result.push(o);}return result;};
    values["drums"]=drumValues(analysis.drums);values["drum_candidates"]=drumValues(analysis.drumCandidates);
    Json bass=Json::array();for(const auto&i:analysis.bass){Json o=Json::object();o["start"]=i.start;o["end"]=i.end;o["midi"]=i.midi;o["velocity"]=i.velocity;o["confidence"]=i.confidence;bass.push(o);}values["bass"]=bass;
    values["drum_division"]=analysis.drumDivision;Json warnings=Json::array();for(const auto&warning:analysis.warnings)warnings.push(warning);values["warnings"]=warnings;root["analysis"]=values;
    Json choices=Json::array();Json arrangement=Json::array();int bank=0;for(const auto&i:sections){Json o=Json::object();o["role"]=i.role;o["source_label"]=i.sourceLabel;o["start"]=i.start;o["end"]=i.end;o["first_beat"]=i.firstBeat;o["beats"]=i.beats;choices.push(o);Json step=Json::object();step["bank"]=bank++;step["repeats"]=1;arrangement.push(step);}root["selected_sections"]=choices;root["arrangement"]=arrangement;
    Json timingValues=Json::object();for(const auto&[key,value]:timings)timingValues[key]=value;root["timings"]=timingValues;
    root["quantization"]=quantization;root["warnings"]=warnings;return root;
}

JamJarExport exportJamJar(const std::filesystem::path& stagingRoot,
    const std::string& displayName,const std::string& sourceHash,
    const std::map<std::string,std::filesystem::path>& stemPaths,const Analysis& analysis,
    const std::vector<SectionChoice>& choices,bool arrangementLoop,bool timeStretch)
{
    if(choices.size()>12) throw std::runtime_error("Jam2 supports at most 12 sections");
    const std::string slug=portableSlug(displayName); const auto songRoot=stagingRoot/slug;
    const auto imported=songRoot/"imported"; std::filesystem::create_directories(imported);
    Json sections=Json::array(),banks=Json::array(),assets=Json::array(),quantization=Json::object();
    std::set<std::string> exportedAssets;
    static const std::array<std::string,4> stems{"drums","bass","other","vocals"};
    static const std::map<std::string,std::string> names{{"drums","Drums"},{"bass","Bass"},{"other","Chords / Other"},{"vocals","Vocals"}};
    const bool mapped = timeStretch && std::any_of(choices.begin(), choices.end(),
        [](const SectionChoice& s) { return !s.timing.empty(); });
    const int bankCount=std::max(4,static_cast<int>(choices.size()));
    for(int bank=0;bank<bankCount;++bank) {
        const std::string label(1,static_cast<char>('A'+bank)); Json bankJson=Json::object();bankJson["id"]=label;Json lanes=Json::array();
        if(bank>=static_cast<int>(choices.size())) sections.push(emptySection(bank));
        else {
            const auto& choice = choices[bank];
            const auto grid = sectionGrid(analysis, choice, timeStretch);
            auto [music, legacy, musicDiagnostics] = musicalPatterns(analysis, choice, grid);
            auto [drums, drumDiagnostics] = drumPatterns(analysis, choice, grid);
            Json section=Json::object(); section["id"]=stableId(sourceHash+"|section|"+choice.role+"|"+std::to_string(choice.start));
            section["label"]=label;section["name"]=choice.sourceLabel;section["beats"]=choice.beats;section["chords"]=legacy;
            section["targets"]=strings(choice.beats);section["beat_notes"]=strings(choice.beats);section["lyrics"]=strings(choice.beats);
            section["beat_patterns"]=drums;section["musical_patterns"]=music;section["drum_kit"]="acoustic";section["generated_kind"]="";sections.push(section);
            std::size_t representativeInputFrames=0,representativeOutputFrames=0;int representativeRate=0;
            for(const auto& stem:stems) {
                const auto found=stemPaths.find(stem);if(found==stemPaths.end())throw std::runtime_error("missing stem "+stem);
                const std::string stable=sha256(sourceHash+"|"+std::to_string(choice.start)+"|"+std::to_string(choice.end)+"|"+stem).substr(0,12);
                const std::string filename="jamtaster-"+std::string(1,static_cast<char>('a'+bank))+"-"+choice.role+"-"+stem+"-"+stable+".wav";
                exportedAssets.insert(filename);
                const auto destination = imported / filename;
                const auto cropped = cropAudio(readWav(found->second), choice.start, choice.end);
                auto rendered = renderSection(cropped, analysis, choice, grid, timeStretch);
                writeWavPcm16(destination, rendered);
                const std::string hash=sha256File(destination);const std::string relative="imported/"+filename;lanes.push(lane(relative,hash,label+" "+choice.sourceLabel+" - "+names.at(stem),rendered.sampleRate,rendered.frames(),stableId(sourceHash+"|"+label+"|"+stem+"|"+stable)));
                if(representativeRate==0){representativeInputFrames=cropped.frames();representativeOutputFrames=rendered.frames();representativeRate=rendered.sampleRate;}
                Json stretch=Json::object();stretch["algorithm"]="signalsmith-adaptive";stretch["enabled"]=timeStretch;
                stretch["applied"]=timeStretch&&(cropped.frames()!=rendered.frames() || grid.anchors.size()>2);stretch["sample_rate"]=rendered.sampleRate;
                stretch["input_frames"]=cropped.frames();stretch["target_frames"]=rendered.frames();stretch["processor_frames"]=rendered.frames();stretch["output_frames"]=rendered.frames();
                stretch["time_factor"]=rendered.frames()>0?static_cast<double>(cropped.frames())/rendered.frames():1.0;
                stretch["source_seconds"]=cropped.frames()/static_cast<double>(rendered.sampleRate);stretch["target_seconds"]=rendered.frames()/static_cast<double>(rendered.sampleRate);stretch["segments"]=Json::array();
                Json asset=Json::object();asset["bank"]=label;asset["role"]=choice.role;asset["stem"]=stem;asset["path"]=relative;asset["sha256"]=hash;
                asset["sample_rate"]=rendered.sampleRate;asset["frames"]=rendered.frames();asset["stretch"]=stretch;assets.push(asset);
            }
            const double fixedSeconds=grid.target.empty() ? choice.beats*60.0/analysis.bpm : grid.target.back();
            const double sourceSeconds=representativeRate>0?representativeInputFrames/static_cast<double>(representativeRate):0.0;
            const double outputSeconds=representativeRate>0?representativeOutputFrames/static_cast<double>(representativeRate):0.0;
            Json bankQuantization=Json::object();bankQuantization["role"]=choice.role;bankQuantization["drum_hits"]=drumDiagnostics;bankQuantization["chords"]=musicDiagnostics;
            bankQuantization["source_beat_seconds"] = jsonNumbers(grid.source);
            bankQuantization["complete_beat_anchors"] = hasBeatAnchors(analysis, choice);
            bankQuantization["warp_anchor_count"] = timeStretch ? grid.anchors.size() : 0;
            bankQuantization["fixed_grid_seconds"]=fixedSeconds;bankQuantization["source_audio_seconds"]=sourceSeconds;bankQuantization["output_audio_seconds"]=outputSeconds;
            bankQuantization["source_drift_ms"]=std::round((sourceSeconds-fixedSeconds)*1000000.0)/1000.0;bankQuantization["drift_ms"]=std::round((outputSeconds-fixedSeconds)*1000000.0)/1000.0;
            bankQuantization["time_stretch_enabled"]=timeStretch;bankQuantization["time_factor"]=representativeOutputFrames>0?static_cast<double>(representativeInputFrames)/representativeOutputFrames:1.0;
            quantization[label]=bankQuantization;
        }
        bankJson["lanes"]=lanes;bankJson["timing"]=sectionTiming(analysis,
            mapped && bank < static_cast<int>(choices.size()) ? &choices[bank] : nullptr, bank>0 && !mapped);banks.push(bankJson);
    }
    Json arrangement=Json::object();arrangement["version"]=1;arrangement["enabled"]=true;arrangement["loop"]=arrangementLoop;Json steps=Json::array();
    for(std::size_t i=0;i<choices.size()&&i<64;++i){Json step=Json::object();step["bank"]=static_cast<int>(i);step["repeats"]=1;steps.push(step);}arrangement["steps"]=steps;
    Json looper=Json::object();looper["active_bank"]=0;looper["grid_lock"]=true;looper["banks"]=banks;looper["arrangement"]=arrangement;
    Json jamjar=Json::object();jamjar["beat_lane_schema"]=3;jamjar["title"]=displayName;jamjar["guitar_strings"]=6;jamjar["guitar_drop_tuning"]=false;
    jamjar["sections"]=sections;jamjar["looper"]=looper;
    const auto& firstTiming = banks.items().front().get("timing");
    jamjar["track"]=track(firstTiming.get("bpm").integerValue(), firstTiming.get("beats_per_bar").integerValue());
    const auto path = songRoot / (slug + ".jamjar");
    constexpr std::size_t maximumJamJarBytes = 4U * 1024U * 1024U;
    // Dense arrangements can exceed the document limit from indentation
    // alone. Keep every step and reserve one byte for writeText's newline.
    auto encoded = jamjar.dump(2);
    if (encoded.size() >= maximumJamJarBytes) encoded = jamjar.dump(-1);
    if (encoded.size() >= maximumJamJarBytes)
        throw std::runtime_error("generated JamJar exceeds Jam2's 4 MiB limit");
    writeText(path, encoded);

    // A forced re-analysis can change section boundaries and therefore asset
    // names. Remove only obsolete JamTaster-owned WAVs after the replacement
    // JamJar has been committed successfully; leave any unrelated files alone.
    std::error_code iterationError;
    for(std::filesystem::directory_iterator iterator(filesystemIoPath(imported),iterationError),end;
        !iterationError&&iterator!=end;iterator.increment(iterationError)) {
        const auto& entry=*iterator;
        const std::string filename=entry.path().filename().string();
        if(filename.starts_with("jamtaster-")&&entry.path().extension()==".wav"&&
            !exportedAssets.contains(filename)) {
            std::error_code removalError;
            std::filesystem::remove(filesystemIoPath(entry.path()),removalError);
            if(removalError)throw std::runtime_error("could not remove obsolete JamTaster asset "+filename+": "+removalError.message());
        }
    }
    if(iterationError)throw std::runtime_error("could not inspect JamTaster export assets: "+iterationError.message());
    return {path,assets,quantization,encoded.size()+1};
}

} // namespace jamtaster::native
