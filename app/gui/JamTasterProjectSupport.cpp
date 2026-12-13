#include "JamTasterProjectSupport.hpp"

#include "ContentLimits.hpp"
#include "BeatGridModel.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QUuid>
#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace jam2::gui {

namespace {
struct ChordDestination {
    int section;
    QVector<double> boundaries;
};

QJsonObject readReport(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024 * 1024) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

// Before source_beat_seconds was saved, exports recorded either a fixed
// grid, a uniform stretch or an audio warp anchored at each barline.
// Interpolate inside each bar just as the original renderer did.
QVector<double> legacyBeatGrid(const QJsonObject& range, const QJsonObject& info, const QJsonArray& beats,
                               const QJsonObject& timing)
{
    const int count = range["beats"].toInt();
    const double start = range["start"].toDouble(-1);
    double end = range["end"].toDouble(-1);
    if (!info["time_stretch_enabled"].toBool(true)) end = start + info["fixed_grid_seconds"].toDouble();
    if (!(start >= 0 && end > start && count > 0)) return {};
    const int anchors = info["warp_anchor_count"].toInt();
    const int offset = range["first_beat"].toInt(-1);
    if (anchors > 2 && (offset < 0 || offset > beats.size() - count)) return {};

    const auto changes = timing["meter_changes"].toArray();
    int pulses = timing["beats_per_bar"].toInt();
    int change = 0, bar = 1;
    QVector<double> grid{start};
    for (int first = 0; first < count; ++bar) {
        if (change < changes.size() && changes[change].toObject()["bar"].toInt() == bar)
            pulses = changes[change++].toObject()["beats_per_bar"].toInt();
        if (anchors > 2 && (pulses < 1 || pulses > 16)) return {};
        const int last = anchors > 2 ? std::min(first + pulses, count) : count;
        const double left = grid.back();
        const double right = last == count ? end : beats[offset + last].toDouble(-1);
        for (int i = first + 1; i <= last; ++i)
            grid.append(std::lerp(left, right, double(i - first) / (last - first)));
        first = last;
    }
    if (anchors > 2 && bar != anchors) return {};
    return grid;
}

bool matchingSections(const BeatGridModel& model, const FoundChords& found,
                      QVector<ChordDestination>& destinations)
{
    if (found.convertedSong.isEmpty()) return true;
    const QDir folder(found.convertedSong);
    const auto files = folder.entryList({"*.jamjar"}, QDir::Files);
    if (files.size() != 1) return false;
    const auto song = readReport(folder.filePath(files.front()));
    const auto sections = song["sections"].toArray();
    const auto banks = song["looper"].toObject()["banks"].toArray();
    const auto report = readReport(folder.filePath("../../analysis.json"));
    if (report["input"].toObject()["sha256"].toString() != found.sourceHash) return false;
    const auto selected = report["selected_sections"].toArray();
    const auto analysis = report["analysis"].toObject();
    const auto beats = analysis["beats"].toArray();
    if (selected.isEmpty() || sections.size() < selected.size()) return false;
    for (int i = 0; i < selected.size(); ++i) {
        const auto source = sections[i].toObject();
        const auto range = selected[i].toObject();
        const auto id = source["id"].toString();
        if (id.isEmpty()) return false;
        const auto& current = model.sections();
        const auto it =
            std::find_if(current.begin(), current.end(), [&](const auto& s) { return s.id == id; });
        if (it == current.end()) continue;
        const int n = range["beats"].toInt();
        if (it->beats != n || source["beats"].toInt() != n) return false;
        const auto info = report["quantization"].toObject()[source["label"].toString()].toObject();
        QVector<double> grid;
        for (const auto value : info["source_beat_seconds"].toArray()) grid.append(value.toDouble(-1));
        if (grid.isEmpty() && !info.contains("source_beat_seconds"))
            grid = legacyBeatGrid(range, info, beats, banks.at(i).toObject()["timing"].toObject());
        destinations.append({int(it - current.begin()), std::move(grid)});
    }
    return true;
}

// Sample the centre of each existing subdivision. A span crossing a
// section boundary gets a fresh onset so the section also loops alone.
bool putChords(SongSection& section, const QVector<double>& times,
    const QVector<FoundChord>& events, bool& placed)
{
    if (times.size() != section.beats + 1 || times.front() < 0) return false;
    int event = 0, previous = -1;
    for (int i = 0; i < section.beats; ++i) {
        if (!(times[i + 1] > times[i])) return false;
        auto& pattern = section.musicalPatterns[i];
        bool touched = false, sounding = false;
        QString first;
        for (int j = 0; j < pattern.division; ++j) {
            const double t = std::lerp(times[i], times[i + 1], (j + .5) / pattern.division);
            if (t >= events.back().end) break;
            touched = true;
            while (event < events.size() && events[event].end <= t) ++event;
            auto& step = pattern.chords[j];
            step = {};
            if (event == events.size() || events[event].start > t || events[event].label == "-") {
                previous = -1;
                continue;
            }
            sounding = placed = true;
            if (previous == event)
                step.state = MusicalStepState::Hold;
            else {
                step.state = MusicalStepState::Onset;
                step.value = events[event].label;
                if (first.isEmpty()) first = step.value;
            }
            previous = event;
        }
        if (touched) section.chords[i] = sounding ? first : QStringLiteral("-");
    }
    return true;
}
} // namespace

bool applyFoundChords(BeatGridModel& model, const FoundChords& found, int active,
                      const QVector<double>& activeBeatTimes, QString& error)
{
    double previous = 0;
    for (const auto& chord : found.events) {
        if (!(chord.start >= previous && chord.end > chord.start) || chord.label.isEmpty()) {
            error = QStringLiteral("Invalid chord intervals. Run Find Chords again.");
            return false;
        }
        previous = chord.end;
    }
    QVector<ChordDestination> destinations;
    if (found.events.isEmpty() || found.sourceHash.isEmpty() ||
        !matchingSections(model, found, destinations)) {
        error = QStringLiteral(
            "The saved chord analysis and section layout no longer match. Please analyse the WAV again.");
        return false;
    }
    if (destinations.isEmpty()) destinations.append({active, activeBeatTimes});
    // A matched section can be entirely silent. Require an onset across
    // the whole selection before committing any of the changes.
    bool placed = false;
    auto updated = model;
    for (const auto& dst : destinations) {
        if (dst.section < 0 || dst.section >= model.sections().size()) {
            error = QStringLiteral("No active section is available for these chords.");
            return false;
        }
        auto section = model.section(dst.section);
        if (!putChords(section, dst.boundaries, found.events, placed) ||
            !updated.replaceSection(dst.section, std::move(section))) {
            error = QStringLiteral("The detected chords do not fit the current section grid.");
            return false;
        }
    }
    if (!placed) {
        error = QStringLiteral("No detected chord falls within these sections.");
        return false;
    }
    model = std::move(updated);
    return true;
}

bool appendJamTasterReferenceSection(
    QJsonObject& song,
    QJsonObject lane,
    QString& error)
{
    QJsonArray sections = song.value(QStringLiteral("sections")).toArray();
    QJsonObject looper = song.value(QStringLiteral("looper")).toObject();
    QJsonArray banks = looper.value(QStringLiteral("banks")).toArray();
    if (sections.isEmpty() || banks.isEmpty() ||
        sections.size() >= jam2::application::limits::kMaximumSongSections) {
        error = QStringLiteral(
            "There is no free section for the original reference WAV. Remove a section "
            "or choose to delete the source instead.");
        return false;
    }

    const QJsonObject firstBank = banks.first().toObject();
    QJsonObject timing = firstBank.value(QStringLiteral("timing")).toObject();
    const int bpm = qBound(20, timing.value(QStringLiteral("bpm")).toInt(120), 400);
    const int meter = qBound(
        2, timing.value(QStringLiteral("beats_per_bar")).toInt(4), 12);
    const qint64 frames = lane.value(QStringLiteral("source_frames"))
        .toVariant().toLongLong();
    const int sampleRate = lane.value(QStringLiteral("sample_rate")).toInt(48000);
    const double duration = sampleRate > 0
        ? frames / static_cast<double>(sampleRate)
        : 0.0;
    const int rawBeats = qMax(
        jam2::application::limits::kMinimumBeatsPerSection,
        static_cast<int>(std::ceil(duration * bpm / 60.0)));
    const int beats = ((rawBeats + meter - 1) / meter) * meter;
    if (beats > jam2::application::limits::kMaximumBeatsPerSection) {
        error = QStringLiteral(
            "The original recording is longer than Jam2's 512-beat section limit.");
        return false;
    }

    QJsonArray strings;
    QJsonArray beatPatterns;
    QJsonArray musicalPatterns;
    QJsonArray emptyDrumLanes;
    for (int drumLane = 0; drumLane < 10; ++drumLane) {
        emptyDrumLanes.append(QString());
    }
    const auto restSteps = [] {
        QJsonArray result;
        for (int index = 0; index < 4; ++index) {
            result.append(QJsonObject{
                {QStringLiteral("state"), QStringLiteral("rest")},
                {QStringLiteral("value"), QString()},
                {QStringLiteral("velocity"), 96},
            });
        }
        return result;
    };
    for (int beat = 0; beat < beats; ++beat) {
        strings.append(QString());
        beatPatterns.append(QJsonObject{
            {QStringLiteral("division"), 4},
            {QStringLiteral("lanes"), emptyDrumLanes},
        });
        musicalPatterns.append(QJsonObject{
            {QStringLiteral("division"), 4},
            {QStringLiteral("chords"), restSteps()},
            {QStringLiteral("bass"), restSteps()},
            {QStringLiteral("melody"), restSteps()},
            {QStringLiteral("support"), restSteps()},
        });
    }

    const int index = sections.size();
    const QString label(QChar(QLatin1Char('A').unicode() + index));
    sections.append(QJsonObject{
        {QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("label"), label},
        {QStringLiteral("name"), QStringLiteral("Original Reference")},
        {QStringLiteral("beats"), beats},
        {QStringLiteral("targets"), strings},
        {QStringLiteral("beat_notes"), strings},
        {QStringLiteral("lyrics"), strings},
        {QStringLiteral("chords"), strings},
        {QStringLiteral("beat_patterns"), beatPatterns},
        {QStringLiteral("musical_patterns"), musicalPatterns},
        {QStringLiteral("drum_kit"), QStringLiteral("acoustic")},
        {QStringLiteral("generated_kind"), QString()},
    });

    lane.insert(QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces));
    lane.insert(QStringLiteral("name"), QStringLiteral("Original Source (muted)"));
    lane.insert(QStringLiteral("muted"), true);
    lane.insert(QStringLiteral("solo"), false);
    lane.insert(QStringLiteral("loop_enabled"), false);
    lane.insert(QStringLiteral("local_only"), false);
    lane.insert(QStringLiteral("origin_kind"), QStringLiteral("imported"));
    timing.insert(QStringLiteral("bpm"), bpm);
    timing.insert(QStringLiteral("beats_per_bar"), meter);
    // A reference spans the whole source. Bank A's later bars are local to A.
    timing.remove(QStringLiteral("meter_changes"));
    timing.insert(QStringLiteral("version"), 1);
    timing.insert(QStringLiteral("inherits_bank_a"), true);
    banks.append(QJsonObject{
        {QStringLiteral("id"), label},
        {QStringLiteral("lanes"), QJsonArray{lane}},
        {QStringLiteral("timing"), timing},
    });
    looper.insert(QStringLiteral("banks"), banks);
    song.insert(QStringLiteral("sections"), sections);
    song.insert(QStringLiteral("looper"), looper);
    error.clear();
    return true;
}

} // namespace jam2::gui
