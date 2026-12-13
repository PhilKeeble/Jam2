#include "Pipeline.hpp"

#include "Adtof.hpp"
#include "BasicPitch.hpp"
#include "BeatThis.hpp"
#include "ExploreThis.hpp"
#include "Jiang.hpp"
#include "../ChordVocabulary.hpp"
#include "ModelFiles.hpp"
#include "Dsp.hpp"
#include "DemucsAdapter.hpp"
#include "Export.hpp"
#include "FileSystem.hpp"
#include "Hash.hpp"
#include "Json.hpp"
#include "Postprocess.hpp"
#include "SongContext.hpp"
#include "Wav.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <numeric>
#include <stdexcept>

namespace jamtaster::native {
namespace {

using Clock=std::chrono::steady_clock;
double elapsed(Clock::time_point start){return std::chrono::duration<double>(Clock::now()-start).count();}

void writeText(const std::filesystem::path& path,const std::string& text)
{
    if(!path.parent_path().empty())std::filesystem::create_directories(path.parent_path());
    const auto partial=path.string()+".partial";
    {std::ofstream output(filesystemIoPath(partial),std::ios::binary|std::ios::trunc);output<<text<<'\n';if(!output)throw std::runtime_error("could not write "+path.string());}
    std::error_code ignored;std::filesystem::remove(filesystemIoPath(path),ignored);std::filesystem::rename(filesystemIoPath(partial),filesystemIoPath(path));
}

Json analysisSettings(const PipelineOptions& options)
{
    Json settings = Json::object();
    settings["chord_model"] = "jiang";
    settings["harmony_revision"] = jam2::harmony::kRecognitionRevision;
    settings["name"] = options.name;
    settings["seed"] = options.seed;
    settings["song_context_revision"] = 1;
    settings["tempo_revision"] = kTempoRevision;
    settings["requested_meter"] = options.requestedMeter;
    settings["requested_bpm"] = options.requestedBpm;
    settings["time_stretch"] = options.timeStretch;
    settings["arrangement_loop"] = options.arrangementLoop;
    settings["drum_division"] = options.drumDivision;
    settings["bass_min_midi"] = options.minimumBassMidi;
    settings["bass_max_midi"] = options.maximumBassMidi;
    settings["export_jamjar"] = options.exportJamJar;
    return settings;
}

bool currentAnalysisCache(const std::filesystem::path& path,
    const std::string& sourceHash, const PipelineOptions& options)
{
    try {
        std::ifstream input(filesystemIoPath(path),std::ios::binary);
        if(!input)return false;
        const std::string text{
            std::istreambuf_iterator<char>{input},std::istreambuf_iterator<char>{}};
        const auto report = Json::parse(text);
        return report.get("format").stringValue() == kAnalysisFormat &&
            report.get("input").get("sha256").stringValue() == sourceHash &&
            report.get("configuration").get("settings").dump(-1) == analysisSettings(options).dump(-1);
    } catch(...) {
        return false;
    }
}

std::vector<std::filesystem::path> demucsModels(const std::filesystem::path& root)
{
    std::vector<std::filesystem::path> result;
    for(int index=0;index<4;++index)result.push_back(root/("htdemucs_ft_"+std::to_string(index)+".onnx"));
    return result;
}

void requireModels(const PipelineOptions& options)
{
    for (const auto* name : kRequiredModelFiles) {
        const auto path = options.modelsRoot / name;
        if (!std::filesystem::is_regular_file(path))
            throw std::runtime_error("missing native model: " + path.string());
    }
}

Json progressJson(const PipelineOptions& options,const std::string& stage,int percent,double duration,
    double total,const std::map<std::string,double>& timings,const char* device)
{
    Json root=Json::object();root["format"]="jamtaster-progress-v1";root["status"]="running";
    root["completed_stage"]=stage;root["percent"]=percent;root["input"]=options.input.generic_string();
    root["audio_duration_seconds"]=duration;root["device"]=device;root["elapsed_seconds"]=total;
    Json values=Json::object();for(const auto&[key,value]:timings)values[key]=value;root["timings"]=values;return root;
}

double percentile90(std::vector<double> values)
{
    if(values.empty())return 1.0;std::sort(values.begin(),values.end());
    return std::max(1e-9,values[static_cast<std::size_t>(std::lround((values.size()-1)*.9))]);
}

void enrichDynamics(std::vector<DrumHit>& core,std::vector<DrumHit>& candidates,const AudioBuffer& audio)
{
    const auto mono=audio.mono();
    auto energy=[&](double time){const auto first=static_cast<std::size_t>(std::max(0.0,std::round((time-.005)*audio.sampleRate)));
        const auto last=std::min(mono.size(),static_cast<std::size_t>(std::max(0.0,std::round((time+.060)*audio.sampleRate))));
        double sum=0;for(auto i=first;i<last;++i)sum+=mono[i]*mono[i];return last>first?std::sqrt(sum/(last-first)):0.0;};
    std::map<std::string,double> reference;
    for(const auto& lane:{"Kick","Snare","Mid Tom","Closed HH","Crash","Cross-stick / Rim"}) {
        std::vector<double> values;for(const auto& hit:core)if(hit.lane==lane)values.push_back(energy(hit.time));
        if(values.empty())for(const auto& hit:candidates)if(hit.lane==lane)values.push_back(energy(hit.time));reference[lane]=percentile90(std::move(values));
    }
    auto apply=[&](DrumHit& hit){hit.energyRatio=energy(hit.time)/reference[hit.lane];double ghost=.5,accent=.85;
        if(hit.lane=="Mid Tom")ghost=.2;else if(hit.lane=="Closed HH"){ghost=.4;accent=.7;}
        hit.velocity=hit.energyRatio<=ghost?38:hit.energyRatio>=accent?122:91;};
    for(auto& hit:core)apply(hit);for(auto& hit:candidates)apply(hit);
}

double coefficientOfVariation(const std::vector<NoteEvent>& notes)
{
    std::vector<double> intervals;for(std::size_t i=1;i<notes.size();++i)if(notes[i].start-notes[i-1].start>.05)intervals.push_back(notes[i].start-notes[i-1].start);
    if(intervals.size()<2)return -1;const double mean=std::accumulate(intervals.begin(),intervals.end(),0.0)/intervals.size();
    double square=0;for(double value:intervals)square+=(value-mean)*(value-mean);return mean>0?std::sqrt(square/intervals.size())/mean:-1;
}

std::vector<NoteEvent> convert(const PitchAnalysis& analysis)
{
    std::vector<NoteEvent> result;for(const auto& note:analysis.notes)result.push_back({note.start,note.end,note.midi,note.velocity,note.confidence});return result;
}

std::vector<DrumHit> convert(const std::vector<DrumEvent>& hits,const std::string& provenance)
{
    std::vector<DrumHit> result;for(const auto& hit:hits)result.push_back({hit.time,hit.lane,91,hit.confidence,0,provenance});return result;
}

} // namespace

static void recordPulse(Json& tempo, const Analysis& pulse)
{
    tempo["bpm"] = pulse.detectedBpm;
    tempo["project_bpm"] = std::round(pulse.detectedBpm);
    tempo["beats_per_bar"] = pulse.beatsPerBar;
    tempo["pulse_regions"] = pulseRegionsJson(pulse.pulseRegions);
    tempo["beats"] = jsonNumbers(pulse.beats);
    tempo["downbeats"] = jsonNumbers(pulse.downbeats);
}

Json analyzeRhythm(const AudioBuffer& source, const std::filesystem::path& models,
    int threads, Acceleration& acceleration, Analysis& pulse)
{
    const auto input = rhythmSpectrogram(source);
    // A short Beat This input needs dynamic attention and always ran on
    // CPU. Avoid compiling a fixed graph just to discard it. A single
    // padded Explore window is also cheaper on CPU than a cold GPU load.
    const bool shortClip = input.rows < BeatThis::fullInputFrames;
    auto* device = shortClip ? nullptr : &acceleration;
    const int rhythmThreads = shortClip ? std::min(4, threads) : threads;
    const auto raw = BeatThis(models / "beat_this.onnx", rhythmThreads, device).analyzeSpectrogram(input);
    acceleration.release(Network::Beat);
    trackPulse(source, raw, pulse);
    const bool checked = needsSecondGrid(pulse, raw.onsetStrength);
    Analysis alternate;
    double secondSeconds = 0;
    std::string fallback;
    if (checked) {
        const auto start = Clock::now();
        try {
            const auto tatums = ExploreThis(models / kExploreModelFile, rhythmThreads, device).predict(input);
            acceleration.release(Network::Explore);
            auto evidence = decodeTatums(tatums, static_cast<int>(input.rows), PulseDecoder::Sequence);
            evidence.onsetStrength = raw.onsetStrength;
            trackPulse(source, evidence, alternate);
        } catch (const std::exception& e) {
            // A failed or empty second opinion must not discard a usable grid.
            acceleration.release(Network::Explore);
            fallback = e.what();
            alternate = {};
        }
        secondSeconds = elapsed(start);
    }
    const bool selected = checked && preferExploreGrid(pulse, alternate, raw.onsetStrength);
    if (selected) std::swap(pulse, alternate);
    const bool corrected = recoverMeterPassages(input, raw.onsetStrength, pulse, checked ? &alternate : nullptr);

    Json tempo = Json::object();
    tempo["format"] = "jamtaster-tempo-v1";
    tempo["revision"] = kTempoRevision;
    tempo["raw_beat_count"] = raw.beats.size();
    tempo["raw_downbeat_count"] = raw.downbeats.size();
    tempo["action"] = "detect_bpm";
    tempo["device"] = acceleration.device(selected ? Network::Explore : Network::Beat);
    tempo["short_window_cpu"] = shortClip;
    tempo["rhythm_threads"] = rhythmThreads;
    tempo["pulse_model"] = selected ? "explore_this" : "beat_this";
    tempo["explore_checked"] = checked;
    tempo["explore_seconds"] = secondSeconds;
    if (!fallback.empty()) tempo["explore_error"] = fallback;
    tempo["meter_repaired"] = corrected;
    recordPulse(tempo,pulse);
    return tempo;
}

PipelineResult runPipeline(const PipelineOptions& options,PipelineProgress progress)
{
    if(options.input.empty()||options.projectRoot.empty()||options.modelsRoot.empty())throw std::runtime_error("taste requires input, project root and models root");
    if(options.name.empty()||options.name.size()>512)throw std::runtime_error("taste name must contain 1 to 512 characters");
    requireModels(options);const auto pipelineStarted=Clock::now();auto source=readWav(options.input);
    if(source.channels!=1){source.samples=source.mono();source.channels=1;}
    const double duration=source.frames()/static_cast<double>(source.sampleRate);const std::string sourceHash=sha256File(options.input);
    const auto sourceRoot=options.projectRoot/"analysis"/"sources"/sourceHash;const std::string slug=portableSlug(options.name);
    const auto converted=sourceRoot/"converted"/slug;const auto finalJamjar=converted/(slug+".jamjar");
    PipelineResult result;result.analysisRoot=sourceRoot;result.analysisReport=sourceRoot/"analysis.json";result.songRoot=converted;result.jamjar=finalJamjar;
    if(!options.force&&std::filesystem::is_regular_file(result.analysisReport)&&
        std::filesystem::is_regular_file(finalJamjar)&&currentAnalysisCache(result.analysisReport,sourceHash,options)) {
        result.cached=true;if(progress)progress(100,"cached");return result;
    }
    std::filesystem::create_directories(sourceRoot);std::map<std::string,double>& timings=result.timings;
    const auto stemsRoot=sourceRoot/"stems";std::map<std::string,std::filesystem::path> stemPaths{{"drums",stemsRoot/"drums.wav"},{"bass",stemsRoot/"bass.wav"},{"other",stemsRoot/"other.wav"},{"vocals",stemsRoot/"vocals.wav"}};
    const bool stemCache=(!options.force||options.reuseStems)&&std::all_of(stemPaths.begin(),stemPaths.end(),[](const auto& item){return std::filesystem::is_regular_file(item.second);});
    Acceleration acceleration(options.modelsRoot, stemCache ? Workload::AnalysisWithStems : Workload::Analysis,
        1 + std::llround(duration * 44100) / 441, options.inference);
    auto checkpoint=[&](const std::string& stage,int percent){writeText(sourceRoot/"progress.json",progressJson(options,stage,percent,duration,elapsed(pipelineStarted),timings,acceleration.device()).dump(2));if(progress)progress(percent,stage);};
    auto started=Clock::now();timings["input_validation_seconds"]=elapsed(started);checkpoint("input_validation",2);

    started=Clock::now();
    if(!stemCache)runDemucsEnsemble(source,demucsModels(options.modelsRoot),stemsRoot,options.threads,static_cast<std::uint32_t>(options.seed),
        [&](float value,const std::string& message){if(progress)progress(2+static_cast<int>(value*16),"separation: "+message);}, &acceleration);
    timings["separation_seconds"]=elapsed(started);Json stemsReport=Json::object();stemsReport["format"]="jamtaster-stems-v1";stemsReport["action"]="split_stems";stemsReport["input_path"]=std::filesystem::absolute(options.input).generic_string();stemsReport["source_sha256"]=sourceHash;stemsReport["device"]=stemCache?"cached":acceleration.device();stemsReport["cached"]=stemCache;stemsReport["elapsed_seconds"]=timings["separation_seconds"];
    Json stemValues=Json::object();for(const auto&[name,path]:stemPaths)stemValues[name]=std::filesystem::absolute(path).generic_string();stemsReport["stems"]=stemValues;writeText(sourceRoot/"stems.json",stemsReport.dump(2));checkpoint("separation",18);
    std::map<std::string,AudioBuffer> stems;for(const auto&[name,path]:stemPaths)stems[name]=readWav(path);

    started = Clock::now();
    Json tempo = analyzeRhythm(source, options.modelsRoot, options.threads, acceleration, result.analysis);
    result.analysis.bpm = std::round(options.requestedBpm > 0 ? options.requestedBpm : result.analysis.detectedBpm);
    result.analysis.allowTimingMap = options.requestedBpm <= 0 && options.requestedMeter <= 0;
    if (options.requestedMeter > 0) result.analysis.beatsPerBar = options.requestedMeter;
    if(result.analysis.bpm<20||result.analysis.bpm>400)throw std::runtime_error("BPM must be between 20 and 400");
    timings["beat_tracking_seconds"] = elapsed(started);
    tempo["input_path"] = std::filesystem::absolute(options.input).generic_string();
    tempo["source_sha256"] = sourceHash;
    tempo["elapsed_seconds"] = timings["beat_tracking_seconds"];

    checkpoint("beat_tracking", 27);

    started=Clock::now();const auto chordSource=mixMono(stems.at("other"),stems.at("bass"));const auto chordPath=sourceRoot/"chord-source.wav";writeWavPcm16(chordPath,chordSource);timings["chord_source_preparation_seconds"]=elapsed(started);checkpoint("chord_source_preparation",36);
    started=Clock::now();
    Matrix features;
    std::vector<TimedLabel> originalChords;
    {
        Jiang recognizer(options.modelsRoot / kChordModelFile, options.threads, &acceleration);
        result.analysis.chords = chordLabels(Jiang::decode(recognizer.predict(chordSource, &features)));
        // Demucs leaves the original mix intact. Reuse the loaded session
        // only when a weak change could come from the isolated bass.
        if (needsOriginalChordCheck(result.analysis.chords)) {
            const auto checkStart = Clock::now();
            originalChords = chordLabels(Jiang::decode(recognizer.predict(source)));
            timings["original_chord_check_seconds"] = elapsed(checkStart);
        }
    }
    for (auto& chord : result.analysis.chords)
        chord.label = refineVoicing(features, chord.label, chord.start, chord.end);
    acceleration.release(Network::Jiang);

    timings["chord_seconds"]=elapsed(started);checkpoint("chords",51);

    started=Clock::now();Adtof drumModel(options.modelsRoot/"adtof.onnx",options.threads, &acceleration);const std::array<float,5> thresholds{.12F,.16F,.12F,.05F,.20F};
    const auto drumAnalysis = drumModel.analyze(stems.at("drums"), thresholds);
    acceleration.release(Network::DrumFeatures);
    result.analysis.drums=convert(drumAnalysis.hits,"detected");std::array<float,5> permissive{};for(std::size_t i=0;i<5;++i)permissive[i]=thresholds[i]*.30F;
    auto candidateHits=convert(Adtof::detect(drumAnalysis.probabilities,permissive),"candidate");for(const auto& hit:candidateHits)if(std::none_of(result.analysis.drums.begin(),result.analysis.drums.end(),[&](const auto& core){return core.lane==hit.lane&&std::abs(core.time-hit.time)<=.03;}))result.analysis.drumCandidates.push_back(hit);
    const int tomCount=static_cast<int>(std::count_if(result.analysis.drums.begin(),result.analysis.drums.end(),[](const auto&h){return h.lane=="Mid Tom";}));const int snareCount=static_cast<int>(std::count_if(result.analysis.drums.begin(),result.analysis.drums.end(),[](const auto&h){return h.lane=="Snare";}));
    std::vector<double> tomTimes;for(const auto&h:result.analysis.drums)if(h.lane=="Mid Tom")tomTimes.push_back(h.time);const bool rimMode=tomCount>=16&&tomCount>snareCount*2&&tomTimes.back()-tomTimes.front()>=duration*.60;
    if(rimMode){for(auto&h:result.analysis.drums)if(h.lane=="Mid Tom")h.lane="Cross-stick / Rim";for(auto&h:result.analysis.drumCandidates)if(h.lane=="Mid Tom")h.lane="Cross-stick / Rim";}
    enrichDynamics(result.analysis.drums,result.analysis.drumCandidates,stems.at("drums"));result.analysis.drumDivision=options.drumDivision;timings["drum_seconds"]=elapsed(started);checkpoint("drums",66);
    started=Clock::now();BasicPitch pitchModel(options.modelsRoot/"basic_pitch.onnx",options.threads, &acceleration);result.analysis.bass=convert(pitchModel.analyze(stems.at("bass"),options.minimumBassMidi,options.maximumBassMidi));
    const double irregularity=coefficientOfVariation(result.analysis.bass);const bool sparse=result.analysis.bass.size()<result.analysis.beats.size()*.75;const bool recovery=sparse&&(result.analysis.bass.size()<4||irregularity<0||irregularity>.25);
    if(recovery){auto recovered=convert(pitchModel.analyze(source,options.minimumBassMidi,options.maximumBassMidi));int ceiling=std::min(options.maximumBassMidi,options.minimumBassMidi+18);if(!result.analysis.bass.empty()){std::vector<int> pitches;for(const auto&n:result.analysis.bass)pitches.push_back(n.midi);std::sort(pitches.begin(),pitches.end());ceiling=std::min(options.maximumBassMidi,pitches[static_cast<std::size_t>(std::lround((pitches.size()-1)*.9))]+2);}for(const auto& note:recovered)if(note.midi<=ceiling&&note.end-note.start>=.12&&std::none_of(result.analysis.bass.begin(),result.analysis.bass.end(),[&](const auto& existing){return existing.midi==note.midi&&std::abs(existing.start-note.start)<=.10;}))result.analysis.bass.push_back(note);}
    acceleration.release(Network::Pitch);
    timings["bass_seconds"]=elapsed(started);checkpoint("bass",76);

    started = Clock::now();
    auto& analysis = result.analysis;
    analysis.bass = contextualizeBass(std::move(analysis.bass), analysis.chords);
    alignBassAttacks(analysis.bass, stems.at("bass"));
    correctBassOctaves(analysis.bass, stems.at("bass"), options.minimumBassMidi);
    timings["bass_context_seconds"] = elapsed(started);
    started = Clock::now();
    auto review = reviewSong(analysis, duration, stems);
    timings["song_grid_seconds"] = elapsed(started);
    if (analysis.pulseRegions.size() > 1)
        analysis.warnings.emplace_back("Sustained changes in pulse or grouping detected. Check the timing map for unconfirmed changes.");
    tempo["context_changes"] = review.rhythmChanges;
    if (review.rhythmChanges) recordPulse(tempo, analysis);
    writeText(sourceRoot / "tempo.json", tempo.dump(2));
    started = Clock::now();
    analysis.chordEvidence = analyzeChromaChords(features, analysis.beats, duration).second;
    features = {};
    timings["chroma_seconds"] = elapsed(started);
    started=Clock::now();result.analysis.drums=repairDrums(result.analysis.drums,result.analysis.drumCandidates,result.analysis.beats,result.analysis.bpm,result.analysis.beatsPerBar,options.drumDivision,3,8,rimMode);timings["drum_repair_seconds"]=elapsed(started);checkpoint("drum_repair",79);
    started=Clock::now();result.analysis.drums=shapeDrumDynamics(result.analysis.drums,result.analysis.beats,result.analysis.downbeats,result.analysis.bpm,result.analysis.beatsPerBar,options.drumDivision);timings["drum_dynamics_seconds"]=elapsed(started);checkpoint("drum_dynamics",82);

    started = Clock::now();
    analysis.chords = stabilizeChords(std::move(analysis.chords), duration);
    analysis.chords = contextualizeChords(analysis.chords, analysis.chordEvidence, analysis.bass, analysis.beats, duration);
    analysis.chords = fuseChordsWithBass(analysis.chords, analysis.bass);
    timings["preliminary_context_seconds"] = elapsed(started) + timings["bass_context_seconds"];
    started = Clock::now();
    review.chordChanges = reviewRepeatedChords(analysis);
    timings["song_harmony_seconds"] = elapsed(started);
    started = Clock::now();
    analysis.structures = inferSongSections(analysis, duration, stems);
    applyReturnBoundaries(analysis, review.boundaries, duration);
    timings["structure_seconds"] = elapsed(started);
    const int triads = reconcileRepeatedTriads(analysis.chords, originalChords);
    const int passing = resolvePassingChords(analysis.chords, originalChords);
    checkpoint("structure", 87);
    started = Clock::now();
    analysis.drums = classifyCymbals(analysis.drums, analysis.beats, analysis.downbeats, analysis.structures);
    timings["context_postprocessing_seconds"] = timings["preliminary_context_seconds"] + elapsed(started);
    checkpoint("context_postprocessing", 90);
    started = Clock::now();
    result.sections = chooseSections(result.analysis, duration, options.timeStretch);
    timings["section_selection_seconds"] = elapsed(started);
    checkpoint("section_selection",92);

    JamJarExport exported;
    if(options.exportJamJar){started=Clock::now();exported=exportJamJar(sourceRoot/"converted",options.name,sourceHash,stemPaths,result.analysis,result.sections,options.arrangementLoop,options.timeStretch);result.jamjar=exported.path;result.songRoot=result.jamjar.parent_path();timings["jamjar_export_seconds"]=elapsed(started);checkpoint("jamjar_export",97);}
    timings["pipeline_seconds_before_report"]=elapsed(pipelineStarted);timings["audio_duration_seconds"]=duration;timings["total_seconds"]=elapsed(pipelineStarted);
    std::vector<std::pair<std::string,double>> realtimeFactors;for(const auto&[key,value]:timings)if(key.ends_with("_seconds")&&key!="audio_duration_seconds"&&duration>0)realtimeFactors.emplace_back(key.substr(0,key.size()-8)+"_realtime_factor",value/duration);for(const auto&[key,value]:realtimeFactors)timings[key]=value;
    auto report = analysisJson(result.analysis,result.sections,timings,options.input,sourceHash,source.sampleRate,source.frames(),source.channels,exported.quantization);
    result.inference = acceleration.diagnostics();
    report["song_context"]["original_chords_checked"] = !originalChords.empty();
    report["song_context"]["triad_changes"] = triads;
    report["song_context"]["passing_chords_removed"] = passing;
    report["song_context"]["boundaries"] = jsonNumbers(review.boundaries);
    report["song_context"]["rhythm_changes"] = review.rhythmChanges;
    report["song_context"]["chord_changes"] = review.chordChanges;
    report["configuration"]["device"] = acceleration.device();
    report["configuration"]["settings"] = analysisSettings(options);
    report["inference"] = result.inference;
    writeText(result.analysisReport, report.dump(2));
    Json manifest=Json::object();manifest["format"]="jamtaster-manifest-v1";manifest["display_name"]=options.name;manifest["song_slug"]=slug;manifest["source_sha256"]=sourceHash;manifest["analysis"]=result.analysisReport.filename().generic_string();manifest["jamjar"]=result.jamjar.filename().generic_string();manifest["jamjar_bytes"]=exported.jamjarBytes;manifest["assets"]=exported.assets;manifest["quantization"]=exported.quantization;manifest["song_folder"]=result.songRoot.generic_string();manifest["analysis_folder"]=sourceRoot.generic_string();
    Json models=Json::object();models["demucs"]="htdemucs_ft";models["beat_this"]="final0";
    if (tempo.get("explore_checked").boolValue()) models["explore_this"] = "final0";
    models["pulse_model"] = tempo.get("pulse_model").stringValue();
    models["chord"]="jiang";models["adtof_revision"]="frame-rnn";models["basic_pitch"]="0.4.0";manifest["models"]=models;writeText(sourceRoot/"manifest.json",manifest.dump(2));
    Json complete=progressJson(options,"complete",100,duration,elapsed(pipelineStarted),timings,acceleration.device());complete["status"]="complete";complete["inference"]=result.inference;writeText(sourceRoot/"progress.json",complete.dump(2));if(progress)progress(100,"complete");return result;
}

} // namespace jamtaster::native
