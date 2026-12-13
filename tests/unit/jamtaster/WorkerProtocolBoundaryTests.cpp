#include "Hash.hpp"
#include "ModelFiles.hpp"
#include "TestTiming.hpp"
#include "Wav.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

jamtaster::native::AudioBuffer syntheticMusic(int sampleRate, double seconds)
{
    jamtaster::native::AudioBuffer audio;
    audio.sampleRate = sampleRate;
    audio.channels = 1;
    audio.samples.resize(static_cast<std::size_t>(std::llround(sampleRate * seconds)));
    constexpr double pi = 3.1415926535897932384626433832795;
    for (std::size_t frame = 0; frame < audio.frames(); ++frame) {
        const double time = static_cast<double>(frame) / sampleRate;
        float value = static_cast<float>(
            0.24 * std::sin(2.0 * pi * 110.0 * time) +
            0.17 * std::sin(2.0 * pi * 164.813778 * time) +
            0.11 * std::sin(2.0 * pi * 220.0 * time));
        const double phase = std::fmod(time, 0.5);
        if (phase < 0.012) {
            value += static_cast<float>(0.65 * (1.0 - phase / 0.012) *
                std::sin(2.0 * pi * 1400.0 * time));
        }
        audio.samples[frame] = std::clamp(value, -1.0F, 1.0F);
    }
    return audio;
}

struct WorkerRun {
    int exitCode = -1;
    QProcess::ExitStatus exitStatus = QProcess::CrashExit;
    QList<QJsonObject> events;
    QByteArray standardOutput;
    QByteArray standardError;
};

QString writeRequest(
    const QString& root, const QString& name, const QJsonObject& request)
{
    const QString path = QDir(root).absoluteFilePath(name + QStringLiteral(".json"));
    QSaveFile file(path);
    const QByteArray encoded = QJsonDocument(request).toJson(QJsonDocument::Compact);
    require(file.open(QIODevice::WriteOnly) && file.write(encoded) == encoded.size() &&
            file.commit(),
        "worker request fixture must commit atomically");
    return path;
}

WorkerRun runWorker(
    const QString& worker,
    const QString& request,
    const QString& workingDirectory,
    const QString& explicitModels = {})
{
    QProcess process;
    process.setWorkingDirectory(workingDirectory);
    QStringList arguments{
        QStringLiteral("worker"), QStringLiteral("--request"), request};
    if (!explicitModels.isEmpty()) {
        arguments << QStringLiteral("--models") << explicitModels;
    }
    process.start(worker, arguments, QIODevice::ReadOnly);
    const auto timeout = jam2::test::deadmanTimeout(std::chrono::seconds(90));
    const int timeoutMs = static_cast<int>(timeout.count());
    require(process.waitForStarted(timeoutMs),
        "staged JamTaster worker must start");
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished();
        throw std::runtime_error("staged JamTaster worker exceeded its focused deadline");
    }
    WorkerRun result;
    result.exitCode = process.exitCode();
    result.exitStatus = process.exitStatus();
    result.standardOutput = process.readAllStandardOutput();
    result.standardError = process.readAllStandardError();
    const QList<QByteArray> lines = result.standardOutput.split('\n');
    for (const QByteArray& line : lines) {
        if (line.trimmed().isEmpty()) continue;
        const QJsonDocument document = QJsonDocument::fromJson(line);
        require(document.isObject(), "worker stdout must contain JSON objects only");
        result.events.push_back(document.object());
    }
    return result;
}

QJsonObject finalEvent(const WorkerRun& run, const QString& type)
{
    for (auto iterator = run.events.crbegin(); iterator != run.events.crend(); ++iterator) {
        if (iterator->value(QStringLiteral("type")).toString() == type) return *iterator;
    }
    return {};
}

bool hasProgress(const WorkerRun& run, const QString& stage, int percent = -1)
{
    return std::any_of(run.events.begin(), run.events.end(), [&](const QJsonObject& event) {
        return event.value(QStringLiteral("type")).toString() == QStringLiteral("progress") &&
            event.value(QStringLiteral("stage")).toString() == stage &&
            (percent < 0 || event.value(QStringLiteral("percent")).toInt() == percent);
    });
}

} // namespace

int main(int argc, char** argv)
{
    try {
        QCoreApplication application(argc, argv);
        if (argc != 3) {
            throw std::runtime_error(
                "usage: jam2_jamtaster_worker_protocol_tests <jamtaster-worker> <models>");
        }
        const QString worker = QFileInfo(QString::fromLocal8Bit(argv[1])).absoluteFilePath();
        const QString models = QFileInfo(QString::fromLocal8Bit(argv[2])).absoluteFilePath();
        require(QFileInfo(worker).isFile() && QDir(models).exists(),
            "staged worker and model directory must exist");

        const QString root = QDir::temp().absoluteFilePath(
            QStringLiteral("worker-protocol"));
        QDir(root).removeRecursively();
        require(QDir().mkpath(root), "worker test root must be creatable");
        const QString project = QDir(root).absoluteFilePath(QStringLiteral("project"));
        const QString input = QDir(root).absoluteFilePath(QStringLiteral("input.wav"));
        jamtaster::native::writeWavPcm16(
            input.toStdWString(), syntheticMusic(22050, 6.0));

        const QJsonObject base{
            {QStringLiteral("protocol"), 1},
            {QStringLiteral("input_path"), input},
            {QStringLiteral("project_root"), project},
        };
        QJsonObject wrongProtocol = base;
        wrongProtocol.insert(QStringLiteral("protocol"), 99);
        wrongProtocol.insert(QStringLiteral("action"), QStringLiteral("detect_bpm"));
        const WorkerRun protocolError = runWorker(worker,
            writeRequest(root, QStringLiteral("wrong-protocol"), wrongProtocol), root);
        require(protocolError.exitStatus == QProcess::NormalExit && protocolError.exitCode == 1 &&
                finalEvent(protocolError, QStringLiteral("error"))
                    .value(QStringLiteral("message")).toString().contains(
                        QStringLiteral("unsupported JamTaster protocol")),
            "worker rejects an incompatible request protocol with a structured event");

#ifdef Q_OS_MACOS
        const QString fixture = QDir(root).filePath(QStringLiteral("model-layout"));
        const QString contents = QDir(fixture).filePath(QStringLiteral("Jam2.app/Contents"));
        const QString fixtureWorker = QDir(contents).filePath(QStringLiteral("Helpers/jamtaster-worker"));
        const QString bundledModels = QDir(contents).filePath(QStringLiteral("Resources/jamtaster/models"));
        const QString externalModels = QDir(fixture).filePath(QStringLiteral("components/jamtaster/models"));
        require(QDir().mkpath(QFileInfo(fixtureWorker).absolutePath()) &&
                QDir().mkpath(bundledModels) && QDir().mkpath(externalModels) &&
                QFile::link(worker, fixtureWorker) &&
                QFile::link(QDir(QFileInfo(worker).absolutePath()).absoluteFilePath(QStringLiteral("../Frameworks")),
                    QDir(contents).filePath(QStringLiteral("Frameworks"))),
            "worker model lookup fixture must preserve the native runtime libraries");
        const auto populateModels = [](const QString& directory) {
            for (const char* name : jamtaster::native::kRequiredModelFiles) {
                QFile file(QDir(directory).filePath(QString::fromLatin1(name)));
                require(file.open(QIODevice::WriteOnly), "model lookup fixture file must be creatable");
            }
        };
        populateModels(bundledModels);
        {
            QFile partial(QDir(externalModels).filePath(QStringLiteral("basic_pitch.onnx")));
            require(partial.open(QIODevice::WriteOnly), "partial external download fixture");
        }
        const QString layoutRequest = writeRequest(root, QStringLiteral("layout-protocol"), wrongProtocol);
        const auto expectModelLookup = [&](const QString& expected) {
            const WorkerRun result = runWorker(fixtureWorker, layoutRequest, root);
            require(result.exitStatus == QProcess::NormalExit && result.exitCode == 1 &&
                    finalEvent(result, QStringLiteral("error")).value(QStringLiteral("message"))
                        .toString().contains(expected),
                "worker must select a complete model directory before validating the request");
        };
        expectModelLookup(QStringLiteral("unsupported JamTaster protocol"));
        populateModels(externalModels);
        require(QFile::remove(QDir(bundledModels).filePath(QStringLiteral("adtof.onnx"))),
            "bundled model fixture must be removable");
        expectModelLookup(QStringLiteral("unsupported JamTaster protocol"));
        require(QFile::remove(QDir(externalModels).filePath(QStringLiteral("adtof.onnx"))),
            "external model fixture must be removable");
        expectModelLookup(QStringLiteral("models folder is missing"));
#endif

        QJsonObject unsupported = base;
        unsupported.insert(QStringLiteral("action"), QStringLiteral("unknown"));
        const WorkerRun unsupportedRun = runWorker(worker,
            writeRequest(root, QStringLiteral("unsupported"), unsupported), root);
        require(unsupportedRun.exitCode == 1 &&
                finalEvent(unsupportedRun, QStringLiteral("error"))
                    .value(QStringLiteral("message")).toString().contains(
                        QStringLiteral("unsupported JamTaster action")),
            "worker rejects an unknown action after validating its paths");

        QJsonObject missingInput = base;
        missingInput.insert(QStringLiteral("action"), QStringLiteral("detect_bpm"));
        missingInput.remove(QStringLiteral("input_path"));
        const WorkerRun missingRun = runWorker(worker,
            writeRequest(root, QStringLiteral("missing-input"), missingInput), root);
        require(missingRun.exitCode == 1 &&
                finalEvent(missingRun, QStringLiteral("error"))
                    .value(QStringLiteral("message")).toString().contains(
                        QStringLiteral("input_path is required")),
            "worker rejects a request without an input path");

        require(QDir().mkpath(QDir(project).absoluteFilePath(QStringLiteral("analysis"))),
            "analysis directory must be creatable");
        QFile malformedIndex(QDir(project).absoluteFilePath(QStringLiteral("analysis/index.json")));
        require(malformedIndex.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                malformedIndex.write("{malformed") > 0,
            "malformed index fixture must be writable");
        malformedIndex.close();

        QJsonObject tempoRequest = base;
        tempoRequest.insert(QStringLiteral("action"), QStringLiteral("detect_bpm"));
        tempoRequest.insert(QStringLiteral("options"), QJsonObject{{QStringLiteral("adapter"), 99999}});
        const WorkerRun tempo = runWorker(worker,
            writeRequest(root, QStringLiteral("tempo"), tempoRequest), root);
        const QJsonObject tempoResult = finalEvent(tempo, QStringLiteral("result"))
            .value(QStringLiteral("result")).toObject();
        require(tempo.exitCode == 0 && tempoResult.value(QStringLiteral("format")).toString() ==
                    QStringLiteral("jamtaster-tempo-v1") &&
                tempoResult.value(QStringLiteral("bpm")).toDouble() > 20.0 &&
                tempoResult.value(QStringLiteral("pulse_regions")).isArray() &&
                tempoResult.value(QStringLiteral("revision")).toInt() == 15 &&
                tempoResult.value(QStringLiteral("short_window_cpu")).toBool() &&
                tempoResult.value(QStringLiteral("rhythm_threads")).toInt() <= 4 &&
                tempoResult.value(QStringLiteral("explore_checked")).isBool() &&
                tempoResult.value(QStringLiteral("meter_repaired")).isBool() &&
                !tempoResult.value(QStringLiteral("pulse_model")).toString().isEmpty() &&
                !tempoResult.contains(QStringLiteral("explore_error")) &&
                tempoResult.value(QStringLiteral("device")).toString() == QStringLiteral("cpu") &&
                !tempoResult.value(QStringLiteral("inference")).toObject().value(QStringLiteral("reason")).toString().isEmpty() &&
                hasProgress(tempo, QStringLiteral("tempo"), 5) &&
                hasProgress(tempo, QStringLiteral("tempo"), 100),
            "worker performs real staged tempo inference and emits both checkpoints");
        const WorkerRun cachedTempo = runWorker(worker,
            writeRequest(root, QStringLiteral("tempo-cached"), tempoRequest), root);
        require(cachedTempo.exitCode == 0 &&
                hasProgress(cachedTempo, QStringLiteral("tempo"), 100) &&
                !hasProgress(cachedTempo, QStringLiteral("tempo"), 5),
            "worker returns saved tempo without starting model inference again");
        const QString sourceHash = tempoResult.value(QStringLiteral("source_sha256")).toString();
        require(sourceHash.size() == 64, "tempo result publishes the complete source hash");
        const QString sourceRoot = QDir(project).absoluteFilePath(
            QStringLiteral("analysis/sources/%1").arg(sourceHash));
        QJsonObject stale = tempoResult;
        stale.remove(QStringLiteral("revision"));
        stale.insert(QStringLiteral("bpm"), 1);
        writeRequest(sourceRoot, QStringLiteral("tempo"), stale);
        const WorkerRun refreshed = runWorker(worker,
            writeRequest(root, QStringLiteral("tempo-refresh"), tempoRequest), root);
        const auto updated = finalEvent(refreshed, QStringLiteral("result"))
            .value(QStringLiteral("result")).toObject();
        require(refreshed.exitCode == 0 && hasProgress(refreshed, QStringLiteral("tempo"), 5) &&
                updated.value(QStringLiteral("bpm")) == tempoResult.value(QStringLiteral("bpm")) &&
                updated.value(QStringLiteral("raw_beat_count")).toInt() > 0,
            "worker recomputes an outdated tempo estimate before returning it");
        const QString stemsRoot = QDir(sourceRoot).absoluteFilePath(QStringLiteral("stems"));
        QJsonObject quick = base;
        quick.insert(QStringLiteral("action"), QStringLiteral("detect_chords"));
        quick.insert(QStringLiteral("options"), QJsonObject{});
        const auto quickRun = runWorker(worker, writeRequest(root, "quick", quick), root);
        const auto quickResult = finalEvent(quickRun, "result").value("result").toObject();
        require(quickRun.exitCode == 0 && quickResult.value("format") == "jamtaster-quick-chords-v4" &&
            quickResult.value("source_sha256") == sourceHash && quickResult.value("chord_model") == "jiang" && quickResult.value("chords").isArray() &&
            quickResult.value("device") == "cpu" && quickResult.value("inference_seconds").toDouble() > 0 &&
            !QDir(stemsRoot).exists() &&
            !QFileInfo::exists(QDir(sourceRoot).filePath("analysis.json")),
            "quick chord inference uses the original WAV and stores a separate result");
        const auto cachedQuick = runWorker(worker, writeRequest(root, "cached-quick", quick), root);
        require(cachedQuick.exitCode == 0 && !hasProgress(cachedQuick, "chords", 5) &&
            finalEvent(cachedQuick, "result").value("result").toObject() == quickResult,
            "quick chord cache preserves the timestamps without repeating inference");
        auto previousVocabulary = quickResult;
        previousVocabulary.remove("harmony_revision");
        writeRequest(sourceRoot, "quick-chords", previousVocabulary);
        const auto upgraded = runWorker(worker, writeRequest(root, "upgrade-quick", quick), root);
        require(upgraded.exitCode == 0 && hasProgress(upgraded, "chords", 5) &&
                finalEvent(upgraded, "result")["result"].toObject()["harmony_revision"].toInt() > 0,
            "cached previews from an earlier chord vocabulary are recomputed");
        auto corrupt = quickResult;
        corrupt["chords"] = QJsonArray{QJsonObject{{"label","C"},{"start",2.},{"end",1.}}};
        writeRequest(sourceRoot, "quick-chords", corrupt);
        const auto recovered = runWorker(worker, writeRequest(root, "repair-quick", quick), root);
        require(recovered.exitCode == 0 && hasProgress(recovered, "chords", 5) &&
            finalEvent(recovered, "result")["result"].toObject()["chords"] == quickResult["chords"],
            "invalid cached chord times force a fresh preview");
        const auto silentPath = QDir(root).filePath("silent.wav");
        jamtaster::native::writeWavPcm16(silentPath.toStdWString(),
            jamtaster::native::AudioBuffer{22050, 1, std::vector<float>(22050)});
        quick["input_path"] = silentPath;
        const auto silent = runWorker(worker, writeRequest(root, "silence", quick), root);
        require(silent.exitCode == 0 && hasProgress(silent, "chords", 5) &&
            finalEvent(silent, "result").value("result").toObject()["chords"].toArray().isEmpty(),
            "a different silent source produces no invented chords");
        const auto phrasePath = QDir(root).filePath("free-phrase.wav");
        jamtaster::native::AudioBuffer phrase{22050,1,std::vector<float>(71232)};
        // A minor arpeggio with uneven attacks, lingering strings and an
        // abrupt end. No metronome or whole-bar duration is available.
        for (const auto& [onset, frequency] : std::vector<std::pair<double,double>>{
                 {.05,110.}, {.21,164.814}, {.52,220.}, {.71,261.626}, {1.02,329.628},
                 {1.25,261.626}, {1.79,110.}, {2.10,220.}, {2.42,261.626}, {2.86,329.628}}) {
            for (std::size_t i = static_cast<std::size_t>(std::ceil(onset*22050)); i < phrase.frames(); ++i) {
                const double t = i/22050. - onset;
                phrase.samples[i] += static_cast<float>(.16*std::exp(-1.8*t)*std::sin(6.283185307*frequency*t));
            }
        }
        jamtaster::native::writeWavPcm16(phrasePath.toStdWString(), phrase);
        quick["input_path"] = phrasePath;
        const auto freeTime = runWorker(worker, writeRequest(root, "free-time", quick), root);
        const auto regions = finalEvent(freeTime, "result")["result"].toObject()["chords"].toArray();
        double previousEnd = 0;
        double minorSeconds = 0;
        for (auto item : regions) {
            const auto region = item.toObject();
            const double start = region["start"].toDouble(-1), end = region["end"].toDouble(-1);
            require(start >= previousEnd && end > start && end <= phrase.frames()/22050.,
                "unmetered preview stays inside the partial phrase");
            if (region["label"].toString() == "Am") minorSeconds += end-start;
            previousEnd = end;
        }
        require(freeTime.exitCode == 0 && minorSeconds >= 1.5,
            "quick preview recognizes the minor arpeggio without requiring a beat track");
        require(QDir().mkpath(stemsRoot), "cached stem root must be creatable");
        const auto stemAudio = syntheticMusic(22050, 6.0);
        for (const QString& stem : {
                 QStringLiteral("drums"), QStringLiteral("bass"),
                 QStringLiteral("other"), QStringLiteral("vocals")}) {
            jamtaster::native::writeWavPcm16(
                QDir(stemsRoot).absoluteFilePath(stem + QStringLiteral(".wav")).toStdWString(),
                stemAudio);
        }

        QJsonObject analysisRequest = base;
        analysisRequest.insert(QStringLiteral("action"), QStringLiteral("analyze_all"));
        analysisRequest.insert(QStringLiteral("display_name"), QStringLiteral("Worker Boundary"));
        analysisRequest.insert(QStringLiteral("options"), QJsonObject{
            {QStringLiteral("threads"), 1},
            {QStringLiteral("directml"), false},
            {QStringLiteral("reuse_stems"), true},
            {QStringLiteral("no_time_stretch"), true},
            {QStringLiteral("bpm"), 120.0},
            {QStringLiteral("meter"), 4},
        });
        const WorkerRun analysis = runWorker(worker,
            writeRequest(root, QStringLiteral("analysis"), analysisRequest), root, models);
        const QJsonObject analysisResult = finalEvent(analysis, QStringLiteral("result"))
            .value(QStringLiteral("result")).toObject();
        require(analysis.exitCode == 0 &&
                analysisResult.value(QStringLiteral("format")).toString() ==
                    QStringLiteral("jamtaster-job-result-v1") &&
                analysisResult.value(QStringLiteral("action")).toString() ==
                    QStringLiteral("analyze_all") &&
                QFileInfo(analysisResult.value(QStringLiteral("converted_song")).toString()).isDir() &&
                hasProgress(analysis, QStringLiteral("input_validation"), 2) &&
                hasProgress(analysis, QStringLiteral("separation"), 18) &&
                hasProgress(analysis, QStringLiteral("beat_tracking"), 27) &&
                hasProgress(analysis, QStringLiteral("jamjar_export"), 97) &&
                hasProgress(analysis, QStringLiteral("complete"), 100),
            "worker performs complete stem-reusing analysis with mapped progress stages");

        QJsonObject convertRequest = analysisRequest;
        convertRequest.insert(QStringLiteral("action"), QStringLiteral("convert_song"));
        const WorkerRun converted = runWorker(worker,
            writeRequest(root, QStringLiteral("convert-cached"), convertRequest), root);
        require(converted.exitCode == 0 && hasProgress(converted, QStringLiteral("cached"), 100) &&
                finalEvent(converted, QStringLiteral("result"))
                    .value(QStringLiteral("result")).toObject()
                    .value(QStringLiteral("action")).toString() == QStringLiteral("convert_song"),
            "worker convert alias reuses current pipeline analysis through cached stage mapping");

        QJsonObject splitRequest = base;
        splitRequest.insert(QStringLiteral("action"), QStringLiteral("split_stems"));
        const WorkerRun split = runWorker(worker,
            writeRequest(root, QStringLiteral("split-cached"), splitRequest), root);
        require(split.exitCode == 0 && hasProgress(split, QStringLiteral("separation"), 100) &&
                finalEvent(split, QStringLiteral("result"))
                    .value(QStringLiteral("result")).toObject()
                    .value(QStringLiteral("format")).toString() ==
                        QStringLiteral("jamtaster-stems-v1"),
            "worker returns the saved complete four-stem analysis");

        require(QFile::remove(QDir(stemsRoot).absoluteFilePath(QStringLiteral("vocals.wav"))),
            "one cached stem must be removable for the missing-model boundary");
        const QString missingModels = QDir(root).absoluteFilePath(QStringLiteral("missing-models"));
        require(QDir().mkpath(missingModels), "missing-model fixture directory must exist");
        splitRequest.insert(QStringLiteral("force"), true);
        const WorkerRun modelError = runWorker(worker,
            writeRequest(root, QStringLiteral("split-missing-model"), splitRequest),
            root, missingModels);
        require(modelError.exitCode == 1 &&
                finalEvent(modelError, QStringLiteral("error"))
                    .value(QStringLiteral("message")).toString().contains(
                        QStringLiteral("bundled model is missing")),
            "worker checks every ordered Demucs model before separation");

        const QString invalidModels = QDir(root).absoluteFilePath(QStringLiteral("invalid-models"));
        require(QDir().mkpath(invalidModels), "invalid-model fixture directory must exist");
        for (int index = 0; index < 4; ++index) {
            QFile invalid(QDir(invalidModels).absoluteFilePath(
                QStringLiteral("htdemucs_ft_%1.onnx").arg(index)));
            require(invalid.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                    invalid.write("not-an-onnx-graph") > 0,
                "invalid ONNX fixture must be writable");
        }
        const WorkerRun runtimeError = runWorker(worker,
            writeRequest(root, QStringLiteral("split-invalid-model"), splitRequest),
            root, invalidModels);
        require(runtimeError.exitCode == 3 &&
                finalEvent(runtimeError, QStringLiteral("error"))
                    .value(QStringLiteral("message")).toString().startsWith(
                        QStringLiteral("ONNX Runtime error:")),
            "worker distinguishes an ONNX graph exception from a request failure");

        const QString malformedRequest = QDir(root).absoluteFilePath(
            QStringLiteral("malformed-request.json"));
        QFile malformed(malformedRequest);
        require(malformed.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                malformed.write("{not-json") > 0,
            "malformed request fixture must be writable");
        malformed.close();
        const WorkerRun malformedRun = runWorker(worker, malformedRequest, root);
        require(malformedRun.exitCode == 1 &&
                !finalEvent(malformedRun, QStringLiteral("error"))
                    .value(QStringLiteral("message")).toString().isEmpty(),
            "worker converts malformed request JSON into a structured error event");

        QFile indexFile(QDir(project).absoluteFilePath(QStringLiteral("analysis/index.json")));
        require(indexFile.open(QIODevice::ReadOnly), "worker must publish its analysis index");
        const QJsonObject index = QJsonDocument::fromJson(indexFile.readAll()).object();
        require(index.value(QStringLiteral("format")).toString() ==
                    QStringLiteral("jamtaster-analysis-index-v1") &&
                index.value(QStringLiteral("sources")).toObject().contains(sourceHash),
            "worker repairs a malformed index and records the source's results");

        QDir(root).removeRecursively();
        std::cout << "JamTaster worker protocol boundary tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "JamTaster worker protocol boundary test failed: "
                  << error.what() << '\n';
        return 1;
    }
}
