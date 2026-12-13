#include "JamTasterProjectSupport.hpp"

#include "ContentLimits.hpp"
#include "BeatGridModel.hpp"
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>

#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

QJsonObject songFixture(int sectionCount = 1, int bpm = 120, int meter = 4)
{
    QJsonArray sections;
    QJsonArray banks;
    for (int index = 0; index < sectionCount; ++index) {
        sections.append(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("section-%1").arg(index)},
            {QStringLiteral("label"), QString(QChar(u'A' + index))},
        });
        banks.append(QJsonObject{
            {QStringLiteral("id"), QString(QChar(u'A' + index))},
            {QStringLiteral("lanes"), QJsonArray{}},
            {QStringLiteral("timing"), QJsonObject{
                {QStringLiteral("bpm"), bpm},
                {QStringLiteral("beats_per_bar"), meter},
            }},
        });
    }
    return QJsonObject{
        {QStringLiteral("sections"), sections},
        {QStringLiteral("looper"), QJsonObject{
            {QStringLiteral("banks"), banks},
        }},
    };
}

QJsonObject laneFixture(qint64 frames, int sampleRate = 48000)
{
    return QJsonObject{
        {QStringLiteral("asset_path"), QStringLiteral("imported/reference.wav")},
        {QStringLiteral("asset_hash"), QString(64, QLatin1Char('a'))},
        {QStringLiteral("source_frames"), QString::number(frames)},
        {QStringLiteral("sample_rate"), sampleRate},
    };
}

void testFoundChords()
{
    using namespace jam2::gui;
    BeatGridModel model;
    model.resizeSection(0, 8);
    model.setMusicalDivision(0, 2, 4);
    model.setMusicalStep(0, 2, 1, "bass", "C2");
    model.setMusicalStep(0, 2, 2, "chord", "Dm");
    model.setCell(0, "chord", 7, "G");
    const auto before = model.toJson();
    const QVector<double> times{0, .5, 1, 1.5, 2, 3, 4, 5, 6};
    FoundChords found{{{0, 1.25, "Am"}, {1.25, 3., "F"}, {3., 4., "Am"}}, "hash", {}};
    QString error;
    FoundChords outside { { { 8., 10., "C" } }, "hash", {} };
    require(!applyFoundChords(model, outside, 0, times, error) && model.toJson() == before,
        "a preview beyond this section must not clear existing chords");
    auto invalid = found;
    invalid.events[1].start = 1;
    require(!applyFoundChords(model, invalid, 0, times, error) && model.toJson() == before,
            "overlaps cannot partially replace a grid");
    require(applyFoundChords(model, found, 0, times, error), "apply on current changing beat clock");
    const auto& s = model.section(0);
    require(s.chords[0] == "Am" && s.chords[2] == "F" && s.chords[5] == "Am" && s.chords[7] == "G" &&
                s.musicalPatterns[2].chords[2].value == "F" && s.musicalPatterns[2].bass[1].value == "C2" &&
                s.musicalPatterns[2].chords[0].state == MusicalStepState::Hold,
            "only chord subdivisions within the preview change");

    QTemporaryDir dir;
    const auto write = [&](QString name, const QJsonObject& object) {
        QFile out(dir.filePath(name));
        require(out.open(QIODevice::WriteOnly) && out.write(QJsonDocument(object).toJson()) > 0,
                "write fixture");
    };
    require(QDir(dir.path()).mkpath("converted/song"), "conversion fixture");
    model.resizeSection(1, 8);
    const auto id = model.section(1).id;
    found.convertedSong = dir.filePath("converted/song");
    auto converted = songFixture();
    converted["sections"] = QJsonArray{QJsonObject{{"id", id}, {"label", "A"}, {"beats", 8}}};
    write("converted/song/test.jamjar", converted);
    write("analysis.json",
          {{"input", QJsonObject{{"sha256", "hash"}}},
           {"selected_sections", QJsonArray{QJsonObject{{"start", 0.}, {"end", 4.}, {"beats", 8}}}},
           {"quantization",
            QJsonObject{{"A", QJsonObject{{"source_beat_seconds",
                                           QJsonArray{0., .25, .5, .75, 1., 1.25, 2., 3., 4.}}}}}}});
    const auto activeBefore = model.section(0).chords;
    auto stale = found;
    stale.sourceHash = "wrong-source";
    const auto unchanged = model.toJson();
    require(!applyFoundChords(model, stale, 0, times, error) && model.toJson() == unchanged,
            "a different source cannot overwrite the active section");
    require(applyFoundChords(model, found, 0, times, error) && model.section(0).chords == activeBefore &&
                model.section(1).chords[5] == "F" && model.section(1).chords[7] == "Am",
            "converted section IDs and actual warp times take priority over the active section");
    write("analysis.json",
          {{"input", QJsonObject{{"sha256", "hash"}}},
           {"analysis", QJsonObject{{"beats", QJsonArray{0., .5, 1., 1.5, 2., 2.2, 2.4, 3.5}}}},
           {"selected_sections",
            QJsonArray{QJsonObject{{"start", 0.}, {"end", 4.}, {"beats", 8}, {"first_beat", 0}}}},
           {"quantization", QJsonObject{{"A", QJsonObject{{"warp_anchor_count", 3}}}}}});
    require(applyFoundChords(model, found, 0, times, error) && model.section(1).chords[6] == "Am" &&
                model.section(1).chords[7].isEmpty(),
            "older exports interpolate between barlines despite uneven internal beats");
    model.resizeSection(1, 12);
    const auto resized = model.toJson();
    require(!applyFoundChords(model, found, 0, times, error) && resized == model.toJson(),
            "a changed section length cannot silently shift the chords");
}

// Optional read-only replay against a locally saved conversion and a new
// preview. No audio, project files or expected song labels are checked in.
void testSavedSongReplay()
{
    using namespace jam2::gui;
    const auto song = qEnvironmentVariable("JAM2_TASTE_SAVED_SONG");
    if (song.isEmpty()) return;
    const auto read = [](const QString& path) {
        QFile file(path);
        require(file.open(QIODevice::ReadOnly), "open saved replay input");
        return QJsonDocument::fromJson(file.readAll()).object();
    };
    const auto preview = read(qEnvironmentVariable("JAM2_TASTE_FOUND"));
    FoundChords found;
    found.sourceHash = preview["source_sha256"].toString();
    const QDir root(QFileInfo(song).dir().filePath("analysis/sources/" + found.sourceHash));
    const auto slug = read(root.filePath("manifest.json"))["song_slug"].toString();
    found.convertedSong = root.filePath("converted/" + slug);
    for (const auto item : preview["chords"].toArray()) {
        const auto chord = item.toObject();
        found.events.append({chord["start"].toDouble(), chord["end"].toDouble(), chord["label"].toString()});
    }

    BeatGridModel model;
    require(model.loadJson(read(song)), "load saved beat grid");
    QString error;
    require(applyFoundChords(model, found, -1, {}, error), "match saved conversion by section ID");
    BeatGridModel restored;
    require(restored.loadJson(model.toJson()), "reload updated grid in memory");
    for (const auto& section : restored.sections()) {
        QStringList labels;
        for (const auto& pattern : section.musicalPatterns)
            for (const auto& step : pattern.chords)
                if (step.state == MusicalStepState::Onset) labels.append(step.value);
        std::cout << section.label.toStdString() << " " << labels.join(" ").toStdString() << '\n';
    }
}

void testRejectedInputsAreTransactional()
{
    for (QJsonObject invalid : {
             QJsonObject{},
             QJsonObject{{QStringLiteral("sections"), QJsonArray{QJsonObject{}}}},
             songFixture(jam2::application::limits::kMaximumSongSections)}) {
        const QJsonObject before = invalid;
        QString error;
        require(!jam2::gui::appendJamTasterReferenceSection(
                    invalid, laneFixture(48000), error) &&
                !error.isEmpty() && invalid == before,
            "missing/full project structure must reject without mutation");
    }

    QJsonObject tooLong = songFixture();
    const QJsonObject before = tooLong;
    QString error;
    const qint64 frames = 48000LL * 60LL * 513LL / 120LL;
    require(!jam2::gui::appendJamTasterReferenceSection(
                tooLong, laneFixture(frames), error) &&
            error.contains(QStringLiteral("512-beat")) && tooLong == before,
        "an over-limit reference must reject transactionally");
}

void testReferenceSectionShape()
{
    QJsonObject song = songFixture(1, 120, 4);
    auto looper = song["looper"].toObject();
    auto initial = looper["banks"].toArray();
    auto first = initial.first().toObject();
    auto clock = first["timing"].toObject();
    clock["version"] = 2;
    clock["meter_changes"] = QJsonArray{QJsonObject{{"bar", 3}, {"bpm", 110}}};
    first["timing"] = clock;
    initial[0] = first;
    looper["banks"] = initial;
    song["looper"] = looper;
    QString error = QStringLiteral("old error");
    require(jam2::gui::appendJamTasterReferenceSection(
                song, laneFixture(48000LL * 3LL), error) && error.isEmpty(),
        "a bounded source WAV must append a reference section");

    const QJsonArray sections = song.value(QStringLiteral("sections")).toArray();
    const QJsonObject section = sections.at(1).toObject();
    require(sections.size() == 2 &&
            section.value(QStringLiteral("label")).toString() == QStringLiteral("B") &&
            section.value(QStringLiteral("name")).toString() ==
                QStringLiteral("Original Reference") &&
            section.value(QStringLiteral("beats")).toInt() == 8 &&
            section.value(QStringLiteral("targets")).toArray().size() == 8 &&
            section.value(QStringLiteral("beat_patterns")).toArray().size() == 8 &&
            section.value(QStringLiteral("musical_patterns")).toArray().size() == 8 &&
            !section.value(QStringLiteral("id")).toString().isEmpty(),
        "reference duration must round up to a complete meter with aligned grids");

    const QJsonArray banks = song.value(QStringLiteral("looper"))
        .toObject().value(QStringLiteral("banks")).toArray();
    const QJsonObject appended = banks.at(1).toObject();
    const QJsonObject timing = appended.value(QStringLiteral("timing")).toObject();
    const QJsonObject lane = appended.value(QStringLiteral("lanes"))
        .toArray().first().toObject();
    require(timing["version"].toInt() == 1 && !timing.contains("meter_changes") &&
            banks.size() == 2 &&
            appended.value(QStringLiteral("id")).toString() == QStringLiteral("B") &&
            timing.value(QStringLiteral("bpm")).toInt() == 120 &&
            timing.value(QStringLiteral("beats_per_bar")).toInt() == 4 &&
            timing.value(QStringLiteral("inherits_bank_a")).toBool() &&
            lane.value(QStringLiteral("muted")).toBool() &&
            !lane.value(QStringLiteral("solo")).toBool() &&
            !lane.value(QStringLiteral("loop_enabled")).toBool() &&
            !lane.value(QStringLiteral("local_only")).toBool() &&
            lane.value(QStringLiteral("origin_kind")).toString() ==
                QStringLiteral("imported") &&
            lane.value(QStringLiteral("name")).toString() ==
                QStringLiteral("Original Source (muted)") &&
            !lane.value(QStringLiteral("id")).toString().isEmpty(),
        "the reference bank must preserve timing and create a safe muted shared lane");
}

void testBoundsAndDefaults()
{
    QJsonObject song = songFixture(1, 999, 99);
    QString error;
    require(jam2::gui::appendJamTasterReferenceSection(
                song, laneFixture(0, 0), error),
        "zero-duration metadata must still create a minimum reference section");
    const QJsonObject appended = song.value(QStringLiteral("looper"))
        .toObject().value(QStringLiteral("banks")).toArray().at(1).toObject();
    const QJsonObject timing = appended.value(QStringLiteral("timing")).toObject();
    require(timing.value(QStringLiteral("bpm")).toInt() == 400 &&
            timing.value(QStringLiteral("beats_per_bar")).toInt() == 12 &&
            song.value(QStringLiteral("sections")).toArray().at(1).toObject()
                .value(QStringLiteral("beats")).toInt() == 12,
        "project timing must be bounded and the minimum section aligned to its meter");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    try {
        testFoundChords();
        testSavedSongReplay();
        testRejectedInputsAreTransactional();
        testReferenceSectionShape();
        testBoundsAndDefaults();
        std::cout << "JamTaster project support tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "JamTaster project support tests failed: " << error.what() << '\n';
        return 1;
    }
}
