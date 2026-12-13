#include "Acceleration.hpp"
#include "Adtof.hpp"
#include "ExploreThis.hpp"
#include "Dsp.hpp"
#include "Postprocess.hpp"
#include "SongContext.hpp"
#include "BasicPitch.hpp"
#include "Jiang.hpp"
#include "Hash.hpp"
#include "Wav.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSaveFile>
#include <QStringList>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using Times = std::vector<double>;
using namespace jamtaster::native;

void check(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

QJsonObject readObject(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot open " + path.toStdString());
    const auto document = QJsonDocument::fromJson(file.readAll());
    check(document.isObject(), "Expected JSON object");
    return document.object();
}

Times times(const QJsonValue& value, double duration)
{
    check(value.isArray(), "Missing event array");
    Times result;
    for (const auto entry : value.toArray()) {
        const double t = entry.toDouble(-1);
        check(t >= 0 && t <= duration && (result.empty() || t > result.back()),
              "Invalid, duplicate or unsorted timestamp");
        result.push_back(t);
    }
    return result;
}

// One-to-one matching. Among maximum-cardinality matches, minimize timing error.
struct Match {
    int count = 0;
    double error = 0;
};

Match better(Match a, Match b)
{
    if (a.count != b.count) return a.count > b.count ? a : b;
    return a.error < b.error ? a : b;
}

QJsonObject events(const Times& reference, const Times& prediction, double tolerance)
{
    std::vector<Match> row(prediction.size() + 1);
    for (double expected : reference) {
        Match diagonal;
        for (std::size_t i = 1; i < row.size(); ++i) {
            const Match previous = row[i];
            row[i] = better(row[i], row[i - 1]);
            const double delta = std::abs(expected - prediction[i - 1]);
            if (delta <= tolerance + 1e-9)
                row[i] = better(row[i], {diagonal.count + 1, diagonal.error + delta});
            diagonal = previous;
        }
    }
    const auto [matches, error] = row.back();
    QJsonObject result{{"expected", int(reference.size())}, {"predicted", int(prediction.size())},
                       {"matched", matches}, {"tolerance_ms", tolerance * 1000}};
    if (!reference.empty()) result["recall"] = double(matches) / reference.size();
    if (!prediction.empty()) result["precision"] = double(matches) / prediction.size();
    if (!reference.empty() || !prediction.empty())
        result["f1"] = 2.0 * matches / (reference.size() + prediction.size());
    if (matches) result["mae_ms"] = 1000 * error / matches;
    return result;
}

QJsonObject regionScore(const QJsonArray& reference, const QJsonArray& detected, double duration)
{
    const auto boundaries = [&](const QJsonArray& list) {
        QJsonArray starts;
        for (auto item : list) {
            const auto region = item.toObject();
            check(region["pulses"].toInt() > 0 && region["bpm"].toDouble() > 0, "Invalid pulse region");
            starts.append(region["start"]);
        }
        const auto values = times(starts, duration);
        Times changes;
        // A new written note value can leave the performed pulse and
        // grouping identical. Count only changes the detector reports.
        for (qsizetype i = 1; i < list.size(); ++i) {
            const auto a = list[i-1].toObject(), b = list[i].toObject();
            if (a["pulses"] != b["pulses"] || a["bpm"] != b["bpm"])
                changes.push_back(values.at(i));
        }
        return changes;
    };
    QJsonObject result = events(boundaries(reference), boundaries(detected), .5);
    double covered = 0, grouped = 0, exact = 0, factor = 0;
    for (int i = 0; i < reference.size(); ++i) {
        const auto ref = reference[i].toObject();
        const double end = i+1 < reference.size() ? reference[i+1].toObject()["start"].toDouble() : duration;
        covered += end - ref["start"].toDouble();
        for (int j = 0; j < detected.size(); ++j) {
            const auto pred = detected[j].toObject();
            const double until = j+1 < detected.size() ? detected[j+1].toObject()["start"].toDouble() : duration;
            const double start = std::max(ref["start"].toDouble(), pred["start"].toDouble());
            const double length = std::max(0., std::min(end, until)-start);
            const double ratio = pred["bpm"].toDouble() / ref["bpm"].toDouble();
            if (ref["pulses"] == pred["pulses"]) {
                grouped += length;
                if (std::abs(ratio-1.) <= .04) exact += length;
            }
            if (std::abs(2*ratio-1.) <= .04 || std::abs(.5*ratio-1.) <= .04) factor += length;
        }
    }
    check(covered > 0, "No annotated region duration");
    result["grouping_fraction"] = grouped / covered;
    result["tempo_and_grouping_fraction"] = exact / covered;
    result["half_or_double_fraction"] = factor / covered;
    return result;
}

struct Harmony {
    int root;
    QString quality;
    int bass = -1;
    bool operator==(const Harmony& other) const { return root == other.root && quality == other.quality; }
};

// Keep the reference vocabulary independent of JamTaster's own normalizer.
// Inversions are excluded from quality. Unrecognized extensions remain distinct.
Harmony chord(QString label)
{
    if (label == "N" || label == "X" || label == "-") return {-1, {}};
    label.replace("6/9", "69");
    const QString inversion = label.section('/', 1, 1);
    label = label.section('/', 0, 0);
    static const QMap<QChar, int> roots{{'C', 0}, {'D', 2}, {'E', 4}, {'F', 5},
                                        {'G', 7}, {'A', 9}, {'B', 11}};
    check(!label.isEmpty() && roots.contains(label[0]), "Invalid chord root");
    const int letter = roots.value(label[0]);
    label.remove(0, 1);
    const int accidental = label.startsWith('#') && label != "#11" ? 1 : label.startsWith('b') ? -1 : 0;
    if (accidental) label.remove(0, 1);
    if (label.startsWith(':')) label.remove(0, 1);
    static const QMap<QString, QString> aliases{
        {"maj", ""}, {"min", "m"}, {"maj6", "6"}, {"min6", "m6"}, {"min7", "m7"},
        {"hdim7", "m7b5"}, {"minmaj7", "mMaj7"}, {"min9", "m9"}, {"7(#9)", "7#9"},
        {"7(b9)", "7b9"}, {"maj(9)", "add9"}, {"min(9)", "madd9"}};
    const int root = (letter + accidental + 12) % 12;
    static const QMap<QString, int> degrees{{"", 0}, {"1", 0}, {"b2", 1}, {"2", 2}, {"b3", 3},
        {"3", 4}, {"4", 5}, {"#4", 6}, {"b5", 6}, {"5", 7}, {"#5", 8}, {"b6", 8},
        {"6", 9}, {"bb7", 9}, {"b7", 10}, {"7", 11}};
    int bass = -1;
    if (degrees.contains(inversion)) bass = (root + degrees[inversion]) % 12;
    else if (roots.contains(inversion.front())) bass = chord(inversion).root;
    return {root, aliases.value(label, label), bass};
}

struct Span {
    double start;
    double end;
    Harmony harmony;
};

// GuitarSet annotates played voicings. Keep the exact score above, but
// also compare harmonic identities when a player omits the root or fifth.
QString identity(const Harmony& h)
{
    QString quality = h.quality;
    if (quality == "(1,5)") return "5";
    const auto start = quality.indexOf('(');
    if (start <= 0 || !quality.endsWith(')')) return quality;
    QStringList alterations = quality.mid(start + 1, quality.size() - start - 2).split(',');
    alterations.removeAll("*1");
    alterations.removeAll("*5");
    quality.truncate(start);
    if (!alterations.isEmpty()) quality += "(" + alterations.join(',') + ")";
    return chord("C:" + quality).quality;
}
using Spans = std::vector<Span>;

Spans spans(const QJsonValue& value, double duration)
{
    check(value.isArray(), "Missing chords");
    Spans result;
    for (const auto item : value.toArray()) {
        const auto o = item.toObject();
        const double start = o["start"].toDouble(-1);
        const double end = o["end"].toDouble(-1);
        check(start >= 0 && end > start && end <= duration + .001 &&
              (result.empty() || start >= result.back().end - 1e-7), "Invalid chord interval");
        result.push_back({start, end, chord(o["label"].toString())});
    }
    return result;
}

Times changes(const Spans& spans)
{
    Times result;
    for (std::size_t i = 1; i < spans.size(); ++i) {
        if (spans[i].harmony.root >= 0 && spans[i-1].harmony.root >= 0 &&
            spans[i].harmony != spans[i-1].harmony)
            result.push_back(spans[i].start);
    }
    return result;
}

QJsonObject harmonyScore(const Spans& reference, const Spans& predicted)
{
    // Fix the comparison vocabulary at the 14 qualities of the original BTC adapter.
    static const QStringList btc{"m", "", "dim", "aug", "m6", "6", "m7", "mMaj7",
                                 "maj7", "7", "dim7", "m7b5", "sus2", "sus4"};
    double duration = 0, root = 0, quality = 0, supported = 0, supportedCorrect = 0;
    double inverted = 0, correctInversion = 0, extendedCorrect = 0, harmonic = 0;
    QMap<QString, double> seconds, correct;
    for (const auto& ref : reference) {
        if (ref.harmony.root < 0) continue;
        duration += ref.end - ref.start;
        const bool inVocabulary = btc.contains(ref.harmony.quality);
        const bool inversion = ref.harmony.bass >= 0 && ref.harmony.bass != ref.harmony.root;
        if (inversion) inverted += ref.end - ref.start;
        seconds[ref.harmony.quality] += ref.end - ref.start;
        if (inVocabulary) supported += ref.end - ref.start;
        for (const auto& p : predicted) {
            const double dt = std::min(p.end, ref.end) - std::max(p.start, ref.start);
            if (dt <= 0 || p.harmony.root != ref.harmony.root) continue;
            root += dt;
            if (identity(ref.harmony) == identity(p.harmony)) harmonic += dt;
            if (p.harmony == ref.harmony) {
                quality += dt;
                correct[ref.harmony.quality] += dt;
                if (inversion && ref.harmony.bass == p.harmony.bass) correctInversion += dt;
                if (inVocabulary) supportedCorrect += dt;
                else extendedCorrect += dt;
            }
        }
    }
    check(duration > 0, "No labelled harmony");
    QJsonObject result{{"seconds", duration}, {"root", root / duration},
                       {"root_and_quality", quality / duration},
                       {"btc_vocabulary_fraction", supported / duration},
                       {"changes", events(changes(reference), changes(predicted), .200)}};
    if (supported > 0) result["btc_vocabulary_accuracy"] = supportedCorrect / supported;
    if (duration > supported + 1e-6)
        result["outside_btc_accuracy"] = extendedCorrect / (duration - supported);
    result["root_and_identity"] = harmonic / duration;
    result["inverted_seconds"] = inverted;
    if (inverted > 0) result["inversion_accuracy"] = correctInversion / inverted;
    QJsonObject families;
    for (auto i = seconds.cbegin(); i != seconds.cend(); ++i)
        families[i.key().isEmpty() ? "maj" : i.key()] =
            QJsonObject{{"seconds", i.value()}, {"accuracy", correct.value(i.key()) / i.value()}};
    result["by_quality"] = families;
    return result;
}

using Onsets = QMap<QString, Times>;

QString drumGroup(int midi)
{
    switch (midi) {
    case 35: case 36: return "kick";
    case 37: case 38: case 40: return "snare";
    case 41: case 43: case 45: case 47: case 48: case 50: case 58: return "tom";
    case 22: case 26: case 42: case 44: case 46: return "hat";
    case 49: case 51: case 52: case 53: case 55: case 57: case 59: return "cymbal";
    default: throw std::runtime_error("Unmapped MIDI drum note");
    }
}

QString drumGroup(const QString& lane)
{
    if (lane == "Kick") return "kick";
    if (lane == "Snare" || lane == "Cross-stick / Rim") return "snare";
    if (lane.endsWith("Tom")) return "tom";
    if (lane.endsWith("HH")) return "hat";
    if (lane == "Crash" || lane == "Ride") return "cymbal";
    throw std::runtime_error("Unmapped analysis drum lane");
}

QJsonObject instrumentEvents(const Onsets& expected, const Onsets& found, bool percussion)
{
    QJsonObject result;
    int total = 0, hits = 0, matched = 0;
    auto keys = expected.keys();
    for (const auto& key : found.keys()) if (!keys.contains(key)) keys.append(key);
    for (const auto& key : keys) {
        const auto reference = expected.value(key);
        auto predicted = found.value(key);
        std::sort(predicted.begin(), predicted.end());
        const auto stats = events(reference, predicted, .05);
        if (percussion) result[key] = stats;
        total += stats["expected"].toInt();
        hits += stats["predicted"].toInt();
        matched += stats["matched"].toInt();
    }
    result["expected"] = total;
    result["predicted"] = hits;
    result["matched"] = matched;
    if (total + hits > 0) result["f1"] = 2. * matched / (total + hits);
    return result;
}

void scoreInstruments(const QJsonObject& ref, const QJsonObject& analysis, const QString& models,
                      QJsonObject& result)
{
    const bool drums = ref.contains("percussion");
    const auto key = drums ? "percussion" : "bass";
    if (!ref.contains(key)) return;
    check(ref["isolated"].toString() == (drums ? "drums" : "bass"), "Expected an isolated WAV");
    const auto audio = readWav(QFileInfo(ref["audio"].toString()).filesystemFilePath());
    const auto root = QFileInfo(models).filesystemFilePath();
    Onsets expected, detected, final;
    for (auto entry : ref[key].toArray()) {
        const auto note = entry.toObject();
        const int midi = note["midi"].toInt(-1);
        const double time = note["start"].toDouble(-1);
        check(midi >= 0 && midi < 128 && time >= 0 && time < double(audio.frames()) / audio.sampleRate,
              "Invalid MIDI reference");
        expected[drums ? drumGroup(midi) : QString::number(midi)].push_back(time);
    }
    if (drums) {
        Adtof model(root / "adtof.onnx", 4);
        const auto raw = model.analyze(audio, {.12F,.16F,.12F,.05F,.20F});
        for (const auto& hit : raw.hits) detected[drumGroup(hit.midi)].push_back(hit.time);
        double error = 0;
        int matches = 0;
        auto unused = ref[key].toArray();
        for (auto entry : analysis["drums"].toArray()) {
            const auto hit = entry.toObject();
            final[drumGroup(hit["lane"].toString())].push_back(hit["time"].toDouble());
            if (hit["lane"] != "Snare") continue;
            int closest = -1;
            double distance = .050000001;
            for (int i = 0; i < unused.size(); ++i) {
                const auto note = unused.at(i).toObject();
                if (drumGroup(note["midi"].toInt()) != "snare") continue;
                const double delta = std::abs(note["start"].toDouble() - hit["time"].toDouble());
                if (delta < distance) { closest = i; distance = delta; }
            }
            if (closest >= 0) {
                error += std::abs(hit["velocity"].toInt() - unused.takeAt(closest).toObject()["velocity"].toInt());
                ++matches;
            }
        }
        if (matches) result["snare_velocity_mae"] = error / matches;
        result["snare_velocity_matches"] = matches;
    } else {
        BasicPitch model(root / "basic_pitch.onnx", 4);
        const auto raw = model.analyze(audio, 28, 60);
        for (const auto& note : raw.notes) detected[QString::number(note.midi)].push_back(note.start);
        for (auto entry : analysis["bass"].toArray()) {
            const auto note = entry.toObject();
            final[QString::number(note["midi"].toInt())].push_back(note["start"].toDouble());
        }
    }
    result["isolated"] = ref["isolated"];
    result["raw_events"] = instrumentEvents(expected, detected, drums);
    result["final_events"] = instrumentEvents(expected, final, drums);
}

QJsonObject score(const QJsonObject& ref, const QJsonObject& report, const QString& directory,
                  const QString& models)
{
    const auto input = report["input"].toObject();
    check(input["sha256"] == ref["sha256"], "Reference and worker audio differ");
    const double duration = input["duration_seconds"].toDouble();
    const auto a = report["analysis"].toObject();
    check(duration > 0 && report["detected_bpm"].toDouble() > 0 && a["beats_per_bar"].toInt() > 0,
          "Incomplete analysis");
    QJsonObject result{{"id", ref["id"]}, {"source", ref["source"]}, {"sha256", ref["sha256"]},
                       {"seconds", duration}, {"device", report["configuration"].toObject()["device"]},
                       {"pipeline_seconds", report["timings"].toObject()["total_seconds"]},
                       {"detected_bpm", report["detected_bpm"]}, {"project_bpm", a["bpm"]},
                       {"detected_pulses", a["beats_per_bar"]}};
    for (const auto key : {"beats", "downbeats"}) {
        if (!ref.contains(key) && ref["isolated"] == "bass" && QString(key) == "beats") continue;
        const auto expected = times(ref[key], duration);
        check(!expected.empty(), "No reference beats or downbeats");
        result[key] = events(expected, times(a[key], duration), .070);
    }
    if (ref.contains("bpm")) {
        const double bpm = ref["bpm"].toDouble();
        check(bpm > 0, "Invalid reference BPM");
        result["reference_bpm"] = bpm;
        const double ratio = report["detected_bpm"].toDouble() / bpm;
        result["tempo_ratio"] = ratio;
        result["tempo_factor"] = std::abs(ratio - 1.) <= .04 ? "correct" :
            std::abs(2*ratio-1.) <= .04 ? "half" : std::abs(.5*ratio-1.) <= .04 ? "double" : "other";
        result["bpm_absolute_error"] = std::abs(report["detected_bpm"].toDouble() - bpm);
    }
    if (ref.contains("pulses")) {
        check(ref["pulses"].toInt() > 0, "Invalid reference pulses");
        result["reference_pulses"] = ref["pulses"];
        result["pulse_count_correct"] = ref["pulses"] == a["beats_per_bar"];
        result["written_signature"] = ref["signature"];
    }
    if (ref.contains("signature_changes"))
        result["region_changes"] = regionScore(ref["signature_changes"].toArray(), a["pulse_regions"].toArray(), duration);
    result["pulse_regions"] = a["pulse_regions"];
    double gaps = 0, overlaps = 0, previous = 0;
    for (const auto item : report["selected_sections"].toArray()) {
        const auto choice = item.toObject();
        const double start = choice["start"].toDouble(-1), end = choice["end"].toDouble(-1);
        check(start >= 0 && end > start && end <= duration + 1e-5, "Invalid section extent");
        gaps += std::max(0., start - previous);
        overlaps += std::max(0., previous - start);
        previous = end;
    }
    result["source_gap_seconds"] = gaps + std::max(0., duration - previous);
    result["source_overlap_seconds"] = overlaps;
    if (ref.contains("sections")) {
        const auto expected = times(ref["sections"], duration);
        for (const QString key : {"structures", "selected_sections"}) {
            const auto sections = key == "structures" ? a[key] : report[key];
            check(sections.isArray(), "Missing sections");
            QJsonArray starts;
            const auto entries = sections.toArray();
            for (int i = 1; i < entries.size(); ++i) starts.append(entries[i].toObject()["start"]);
            result[key] = events(expected, times(starts, duration), .5);
        }
    }
    for (const auto key : {"kick", "snare"}) {
        if (!ref.contains(key)) continue;
        check(a["drums"].isArray(), "Missing drums");
        Times hits;
        for (const auto item : a["drums"].toArray()) {
            const auto hit = item.toObject();
            if (hit["lane"].toString().toLower() == key) hits.push_back(hit["time"].toDouble());
        }
        std::sort(hits.begin(), hits.end());
        result[key] = events(times(ref[key], duration), hits, .050);
    }
    scoreInstruments(ref, a, models, result);
    if (ref.contains("chords")) {
        const auto reference = spans(ref["chords"], duration);
        result["final_chords"] = harmonyScore(reference, spans(a["chords"], duration));
        // Repeat the adapter on the identical stem mix, before bass fusion and grid snapping.
        const auto stems = QFileInfo(directory).filesystemFilePath() / "stems";
        const auto mix = mixMono(readWav(stems / "other.wav"), readWav(stems / "bass.wav"));
        const auto root = QFileInfo(models).filesystemFilePath();
        Jiang model(root / "jiang.onnx", 4);
        Spans raw;
        const auto adapter = Jiang::decode(model.predict(mix));
        for (const auto& c : adapter.chords)
            raw.push_back({c.start, c.end, chord(QString::fromStdString(c.label))});
        result["jiang_replay_device"] = "cpu";
        result["worker_chord_model"] = report["configuration"].toObject()["settings"].toObject()["chord_model"];
        result["jiang"] = harmonyScore(reference, raw);
    }
    return result;
}

QJsonObject compareModels(const QJsonObject& ref, double duration, const QString& folder,
                          const QJsonObject& alternate)
{
    const bool original = alternate["original"].toBool();
    const QString file = original ? ref["audio"].toString() : folder + "/chord-source.wav";
    const auto path = QFileInfo(file).filesystemFilePath();
    const auto digest = QString::fromStdString(sha256File(path));
    const auto reference = spans(ref["chords"], duration);
    QJsonObject scores;
    for (auto item : alternate["cases"].toArray()) {
        const auto sample = item.toObject();
        if (sample["id"] != ref["id"]) continue;
        check(sample["sha256"] == ref["sha256"] && sample["input_sha256"] == digest,
              "Experiment used a different recording");
        const auto predictions = sample["predictions"].toObject();
        for (auto it = predictions.begin(); it != predictions.end(); ++it)
            scores[it.key()] = harmonyScore(reference, spans(it.value().toObject()["chords"], duration));
    }
    check(!scores.isEmpty(), "Missing alternate predictions");
    return scores;
}

void captureChords(const QJsonArray& cases, const QDir& run, const QString& models, const QDir& out)
{
    const auto root = QFileInfo(models).filesystemFilePath();
    const bool original = qEnvironmentVariableIsSet("JAM2_TASTE_ORIGINAL");
    QJsonArray samples;
    for (const auto item : cases) {
        const auto ref = item.toObject();
        if (!ref.contains("chords")) continue;
        const auto hash = ref["sha256"].toString();
        const auto path = QFileInfo(original ? ref["audio"].toString() :
            run.filePath("analysis/sources/"+hash+"/chord-source.wav")).filesystemFilePath();
        const auto digest = QString::fromStdString(sha256File(path));
        check(!original || digest == hash, "Changed chord source");
        const auto audio = readWav(path);
        std::cout << "Comparing " << ref["id"].toString().toStdString() << std::endl;
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        Jiang model(root / "jiang.onnx", 4);
        Matrix spectrum;
        const bool captureSpectrum = qEnvironmentVariableIsSet("JAM2_TASTE_SPECTRUM");
        const auto prediction = model.predict(audio, captureSpectrum ? &spectrum : nullptr);
        const auto analysis = Jiang::decode(prediction);
        const auto end = Clock::now();
        if (captureSpectrum) {
            QSaveFile features(out.filePath(digest+".chroma.f32"));
            const auto size = qint64(spectrum.values.size()*sizeof(float));
            check(spectrum.columns == 144 && features.open(QIODevice::WriteOnly) &&
                features.write(reinterpret_cast<const char*>(spectrum.values.data()), size) == size &&
                features.commit(), "Cannot save log spectrum");
        }
        QSaveFile data(out.filePath(digest+".f32"));
        const auto& p = prediction.probabilities.values;
        const auto bytes = qint64(p.size()*sizeof(float));
        check(data.open(QIODevice::WriteOnly) && data.write(reinterpret_cast<const char*>(p.data()),bytes)==bytes &&
              data.commit(), "Cannot save posterior");
        const auto serialize = [](const ChordAnalysis& a, double seconds) {
            QJsonArray chords;
            for (const auto& c : a.chords)
                chords.append(QJsonObject{{"start",c.start},{"end",c.end},{"label",QString::fromStdString(c.label)},
                                          {"margin",c.confidenceMargin}});
            return QJsonObject{{"chords",chords},{"seconds",seconds},{"inference",a.inferenceSeconds},
                               {"features",a.preprocessingSeconds},{"decode",a.postprocessingSeconds}};
        };
        samples.append(QJsonObject{{"id",ref["id"]},{"sha256",hash},{"input_sha256",digest},
            {"duration",prediction.duration},{"predictions",QJsonObject{
                {"jiang",serialize(analysis,std::chrono::duration<double>(end-start).count())}}}});
    }
    QSaveFile output(out.filePath("predictions.json"));
    const auto bytes = QJsonDocument(QJsonObject{{"original",original},{"cases",samples},
        {"jiang_sha256",QString::fromStdString(sha256File(root / "jiang.onnx"))}}).toJson();
    check(output.open(QIODevice::WriteOnly) && output.write(bytes)==bytes.size() && output.commit(),
          "Cannot save chord evidence");
}

// Count complete bars with both endpoints matched and no extra downbeat
// between them. A half-time grid cannot score perfectly by matching a subset.
int completeBars(const Times& expected, const Times& detected)
{
    int result = 0;
    std::size_t j = 0;
    for (std::size_t i = 1; i < expected.size(); ++i) {
        while (j < detected.size() && detected[j] < expected[i-1] - .070) ++j;
        if (j+1 < detected.size() && std::abs(detected[j]-expected[i-1]) <= .070 &&
            std::abs(detected[j+1]-expected[i]) <= .070) {
            ++result;
            ++j;
        }
    }
    return result;
}

QJsonObject rhythmScore(const QJsonObject& ref, double duration, const Analysis& a)
{
    const auto beats = times(ref["beats"], duration);
    const auto bars = times(ref["downbeats"], duration);
    check(!beats.empty() && !bars.empty(), "Missing rhythm labels");
    QJsonArray regions;
    for (const auto& r : a.pulseRegions)
        regions.append(QJsonObject{{"start", r.start}, {"pulses", r.pulses}, {"bpm", r.bpm},
                                   {"support", r.supportingBars}});
    QJsonObject row{{"beats", events(beats, a.beats, .070)}, {"downbeats", events(bars, a.downbeats, .070)},
                    {"bars", int(bars.size())-1}, {"complete", completeBars(bars, a.downbeats)},
                    {"detected_bpm", a.detectedBpm}, {"detected_pulses", a.beatsPerBar},
                    {"pulse_regions", regions}};
    if (ref.contains("signature_changes"))
        row["region_changes"] = regionScore(ref["signature_changes"].toArray(), regions, duration);
    auto seconds = [](const auto& values) {
        QJsonArray array;
        for (auto t : values) array.append(t);
        return array;
    };
    row["beat_times"] = seconds(a.beats);
    row["bar_times"] = seconds(a.downbeats);
    return row;
}

void rhythmBenchmark(const QJsonArray& cases, const QDir& root, const QString& models, const QDir& out)
{
    using Clock = std::chrono::steady_clock;
    const auto elapsed = [](auto from) { return std::chrono::duration<double>(Clock::now()-from).count(); };
    const auto base = QFileInfo(models).filesystemFilePath();
    const auto extra = qEnvironmentVariable("JAM2_EXPLORE_MODELS", models);
    const auto other = QFileInfo(extra).filesystemFilePath();
    const InferenceOptions options{qEnvironmentVariableIntValue("JAM2_TEST_DIRECTML") != 0};
    const auto start = Clock::now();
    Acceleration ba(base, Workload::Tempo, 0, options), ea(other, Workload::Explore, 0, options);
    BeatThis beat(base / "beat_this.onnx", 4, &ba);
    ExploreThis explore(other / "explore_this.onnx", 4, &ea);
    const auto load = elapsed(start);
    QJsonArray results;
    std::unique_ptr<BeatThis> shortModel;
    for (const auto item : cases) {
        const auto ref = item.toObject();
        const auto id = ref["id"].toString();
        std::cout << "Rhythm " << id.toStdString() << std::endl;
        const auto file = QFileInfo(root, ref["audio"].toString()).filesystemFilePath();
        check(ref["sha256"].toString() == QString::fromStdString(sha256File(file)), "Rhythm WAV changed");
        const auto audio = readWav(file);
        const auto duration = double(audio.frames()) / audio.sampleRate;
        auto tick = Clock::now();
        const auto input = rhythmSpectrogram(audio);
        const double features = elapsed(tick);
        // A short window falls back to CPU. Keep the long-song session alive.
        const bool shortWindow = input.rows < BeatThis::fullInputFrames;
        if (shortWindow && !shortModel) shortModel = std::make_unique<BeatThis>(base / "beat_this.onnx", 4);
        tick = Clock::now();
        const auto raw = (shortWindow ? *shortModel : beat).analyzeSpectrogram(input);
        const auto bt = elapsed(tick);
        tick = Clock::now();
        const auto tatums = explore.predict(input);
        const auto et = elapsed(tick);
        auto threshold = decodeTatums(tatums, int(input.rows), PulseDecoder::Threshold);
        auto sequence = decodeTatums(tatums, int(input.rows), PulseDecoder::Sequence);
        const auto decoding = elapsed(tick) - et;
        threshold.onsetStrength = sequence.onsetStrength = raw.onsetStrength;
        QJsonObject row{{"id", id}, {"sha256", ref["sha256"]}, {"seconds", duration},
            {"features_seconds", features}, {"beat_seconds", bt}, {"explore_seconds", et},
            {"decoding_seconds", decoding}, {"beat_device", shortWindow ? "cpu" : ba.device(Network::Beat)},
            {"explore_device", ea.device(Network::Explore)}, {"bpm", ref["bpm"]}, {"pulses", ref["pulses"]}};
        const auto evaluate = [&](const BeatAnalysis& evidence, const QString& key) {
            Analysis a;
            trackPulse(audio, evidence, a);
            row[key] = rhythmScore(ref, duration, a);
            return a;
        };
        const auto baseline = evaluate(raw, "baseline");
        evaluate(threshold, "threshold");
        const auto second = evaluate(sequence, "sequence");
        auto enhanced = baseline;
        row["meter_change"] = recoverMeterPassages(input,raw.onsetStrength,enhanced,nullptr);
        row["single"] = rhythmScore(ref,duration,enhanced);
        const bool tried = needsSecondGrid(baseline,raw.onsetStrength);
        row["tried"] = tried;
        const bool useExplore = tried && preferExploreGrid(baseline, second, raw.onsetStrength);
        row["selected"] = useExplore;
        auto combined = useExplore ? second : baseline;
        row["combined_change"] = recoverMeterPassages(input,raw.onsetStrength,combined,!tried ? nullptr : useExplore ? &baseline : &second);
        row["combined"] = rhythmScore(ref,duration,combined);
        results.append(row);
    }
    QSaveFile output(out.filePath("rhythm.json"));
    const auto bytes = QJsonDocument(QJsonObject{{"cases",results},{"load_seconds",load},
        {"beat_sha256",QString::fromStdString(sha256File(base / "beat_this.onnx"))},
        {"explore_sha256",QString::fromStdString(sha256File(other / "explore_this.onnx"))}}).toJson();
    check(output.open(QIODevice::WriteOnly) && output.write(bytes)==bytes.size() && output.commit(),
        "Cannot save rhythm comparison");
}

// Replay the post-transcription decisions on identical evidence. Cached
// drum output may omit hits removed by repair, so confirm selected changes
// in a fresh worker run before treating them as end-to-end improvements.
void contextBenchmark(const QJsonArray& cases, const QDir& root, const QDir& out)
{
    QJsonArray rows;
    for (const auto item : cases) {
        const auto ref = item.toObject();
        const auto hash = ref["sha256"].toString();
        const QDir source(root.filePath("analysis/sources/"+hash));
        const auto report = readObject(source.filePath("analysis.json"));
        const auto input = report["input"].toObject();
        check(!hash.isEmpty() && input["sha256"] == hash, "Mismatched source");
        const double duration = input["duration_seconds"].toDouble();
        const auto recorded = report["analysis"].toObject();
        Analysis a;
        a.beats = times(recorded["beats"], duration);
        a.downbeats = times(recorded["downbeats"], duration);
        a.bpm = recorded["bpm"].toDouble();
        a.detectedBpm = report["detected_bpm"].toDouble();
        a.beatsPerBar = recorded["beats_per_bar"].toInt();
        for (const auto v : recorded["pulse_regions"].toArray()) {
            const auto x = v.toObject();
            a.pulseRegions.push_back({x["start"].toDouble(),x["bpm"].toDouble(),
                x["pulses"].toInt(),x["supporting_bars"].toInt()});
        }
        for (const auto v : recorded["drums"].toArray()) {
            const auto x = v.toObject();
            if (x["provenance"]=="detected")
                a.drums.push_back({x["time"].toDouble(),x["lane"].toString().toStdString()});
        }
        for (const auto v : recorded["bass"].toArray()) {
            const auto x = v.toObject();
            a.bass.push_back({x["start"].toDouble(),x["end"].toDouble(),x["midi"].toInt()});
        }
        for (const auto v : report["chroma_chords"].toArray()) {
            const auto x = v.toObject();
            ChordEvidence window;
            window.start = x["start"].toDouble();
            window.end = x["end"].toDouble();
            const auto profile = x["profile"].toArray();
            check(profile.size()==12, "Missing pitch profile");
            for (int i = 0; i < 12; ++i) window.profile[i] = profile[i].toDouble();
            a.chordEvidence.push_back(window);
        }
        for (const auto& key : {"structures","chords"}) {
            auto& labels = QString(key)=="structures" ? a.structures : a.chords;
            for (const auto v : recorded[key].toArray()) {
                const auto x = v.toObject();
                labels.push_back({x["start"].toDouble(),x["end"].toDouble(),
                    x["label"].toString().toStdString(),x["confidence"].toDouble()});
            }
        }
        const auto score = [&]{
            auto r = rhythmScore(ref,duration,a);
            if (ref.contains("chords")) {
                Spans chords;
                for (const auto& c : a.chords)
                    chords.push_back({c.start,c.end,chord(QString::fromStdString(c.label))});
                r["final_chords"] = harmonyScore(spans(ref["chords"],duration),chords);
            }
            Times starts;
            QJsonArray boundaries;
            for (size_t j = 1; j < a.structures.size(); ++j) {
                starts.push_back(a.structures[j].start);
                boundaries.append(a.structures[j].start);
            }
            r["cuts"] = boundaries;
            if (ref.contains("sections")) r["structures"] = events(times(ref["sections"],duration),starts,.5);
            return r;
        };
        QJsonObject row{{"id",ref["id"]},{"sha256",hash},{"baseline",score()}};
        std::map<std::string,AudioBuffer> stems;
        if (duration >= 48) {
            const auto path = QFileInfo(source.filePath("stems")).filesystemFilePath();
            for (const std::string name : {"drums","other","bass"})
                stems[name] = readWav(path/(name+".wav"));
        }
        const auto start = std::chrono::steady_clock::now();
        const auto review = reviewSong(a,duration,stems);
        row["rhythm_changes"] = review.rhythmChanges;
        const auto original = a.chords;
        row["chord_changes"] = reviewRepeatedChords(a);
        QJsonArray edits;
        for (size_t j = 0; j < original.size(); ++j) {
            if (original[j].label == a.chords[j].label) continue;
            edits.append(QJsonObject{{"start",original[j].start},
                {"old",QString::fromStdString(original[j].label)},
                {"new",QString::fromStdString(a.chords[j].label)}});
        }
        row["edits"] = edits;
        applyReturnBoundaries(a,review.boundaries,duration);
        row["seconds"] = std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
        row["review"] = score();
        rows.append(row);
    }
    QSaveFile output(out.filePath("context.json"));
    const auto bytes = QJsonDocument(QJsonObject{{"cases",rows}}).toJson();
    check(output.open(QIODevice::WriteOnly) && output.write(bytes)==bytes.size() && output.commit(),
        "Cannot save context comparison");
}

void benchmark(const QString& directory, const QString& models)
{
    const QDir root(directory);
    const auto run = readObject(root.filePath("references.json"));
    const auto cases = run["cases"].toArray();
    check(!cases.isEmpty(), "Empty benchmark");
    const auto context = qEnvironmentVariable("JAM2_TASTE_CONTEXT");
    if (!context.isEmpty()) {
        check(QDir(context).exists() && QDir(context).isEmpty(), "Use an empty context output directory");
        return contextBenchmark(cases, root, QDir(context));
    }
    const auto rhythm = qEnvironmentVariable("JAM2_TASTE_RHYTHM");
    if (!rhythm.isEmpty()) {
        check(QDir(rhythm).exists() && QDir(rhythm).isEmpty(), "Use an empty rhythm output directory");
        return rhythmBenchmark(cases, root, models, QDir(rhythm));
    }
    const auto jiang = QFileInfo(models).filesystemFilePath() / "jiang.onnx";
    const auto expected = run["models"].toObject()["jiang.onnx"].toString();
    if (!expected.isEmpty())
        check(QString::fromStdString(sha256File(jiang)) == expected, "Jiang weights differ from analysis");
    const auto capture = qEnvironmentVariable("JAM2_TASTE_CAPTURE");
    if (!capture.isEmpty()) {
        check(QDir(capture).exists() && QDir(capture).isEmpty(), "Use an empty capture directory");
        return captureChords(cases, root, models, QDir(capture));
    }
    QJsonArray rows;
    const auto experiment = qEnvironmentVariable("JAM2_TASTE_EXPERIMENT");
    const auto alternate = experiment.isEmpty() ? QJsonObject{} :
        readObject(QDir(experiment).filePath("predictions.json"));
    const bool captured = alternate.contains("jiang_sha256");
    const bool quick = alternate["original"].toBool() && alternate.contains("worker");
    if (captured)
        check(QString::fromStdString(sha256File(jiang)) == alternate["jiang_sha256"].toString(),
              "Changed Jiang weights");
    for (qsizetype i = 0; i < cases.size(); ++i) {
        const auto ref = cases.at(i).toObject();
        std::cout << "Scoring " << ref["id"].toString().toStdString() << std::endl;
        const QString hash = ref["sha256"].toString();
        check(hash.size() == 64 && hash == QString::fromStdString(
            sha256File(QFileInfo(ref["audio"].toString()).filesystemFilePath())), "Changed reference audio");
        const auto folder = root.filePath("analysis/sources/" + hash);
        if ((captured || quick) && !ref.contains("chords")) continue;
        QJsonObject row;
        if (captured || quick) {
            const auto audio = readWav(QFileInfo(ref["audio"].toString()).filesystemFilePath());
            row = {{"id",ref["id"]},{"sha256",hash},{"seconds",double(audio.frames())/audio.sampleRate}};
        } else {
            row = score(ref, readObject(folder + "/analysis.json"), folder, models);
        }
        if (!experiment.isEmpty() && ref.contains("chords"))
            row["comparison"] = compareModels(ref, row["seconds"].toDouble(), folder, alternate);
        row["retried_without_stretch"] = root.exists(QString("request-%1-unstretched.json").arg(i));
        rows.append(row);
    }
    QSaveFile output((experiment.isEmpty() ? root : QDir(experiment)).filePath("scores.json"));
    const auto bytes = QJsonDocument(QJsonObject{{"cases", rows}, {"worker", run["worker"]},
        {"models", run["models"]}, {"options", run["options"]}}).toJson();
    check(output.open(QIODevice::WriteOnly) && output.write(bytes) == bytes.size() && output.commit(),
          "Cannot write benchmark scores");
}

void metricTests()
{
    check(completeBars({0,2,4,6}, {0,2.03,3.,4,6}) == 2 &&
          completeBars({0,2,4,6}, {0,4}) == 0 && completeBars({0,2}, {}) == 0,
          "Both bar boundaries and no extra downbeats are required");
    const QJsonObject four{{"start",0.},{"bpm",120},{"pulses",4}};
    const QJsonObject three{{"start",8.},{"bpm",90},{"pulses",3}};
    const QJsonObject half{{"start",8.},{"bpm",45},{"pulses",3}};
    const auto mixed = regionScore({four,three}, {four,half}, 16.);
    check(mixed["matched"].toInt() == 1 && mixed["grouping_fraction"].toDouble() == 1. &&
          mixed["tempo_and_grouping_fraction"].toDouble() == .5 &&
          mixed["half_or_double_fraction"].toDouble() == .5 &&
          regionScore({four}, {}, 16.)["grouping_fraction"].toDouble() == 0.,
          "Measure boundaries, time-weighted grouping, tempo factors and missing regions separately");
    auto compound = four;
    compound["start"] = 8.;
    compound["signature"] = "12/8";
    const auto samePulse = regionScore({four,compound}, {four}, 16.);
    check(samePulse["expected"].toInt(-1) == 0 && samePulse["grouping_fraction"].toDouble() == 1.,
          "a change to compound notation alone does not require a new pulse region");
    const auto pitches = instrumentEvents({{"40",{.1,.4}}}, {{"40",{.11}}, {"52",{.4}}}, false);
    check(pitches["f1"].toDouble() == .5 && drumGroup(40) == drumGroup(QStringLiteral("Snare")) &&
          drumGroup(36) != drumGroup(38), "An octave or lane error cannot count as an onset match");
    const auto e = events({0, .5, 1}, {.02, .46, .51, 1.08}, .070);
    check(e["matched"].toInt() == 2 && std::abs(e["mae_ms"].toDouble() - 15) < 1e-8 &&
          std::abs(e["f1"].toDouble() - 4.0 / 7) < 1e-8, "One-to-one assignment");
    check(events({0, .1}, {.06, .17}, .070)["matched"].toInt() == 2, "Tolerance boundary");
    check(events({1}, {}, .5)["f1"].toDouble(-1) == 0 && !events({}, {}, .5).contains("f1"),
          "Empty detections");
    check(chord("Cm6/9/E").bass == 4 && chord("Cm6/9/E") != chord("Cm6/E") &&
          chord("C#11").root == 0 && chord("C#7").root == 1, "Compound qualities and raised elevenths");
    check(chord("Bb:maj6/3") == chord("A#6") && chord("D:hdim7") == chord("Dm7b5") &&
          chord("C:9") != chord("C7") && chord("C:maj6") != chord("Cm"), "Quality aliases");
    const auto h = harmonyScore({{0, 3, chord("C")}, {3, 4, chord("Fm")}, {4, 5, chord("N")}},
                                {{0, 1, chord("C")}, {1, 3, chord("C7")}});
    check(h["root"].toDouble() == .75 && h["root_and_quality"].toDouble() == .25,
          "Duration weighting and missing predictions");
    check(changes({{0, 1, chord("C")}, {1, 2, chord("C/E")}, {2, 3, chord("C7")}}) == Times{2},
          "A repeated chord or changed inversion alone is not a quality change");
    const auto inv = harmonyScore({{0, 3, chord("C:maj/3")}},
        {{0, 1, chord("C/E")}, {1, 3, chord("C")}});
    check(inv["root_and_quality"].toDouble() == 1 && inv["inverted_seconds"].toDouble() == 3 &&
          inv["inversion_accuracy"].toDouble() == 1./3, "Separate inversion agreement");
    const auto voice = harmonyScore({{0, 1, chord("D:9(*5)")}, {1, 2, chord("G:min7(*1)")}},
                                   {{0, 1, chord("D9")}, {1, 2, chord("Gm7")}});
    check(voice["root_and_quality"].toDouble() == 0 && voice["root_and_identity"].toDouble() == 1 &&
          identity(chord("F:7(#9,*5)")) == "7#9" && identity(chord("F:7(#9,*5)")) != "7",
          "Report omitted notes independently and preserve alterations");
    const auto limited = harmonyScore({{0, 1, chord("C:maj6")}, {1, 4, chord("C9")}},
                                      {{0, 1, chord("C6")}, {1, 4, chord("C7")}});
    check(limited["btc_vocabulary_fraction"].toDouble() == .25 &&
          limited["btc_vocabulary_accuracy"].toDouble() == 1 &&
          limited["root_and_quality"].toDouble() == .25 &&
          !harmonyScore({{0, 1, chord("Cm9")}}, {}).contains("btc_vocabulary_accuracy"),
          "Unsupported extensions must stay visible in the full score");
    auto rejects = [](auto operation) {
        try { operation(); } catch (const std::runtime_error&) { return; }
        throw std::runtime_error("Accepted invalid reference");
    };
    rejects([] { times(QJsonArray{.4, .3}, 1); });
    rejects([] { times(QJsonArray{0, 4}, 2); });
    rejects([] { spans(QJsonArray{QJsonObject{{"start", 1}, {"end", .5}, {"label", "F"}}}, 2); });
    rejects([] { chord("?"); });

    const QJsonObject reference{{"sha256", "fixture"}, {"beats", QJsonArray{0, .5, 1}},
        {"downbeats", QJsonArray{0}}, {"sections", QJsonArray{1}}, {"bpm", 120}, {"pulses", 3}};
    const QJsonArray boundaries{QJsonObject{{"start", 0}}, QJsonObject{{"start", 1.4}}};
    const QJsonObject analysis{{"beats", QJsonArray{0, .52}}, {"downbeats", QJsonArray{0}},
        {"beats_per_bar", 4}, {"bpm", 121}, {"structures", boundaries}};
    const QJsonObject report{{"input", QJsonObject{{"sha256", "fixture"}, {"duration_seconds", 2}}},
        {"detected_bpm", 120.75}, {"analysis", analysis}, {"selected_sections", QJsonArray{
            QJsonObject{{"start", .25}, {"end", 1.5}}, QJsonObject{{"start", 1.25}, {"end", 1.75}}}}};
    const auto row = score(reference, report, {}, {});
    check(row["bpm_absolute_error"].toDouble() == .75 && !row["pulse_count_correct"].toBool(true) &&
          row["beats"].toObject()["matched"].toInt() == 2 && !row.contains("final_chords") &&
          row["structures"].toObject()["matched"].toInt() == 1 &&
          row["source_gap_seconds"].toDouble() == .5 && row["source_overlap_seconds"].toDouble() == .25 &&
          row["selected_sections"].toObject()["matched"].toInt(-1) == 1, "Worker report scoring");
    rejects([&] { score(reference, {}, {}, {}); });
}
} // namespace

int main(int argc, char** argv)
{
    try {
        metricTests();
        if (argc == 2) {
            const auto directory = qEnvironmentVariable("JAM2_TASTE_RUN");
            if (directory.isEmpty()) return 77;
            benchmark(directory, QString::fromLocal8Bit(argv[1]));
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
