#include "TrackWorkspaceSupport.hpp"
#include "TrackEditController.hpp"
#include "ConcurrentLooperMerge.hpp"
#include "LooperAssetMaterializer.hpp"
#include "pcm16_wav.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <array>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

template <typename Function>
void requireThrows(Function function, const std::string& message)
{
    try {
        function();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error(message);
}

QString canonicalPath(const QString& path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

void appendLe16(QByteArray& bytes, std::uint16_t value)
{
    bytes.append(static_cast<char>(value & 0xffU));
    bytes.append(static_cast<char>((value >> 8U) & 0xffU));
}

void appendLe32(QByteArray& bytes, std::uint32_t value)
{
    bytes.append(static_cast<char>(value & 0xffU));
    bytes.append(static_cast<char>((value >> 8U) & 0xffU));
    bytes.append(static_cast<char>((value >> 16U) & 0xffU));
    bytes.append(static_cast<char>((value >> 24U) & 0xffU));
}

QByteArray pcm16Wav(int sampleRate, int channels, int frames)
{
    require(sampleRate > 0 && channels > 0 && frames >= 0,
        "invalid PCM16 fixture request");
    QByteArray audio;
    audio.reserve(frames * channels * 2);
    for (int frame = 0; frame < frames; ++frame) {
        for (int channel = 0; channel < channels; ++channel) {
            const int value = ((frame * 97 + channel * 503) % 60001) - 30000;
            appendLe16(audio, static_cast<std::uint16_t>(
                static_cast<std::int16_t>(value)));
        }
    }

    QByteArray bytes;
    bytes.reserve(44 + audio.size());
    bytes.append("RIFF", 4);
    appendLe32(bytes, static_cast<std::uint32_t>(36 + audio.size()));
    bytes.append("WAVEfmt ", 8);
    appendLe32(bytes, 16U);
    appendLe16(bytes, 1U);
    appendLe16(bytes, static_cast<std::uint16_t>(channels));
    appendLe32(bytes, static_cast<std::uint32_t>(sampleRate));
    const std::uint16_t blockAlign = static_cast<std::uint16_t>(channels * 2);
    appendLe32(bytes, static_cast<std::uint32_t>(sampleRate) * blockAlign);
    appendLe16(bytes, blockAlign);
    appendLe16(bytes, 16U);
    bytes.append("data", 4);
    appendLe32(bytes, static_cast<std::uint32_t>(audio.size()));
    bytes.append(audio);
    return bytes;
}

void writeBytes(const QString& path, const QByteArray& bytes)
{
    require(QDir().mkpath(QFileInfo(path).absolutePath()),
        "could not create test-file parent");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
            file.write(bytes) == bytes.size(),
        "could not write test bytes");
}

QByteArray readBytes(const QString& path)
{
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "could not read test file");
    return file.readAll();
}

QString sha256(const QByteArray& bytes)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QTemporaryDir makeRoot()
{
    const QString artifactRoot = qEnvironmentVariable("JAM2_TEST_ARTIFACT_ROOT");
    require(!artifactRoot.isEmpty(), "CTest omitted the build-local artifact root");
    QTemporaryDir root(QDir(artifactRoot).absoluteFilePath(
        QStringLiteral("track-workspace-support-XXXXXX")));
    require(root.isValid(), "could not create build-local workspace fixture");
    require(canonicalPath(root.path()).startsWith(
                canonicalPath(artifactRoot) + QLatin1Char('/'),
                Qt::CaseInsensitive),
        "workspace fixture escaped build/test-artifacts");
    return root;
}

void testMetadataAndRejection(const QString& root)
{
    const QByteArray sourceBytes = pcm16Wav(44100, 2, 441);
    const QString source = QDir(root).absoluteFilePath(
        QStringLiteral("inputs/t\u00e9st-\u6f14\u594f.wav"));
    writeBytes(source, sourceBytes);

    const WavMetadata metadata = readWavMetadata(source);
    require(metadata.audioFormat == 1 && metadata.sampleRate == 44100 &&
            metadata.channels == 2 && metadata.bitsPerSample == 16 &&
            metadata.dataBytes == 1764 && metadata.frames == 441 &&
            metadata.durationMs == 10 && metadata.sha256 == sha256(sourceBytes),
        "strict WAV metadata must preserve format, duration, frames, and exact hash");

    requireThrows([&] {
        (void)readWavMetadata(QDir(root).absoluteFilePath(
            QStringLiteral("missing.wav")));
    }, "missing WAV metadata must reject");

    const QString malformed = QDir(root).absoluteFilePath(
        QStringLiteral("inputs/malformed.wav"));
    writeBytes(malformed, QByteArrayLiteral("not a WAV"));
    requireThrows([&] { (void)readWavMetadata(malformed); },
        "malformed WAV metadata must reject");

    const QString empty = QDir(root).absoluteFilePath(
        QStringLiteral("inputs/empty.wav"));
    writeBytes(empty, pcm16Wav(48000, 1, 0));
    const StagedPcm16Asset emptyResult = stagePcm16Asset(
        empty, QDir(root).absoluteFilePath(QStringLiteral("workspace")), 48000);
    require(!emptyResult.error.isEmpty() && emptyResult.stagedPath.isEmpty(),
        "empty PCM data must never become a staged asset");
}

void testTrackSidecarJson(const QString& root)
{
    const QString wavPath = QDir(root).absoluteFilePath(
        QStringLiteral("sidecars/take.wav"));
    const QString sidecarPath = wavPath + QStringLiteral(".json");

    require(readTrackSidecarJson(wavPath).isEmpty(),
        "a missing track sidecar must be treated as absent");

    writeBytes(sidecarPath, QByteArrayLiteral("not-json"));
    require(readTrackSidecarJson(wavPath).isEmpty(),
        "a malformed track sidecar must be rejected");

    writeBytes(sidecarPath, QByteArrayLiteral("[1,2,3]"));
    require(readTrackSidecarJson(wavPath).isEmpty(),
        "a non-object track sidecar must be rejected");

    writeBytes(sidecarPath, QByteArrayLiteral(
        "{\"title\":\"Shared take\",\"duration_ms\":1250}"));
    const QJsonObject valid = readTrackSidecarJson(wavPath);
    require(valid.value(QStringLiteral("title")).toString() ==
                QStringLiteral("Shared take") &&
            valid.value(QStringLiteral("duration_ms")).toInt() == 1250,
        "a bounded object sidecar must preserve its typed fields");

    writeBytes(sidecarPath, QByteArray(1024 * 1024 + 1, 'x'));
    require(readTrackSidecarJson(wavPath).isEmpty(),
        "a sidecar above the one-MiB input bound must be rejected");
}

void testExactStagingAndRepair(const QString& root)
{
    const QByteArray sourceBytes = pcm16Wav(44100, 2, 441);
    const QString source = QDir(root).absoluteFilePath(
        QStringLiteral("inputs/exact.wav"));
    const QString workspace = QDir(root).absoluteFilePath(
        QStringLiteral("workspace"));
    writeBytes(source, sourceBytes);

    const StagedPcm16Asset first = stagePcm16Asset(
        source, workspace, 44100, QStringLiteral("imported"));
    const QString expectedPath = QDir(workspace).absoluteFilePath(
        QStringLiteral("imported/%1.wav").arg(sha256(sourceBytes)));
    require(first.error.isEmpty() && !first.resampled && first.stagedFileCreated &&
            first.sourceSampleRate == 44100 && first.sourceFrames == 441 &&
            first.sha256 == sha256(sourceBytes) &&
            first.metadata.sha256 == first.sha256 &&
            canonicalPath(first.stagedPath) == canonicalPath(expectedPath) &&
            readBytes(first.stagedPath) == sourceBytes,
        "matching-rate staging must atomically retain exact source bytes and identity");

    const StagedPcm16Asset repeated = stagePcm16Asset(
        source, workspace, 44100, QStringLiteral("imported"));
    require(repeated.error.isEmpty() && !repeated.stagedFileCreated &&
            repeated.stagedPath == first.stagedPath &&
            readBytes(repeated.stagedPath) == sourceBytes,
        "matching-rate staging must be idempotent");

    writeBytes(first.stagedPath, QByteArrayLiteral("corrupt destination"));
    const StagedPcm16Asset repaired = stagePcm16Asset(
        source, workspace, 44100, QStringLiteral("imported"));
    require(repaired.error.isEmpty() && repaired.stagedFileCreated &&
            repaired.stagedPath == first.stagedPath &&
            readBytes(repaired.stagedPath) == sourceBytes,
        "staging must atomically replace a corrupt hash-named destination");

#if defined(_WIN32)
    const QString recordedFolder = QStringLiteral("RECORDED");
#else
    const QString recordedFolder = QStringLiteral("recorded");
#endif
    const QString recorded = QDir(workspace).absoluteFilePath(
        recordedFolder + QStringLiteral("/capture.wav"));
    writeBytes(recorded, sourceBytes);
    const StagedPcm16Asset owned = stagePcm16Asset(
        recorded, workspace, 44100, QStringLiteral("recorded"));
    require(owned.error.isEmpty() && !owned.stagedFileCreated &&
            canonicalPath(owned.stagedPath) == canonicalPath(recorded) &&
            readBytes(recorded) == sourceBytes,
        "an already-owned recording must not be copied or renamed");
}

void testResampledStagingAndRepair(const QString& root)
{
    const QByteArray sourceBytes = pcm16Wav(44100, 2, 441);
    const QString source = QDir(root).absoluteFilePath(
        QStringLiteral("inputs/resample.wav"));
    const QString workspace = QDir(root).absoluteFilePath(
        QStringLiteral("resampled-workspace"));
    writeBytes(source, sourceBytes);

    const StagedPcm16Asset first = stagePcm16Asset(
        source, workspace, 48000, QStringLiteral("active-rate"));
    require(first.error.isEmpty() && first.resampled && first.stagedFileCreated &&
            first.sourceSampleRate == 44100 && first.sourceFrames == 441 &&
            first.metadata.sampleRate == 48000 && first.metadata.channels == 2 &&
            first.metadata.frames == 480 && first.metadata.dataBytes == 1920 &&
            first.sha256 == first.metadata.sha256 &&
            QFileInfo(first.stagedPath).completeBaseName() == first.sha256,
        "resampled staging must publish exact source and converted metadata");
    const QByteArray convertedBytes = readBytes(first.stagedPath);
    require(first.sha256 == sha256(convertedBytes),
        "resampled staging filename and metadata must hash the complete output WAV");
    const WavMetadata inspected = readWavMetadata(first.stagedPath);
    require(inspected.sampleRate == 48000 && inspected.channels == 2 &&
            inspected.frames == 480 && inspected.dataBytes == 1920 &&
            inspected.sha256 == first.sha256,
        "resampled output must pass the same strict PCM16 parser used for imports");

    const StagedPcm16Asset repeated = stagePcm16Asset(
        source, workspace, 48000, QStringLiteral("active-rate"));
    require(repeated.error.isEmpty() && repeated.resampled &&
            !repeated.stagedFileCreated &&
            repeated.stagedPath == first.stagedPath &&
            readBytes(repeated.stagedPath) == convertedBytes,
        "resampled staging must be byte-idempotent");

    writeBytes(first.stagedPath, QByteArrayLiteral("corrupt conversion"));
    const StagedPcm16Asset repaired = stagePcm16Asset(
        source, workspace, 48000, QStringLiteral("active-rate"));
    require(repaired.error.isEmpty() && repaired.stagedFileCreated &&
            repaired.stagedPath == first.stagedPath &&
            readBytes(repaired.stagedPath) == convertedBytes,
        "resampling must atomically repair a corrupt hash-named conversion");
}

QByteArray importWav(int bits, const QVector<quint32>& samples,
    bool floating = false, bool extensible = false, int validBits = 0,
    int sampleRate = 48000, int channels = 1)
{
    QByteArray format;
    appendLe16(format, extensible ? 0xfffeU : floating ? 3U : 1U);
    appendLe16(format, static_cast<quint16>(channels));
    appendLe32(format, static_cast<quint32>(sampleRate));
    appendLe32(format, static_cast<quint32>(sampleRate * channels * (bits / 8)));
    appendLe16(format, static_cast<quint16>(channels * (bits / 8)));
    appendLe16(format, static_cast<quint16>(bits));
    if (extensible) {
        appendLe16(format, 22U);
        appendLe16(format, static_cast<quint16>(validBits == 0 ? bits : validBits));
        appendLe32(format, 0U);
        appendLe32(format, floating ? 3U : 1U);
        format.append(QByteArray::fromHex("00001000800000aa00389b71"));
    }
    QByteArray audio;
    for (quint32 sample : samples) {
        for (int byte = 0; byte < bits / 8; ++byte) {
            audio.append(static_cast<char>((sample >> (byte * 8)) & 0xffU));
        }
    }
    QByteArray bytes("RIFF", 4);
    appendLe32(bytes, static_cast<quint32>(20 + format.size() + audio.size() + (audio.size() & 1)));
    bytes.append("WAVEfmt ", 8);
    appendLe32(bytes, static_cast<quint32>(format.size()));
    bytes.append(format);
    bytes.append("data", 4);
    appendLe32(bytes, static_cast<quint32>(audio.size()));
    bytes.append(audio);
    if (audio.size() & 1) bytes.append('\0');
    return bytes;
}

qint16 outputSample(const QByteArray& wav, int sample)
{
    const auto offset = 44 + sample * 2;
    const quint16 raw = static_cast<unsigned char>(wav.at(offset)) |
        (static_cast<quint16>(static_cast<unsigned char>(wav.at(offset + 1))) << 8U);
    return static_cast<qint16>(raw);
}

void testImportConversion(const QString& root)
{
    struct Case { int bits; QVector<quint32> samples; bool floating; bool extensible; int validBits; };
    const QVector<Case> cases{
        {8, {0, 128, 255}, false, false, 8},
        {16, {0x8000, 0, 0x7fff}, false, true, 16},
        {24, {0x800000, 0, 0x7fffff}, false, false, 24},
        {24, {0x800000, 0, 0x7fffff}, false, true, 24},
        {32, {0x80000000, 0, 0x7fffffff}, false, false, 32},
        {32, {0x80000000, 0, 0x7fffff00}, false, true, 24},
        {32, {std::bit_cast<quint32>(-1.0F), 0, std::bit_cast<quint32>(1.0F)}, true, false, 32},
        {32, {std::bit_cast<quint32>(-1.0F), 0, std::bit_cast<quint32>(1.0F)}, true, true, 32},
    };
    int index = 0;
    for (const auto& item : cases) {
        const QByteArray sourceBytes = importWav(item.bits, item.samples,
            item.floating, item.extensible, item.validBits);
        const QString source = QDir(root).filePath(QStringLiteral("convert-input/%1.wav").arg(index));
        const QString workspace = QDir(root).filePath(QStringLiteral("convert-workspace/%1").arg(index++));
        writeBytes(source, sourceBytes);
        const auto first = stagePcm16Asset(source, workspace, 48000);
        require(first.error.isEmpty() && first.formatConverted && !first.resampled && first.stagedFileCreated,
            "supported source format must convert into a new PCM16 asset: " + first.error.toStdString());
        require(readBytes(source) == sourceBytes && first.stagedPath != source &&
            first.stagedPath == QDir(workspace).filePath("imported/" + first.sha256 + ".wav"),
            "conversion must retain the original and use the managed imported directory");
        const auto metadata = readWavMetadata(first.stagedPath);
        const QByteArray output = readBytes(first.stagedPath);
        require(metadata.bitsPerSample == 16 && metadata.frames == 3 && metadata.channels == 1 &&
            metadata.sampleRate == 48000 && metadata.sha256 == sha256(output) &&
            first.sourceBitsPerSample == item.bits && first.sourceValidBitsPerSample == item.validBits &&
            first.sourceFloatingPoint == item.floating && first.clippedSamples == 0 && first.nonFiniteSamples == 0,
            "output must pass strict validation and expose accurate conversion metadata");
        const int positive = item.bits == 8 ? 32512 : 32767;
        require(std::abs(static_cast<int>(outputSample(output, 0)) + 32768) <= 1 &&
            std::abs(static_cast<int>(outputSample(output, 1))) <= 1 &&
            std::abs(static_cast<int>(outputSample(output, 2)) - positive) <= 1,
            "conversion must preserve unsigned bias, signed endpoints, and zero within one dither LSB");
        const auto repeated = stagePcm16Asset(source, workspace, 48000);
        require(repeated.error.isEmpty() && !repeated.stagedFileCreated &&
            repeated.stagedPath == first.stagedPath && readBytes(repeated.stagedPath) == output,
            "dither and stored output must be deterministic across repeated imports");
        writeBytes(first.stagedPath, QByteArrayLiteral("corrupt"));
        const auto repaired = stagePcm16Asset(source, workspace, 48000);
        require(repaired.error.isEmpty() && repaired.stagedFileCreated &&
            readBytes(repaired.stagedPath) == output && readBytes(source) == sourceBytes,
            "conversion must atomically repair its stored copy without changing the source");
        require(first.conversionLog().contains("output_format=pcm16") &&
            first.conversionLog().contains("clipped_samples=0"), "conversion log must expose technical results");
    }

    // Extended WAVEFORMATEX PCM16 headers also need canonicalization.
    QByteArray extended = importWav(16, {0x8000, 0, 0x7fff});
    extended.insert(36, QByteArray(2, '\0'));
    extended[16] = 18;
    extended[4] = static_cast<char>(extended.size() - 8);
    const QString extendedSource = QDir(root).filePath("extended-pcm16.wav");
    writeBytes(extendedSource, extended);
    const auto extendedAsset = stagePcm16Asset(extendedSource, QDir(root).filePath("extended-workspace"));
    require(extendedAsset.error.isEmpty() && extendedAsset.formatConverted &&
        outputSample(readBytes(extendedAsset.stagedPath), 0) == -32768 &&
        outputSample(readBytes(extendedAsset.stagedPath), 2) == 32767,
        "extended PCM16 headers must canonicalize without changing samples");

    const QString source = QDir(root).filePath("float-special.wav");
    const auto floatBits = [](float value) { return std::bit_cast<quint32>(value); };
    const QByteArray special = importWav(32, {floatBits(-2), floatBits(2),
        floatBits(std::numeric_limits<float>::quiet_NaN()), floatBits(std::numeric_limits<float>::infinity())}, true);
    writeBytes(source, special);
    const auto asset = stagePcm16Asset(source, QDir(root).filePath("float-workspace"));
    require(asset.error.isEmpty() && asset.clippedSamples == 2 && asset.nonFiniteSamples == 2 &&
        outputSample(readBytes(asset.stagedPath), 0) <= -32767 &&
        outputSample(readBytes(asset.stagedPath), 1) >= 32766 && readBytes(source) == special,
        "float conversion must saturate peaks, replace nonfinite samples, and report both counts");

    QVector<quint32> stereo;
    for (int frame = 0; frame < 441; ++frame) {
        stereo.append(0x400000);
        stereo.append(0xc00000);
    }
    const QByteArray stereoBytes = importWav(24, stereo, false, false, 24, 44100, 2);
    const QString stereoPath = QDir(root).filePath("stereo-pcm24.wav");
    writeBytes(stereoPath, stereoBytes);
    const auto converted = stagePcm16Asset(stereoPath, QDir(root).filePath("stereo-workspace"), 48000);
    require(converted.error.isEmpty() && converted.resampled && converted.formatConverted &&
        converted.metadata.frames == 480 && converted.metadata.channels == 2 &&
        converted.metadata.sampleRate == 48000 && readBytes(stereoPath) == stereoBytes,
        "conversion and resampling must preserve channel count, source file, and duration");
    const QByteArray output = readBytes(converted.stagedPath);
    for (int frame = 0; frame < 480; ++frame) {
        require(std::abs(outputSample(output, frame * 2) - 16384) <= 1 &&
            std::abs(outputSample(output, frame * 2 + 1) + 16384) <= 1,
            "high precision resampling must retain separate channels before final quantization");
    }

    // Even a source named like the output hash must never be overwritten.
    const QString collisionRoot = QDir(root).filePath("collision-workspace");
    const QString collision = QDir(collisionRoot).filePath("imported/" + extendedAsset.sha256 + ".wav");
    writeBytes(collision, extended);
    const auto rejected = stagePcm16Asset(collision, collisionRoot);
    require(!rejected.error.isEmpty() && rejected.stagedPath.isEmpty() &&
        !rejected.stagedFileCreated && readBytes(collision) == extended,
        "a conversion destination matching the original must fail without overwriting it");

    const QString blocked = QDir(root).filePath("conversion-blocked-workspace");
    writeBytes(blocked, QByteArrayLiteral("not a directory"));
    const auto failed = stagePcm16Asset(stereoPath, blocked, 48000);
    require(!failed.error.isEmpty() && !failed.stagedFileCreated && failed.stagedPath.isEmpty() &&
        readBytes(stereoPath) == stereoBytes, "failed destination creation must retain the original and publish no asset");
}

void testInvalidImportFormats(const QString& root)
{
    QVector<QByteArray> invalid;
    auto wrongGuid = importWav(32, {0, 0}, false, true, 24);
    wrongGuid[59] = 0;
    invalid.append(wrongGuid);
    auto wrongValidBits = importWav(24, {0, 0}, false, true, 25);
    invalid.append(wrongValidBits);
    auto compressed = importWav(16, {0, 0});
    compressed[20] = 6;
    invalid.append(compressed);
    auto wrongAlign = importWav(24, {0, 0});
    wrongAlign[32] = 2;
    invalid.append(wrongAlign);
    auto truncated = importWav(32, {0, 0}, true);
    truncated.chop(1);
    invalid.append(truncated);
    auto badExtension = importWav(32, {0, 0}, false, true, 24);
    badExtension[36] = 23;
    invalid.append(badExtension);
    invalid.append(importWav(24, {}));
    int index = 0;
    for (const auto& bytes : invalid) {
        const QString source = QDir(root).filePath(QStringLiteral("invalid-import/%1.wav").arg(index++));
        const QString workspace = QDir(root).filePath(QStringLiteral("invalid-workspace/%1").arg(index));
        writeBytes(source, bytes);
        const auto rejected = stagePcm16Asset(source, workspace, 48000);
        require(!rejected.error.isEmpty() && rejected.stagedPath.isEmpty() &&
            !rejected.stagedFileCreated && !QFileInfo::exists(workspace) && readBytes(source) == bytes,
            "invalid source must fail before staging, leaving its original bytes untouched");
    }
    const QString source = QDir(root).filePath("strict-pcm24.wav");
    writeBytes(source, importWav(24, {0, 0}));
    requireThrows([&] { (void)readWavMetadata(source); },
        "managed/shared asset validation must continue rejecting unconverted PCM24");
}

void testStagingBoundaryValidation(const QString& root)
{
    const QByteArray sourceBytes = pcm16Wav(48000, 1, 48);
    const QString source = QDir(root).absoluteFilePath(
        QStringLiteral("inputs/boundary.wav"));
    const QString workspace = QDir(root).absoluteFilePath(
        QStringLiteral("boundary-workspace"));
    writeBytes(source, sourceBytes);

    const StagedPcm16Asset unrestricted = stagePcm16Asset(
        source, workspace, 0, QStringLiteral("no-required-rate"));
    require(unrestricted.error.isEmpty() && !unrestricted.resampled &&
            unrestricted.metadata.sampleRate == 48000 &&
            readBytes(unrestricted.stagedPath) == sourceBytes,
        "zero requested rate must retain the source rate and exact bytes");
    for (int sampleRate : {8000, 384000}) {
        const StagedPcm16Asset boundary = stagePcm16Asset(
            source, workspace, sampleRate,
            QStringLiteral("rate-%1").arg(sampleRate));
        require(boundary.error.isEmpty() && boundary.resampled &&
                boundary.metadata.sampleRate == sampleRate &&
                boundary.metadata.frames == sampleRate / 1000,
            "maintained minimum and maximum sample rates must remain stageable");
    }
    for (int sampleRate : {-1, 1, 7999, 384001}) {
        const StagedPcm16Asset invalid = stagePcm16Asset(
            source, workspace, sampleRate, QStringLiteral("imported"));
        require(!invalid.error.isEmpty() && invalid.stagedPath.isEmpty(),
            "invalid requested sample rates must reject before filesystem mutation");
    }
    for (const QString& invalidRoot : {QString{}, QStringLiteral("   "),
            QStringLiteral("relative-staging")}) {
        const StagedPcm16Asset invalid = stagePcm16Asset(
            source, invalidRoot, 48000, QStringLiteral("imported"));
        require(!invalid.error.isEmpty() && invalid.stagedPath.isEmpty(),
            "blank or relative staging roots must reject");
    }
    for (const QString& invalidFolder : {QString{}, QStringLiteral("."),
            QStringLiteral(".."), QStringLiteral("../escape"),
            QStringLiteral("nested/folder"), QStringLiteral("C:\\escape")}) {
        const StagedPcm16Asset invalid = stagePcm16Asset(
            source, workspace, 48000, invalidFolder);
        require(!invalid.error.isEmpty() && invalid.stagedPath.isEmpty(),
            "asset staging must reject traversal, absolute, and nested folder names");
    }
    require(!QFileInfo::exists(QDir(root).absoluteFilePath(
                QStringLiteral("escape/%1.wav").arg(sha256(sourceBytes)))),
        "unsafe asset folders must not escape the workspace");

    const QString blockedRoot = QDir(root).absoluteFilePath(
        QStringLiteral("blocked-workspace"));
    const QString blocker = QDir(blockedRoot).absoluteFilePath(
        QStringLiteral("imported"));
    writeBytes(blocker, QByteArrayLiteral("owned blocker"));
    const StagedPcm16Asset blocked = stagePcm16Asset(
        source, blockedRoot, 48000, QStringLiteral("imported"));
    require(!blocked.error.isEmpty() && readBytes(blocker) == QByteArrayLiteral("owned blocker"),
        "a staging-directory collision must reject without replacing the blocking file");
}

LooperLane materializedLane(
    const QString& id,
    const QString& name,
    const QString& path,
    const QByteArray& bytes)
{
    LooperLane lane;
    lane.id = id;
    lane.name = name;
    lane.assetPath = path;
    lane.assetHash = sha256(bytes);
    lane.sampleRate = 48000;
    lane.sourceFrames = 48;
    lane.originKind = QStringLiteral("imported");
    return lane;
}

void testTransactionalAssetMaterialization(const QString& root)
{
    const QByteArray occupiedBytes = pcm16Wav(48000, 1, 12);
    const QByteArray firstBytes = pcm16Wav(48000, 1, 48);
    const QByteArray secondBytes = pcm16Wav(48000, 2, 31);
    const QString sourceRoot = QDir(root).absoluteFilePath(
        QStringLiteral("materialize-source"));
    const QString targetRoot = QDir(root).absoluteFilePath(
        QStringLiteral("materialize-target"));
    const QString occupied = QDir(targetRoot).absoluteFilePath(
        QStringLiteral("imported/Same.wav"));
    const QString first = QDir(sourceRoot).absoluteFilePath(
        QStringLiteral("first.wav"));
    const QString firstAlias = QDir(sourceRoot).absoluteFilePath(
        QStringLiteral("first-alias.wav"));
    const QString second = QDir(sourceRoot).absoluteFilePath(
        QStringLiteral("second.wav"));
    writeBytes(occupied, occupiedBytes);
    writeBytes(first, firstBytes);
    writeBytes(firstAlias, firstBytes);
    writeBytes(second, secondBytes);

    LooperProject project;
    require(project.appendLane(0, materializedLane(
                QStringLiteral("first"), QStringLiteral("Same"), first, firstBytes)) &&
            project.appendLane(0, materializedLane(
                QStringLiteral("duplicate"), QStringLiteral("Alias"), firstAlias, firstBytes)) &&
            project.appendLane(0, materializedLane(
                QStringLiteral("second"), QStringLiteral("Same"), second, secondBytes)),
        "could not construct materialization fixture");

    const jam2::gui::LooperAssetMaterializationResult result =
        jam2::gui::materializeLooperAssets(project, sourceRoot, targetRoot);
    require(result.succeeded() && result.createdPaths.size() == 2,
        "valid external assets must materialize exactly once per content hash");
    const QVector<LooperLane>& lanes = result.project.banks().at(0).lanes;
    require(lanes.at(0).assetPath == QStringLiteral("imported/Same-2.wav") &&
            lanes.at(1).assetPath == lanes.at(0).assetPath &&
            lanes.at(2).assetPath == QStringLiteral("imported/Same-3.wav"),
        "portable filename collisions and duplicate hashes must resolve deterministically");
    require(readBytes(occupied) == occupiedBytes &&
            readBytes(QDir(targetRoot).absoluteFilePath(lanes.at(0).assetPath)) == firstBytes &&
            readBytes(QDir(targetRoot).absoluteFilePath(lanes.at(2).assetPath)) == secondBytes,
        "materialization must preserve occupied files and copy exact WAV bytes");

    const jam2::gui::LooperAssetMaterializationResult repeated =
        jam2::gui::materializeLooperAssets(result.project, targetRoot, targetRoot);
    require(repeated.succeeded() && repeated.createdPaths.isEmpty() &&
            repeated.project.toJson() == result.project.toJson(),
        "already-materialized project assets must be an idempotent no-copy operation");

    const QString rollbackRoot = QDir(root).absoluteFilePath(
        QStringLiteral("materialize-rollback"));
    LooperProject failing = project;
    failing.banks()[0].lanes[2].assetHash = QString(64, QLatin1Char('f'));
    const jam2::gui::LooperAssetMaterializationResult failed =
        jam2::gui::materializeLooperAssets(failing, sourceRoot, rollbackRoot);
    require(!failed.succeeded() && failed.createdPaths.isEmpty() &&
            QDir(QDir(rollbackRoot).absoluteFilePath(QStringLiteral("imported")))
                .entryList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
        "a later invalid asset must roll back every file created by the transaction");

    const QString explicitRollbackRoot = QDir(root).absoluteFilePath(
        QStringLiteral("materialize-explicit-rollback"));
    const jam2::gui::LooperAssetMaterializationResult committedCandidate =
        jam2::gui::materializeLooperAssets(project, sourceRoot, explicitRollbackRoot);
    require(committedCandidate.succeeded() &&
            !committedCandidate.createdPaths.isEmpty() &&
            jam2::gui::rollbackLooperAssetMaterialization(
                committedCandidate.createdPaths).isEmpty(),
        "a caller-abandoned successful candidate must support exact rollback");
    for (const QString& path : committedCandidate.createdPaths) {
        require(!QFileInfo::exists(path),
            "explicit materialization rollback left a created asset behind");
    }

    const jam2::gui::LooperAssetMaterializationResult invalidTarget =
        jam2::gui::materializeLooperAssets(
            project, sourceRoot, QStringLiteral("relative-target"));
    require(!invalidTarget.succeeded() && invalidTarget.createdPaths.isEmpty(),
        "relative materialization roots must reject before filesystem mutation");
}

LooperLane lane(
    const QString& id,
    const QString& hash,
    const QString& path,
    const QString& name)
{
    LooperLane value;
    value.id = id;
    value.assetHash = hash;
    value.assetPath = path;
    value.name = name;
    value.sampleRate = path.isEmpty() ? 0 : 48000;
    value.sourceFrames = path.isEmpty() ? 0 : 48000;
    return value;
}

const LooperLane* findHash(const LooperProject& project, const QString& hash)
{
    const auto& lanes = project.banks().at(0).lanes;
    const auto found = std::find_if(lanes.cbegin(), lanes.cend(),
        [&hash](const LooperLane& candidate) {
            return candidate.assetHash == hash;
        });
    return found == lanes.cend() ? nullptr : &*found;
}

void testFourPeerReturnedTake()
{
    LooperProject recorded;
    auto first = lane("guitar", QString(64, 'a'), "first.wav", "Guitar"); first.takeNumber = 1;
    require(recorded.appendLane(0, first), "initial shared track");
    SharedTrackContribution stale;
    stale.contributionId = "echo-one"; stale.targetLaneId = first.id; stale.assetHash = first.assetHash;
    stale.sampleRate = first.sampleRate; stale.sourceFrames = first.sourceFrames; stale.name = first.name;
    stale.item = TrackItemMetadata::fromLane(first);
    TrackEditController editor(recorded);
    auto second = first; second.id = "second"; second.assetHash = QString(64, 'b'); second.assetPath = "second.wav";
    require(editor.attachRecording(0, 0, second), "new take retains the former main WAV");
    std::array<LooperProject, 4> peers{recorded, recorded, recorded, recorded};
    for (int i = 0; i < 4; ++i) {
        const auto before = peers[i].toJson();
        for (int delivery = 0; delivery < 3; ++delivery) {
            stale.contributionId = QString("echo-%1-%2").arg(i).arg(delivery);
            require(applySharedTrackContribution(peers[i], stale, "received-first.wav", true, true) == SharedTrackContributionResult::Unchanged &&
                peers[i].toJson() == before, "delayed or repeated old main offers cannot create lanes or replace the new take on any peer");
        }
        auto annotated = stale; annotated.reference.kind = "drums";
        require(applySharedTrackContribution(peers[i], annotated, "received-first.wav", true, true) == SharedTrackContributionResult::Changed,
            "retained source can acquire legitimate reference metadata");
        const int match = matchingSharedTrackItem(peers[i].banks()[0].lanes, first.id, first.assetHash, stale.item);
        require(match >= 0 && peers[i].banks()[0].lanes[match].itemKind == TrackItemKind::Take &&
            peers[i].banks()[0].lanes[match].trackId == first.id, "a returned main offer cannot promote its retained take to a root lane");
        const auto active = peers[i].banks()[0].lanes.front();
        const auto origin = peers[i].banks()[0].lanes[match].originKind;
        require(applySharedTrackContribution(peers[i], stale, "repaired-first.wav", false, false) == SharedTrackContributionResult::Changed &&
            peers[i].banks()[0].lanes[match].assetPath == "repaired-first.wav" &&
            peers[i].banks()[0].lanes[match].itemKind == TrackItemKind::Take &&
            peers[i].banks()[0].lanes[match].originKind == origin && peers[i].banks()[0].lanes.front().assetHash == active.assetHash,
            "missing retained WAV is repaired without changing the active take or recording ownership");
    }
    auto distinct = stale; distinct.targetLaneId = "other-track"; distinct.contributionId = "different-recording";
    const int count = peers[0].banks()[0].lanes.size();
    require(applySharedTrackContribution(peers[0], distinct, "first.wav", false, true) == SharedTrackContributionResult::Changed &&
        peers[0].banks()[0].lanes.size() == count + 1, "same audio on a genuinely different numbered track is retained");
    const auto beforeInvalid = peers[0].toJson(); distinct.bankIndex = -1;
    require(applySharedTrackContribution(peers[0], distinct, "first.wav", false, true) == SharedTrackContributionResult::Rejected &&
        peers[0].toJson() == beforeInvalid, "invalid returned contribution leaves the model intact");
}

void testSynchronizedLaneMerge()
{
    const QString hashA(64, QLatin1Char('a'));
    const QString hashB(64, QLatin1Char('b'));
    const QString hashC(64, QLatin1Char('c'));
    const QString hashD(64, QLatin1Char('d'));
    const QString hashE(64, QLatin1Char('e'));

    LooperProject local;
    LooperLane sameHash = lane(
        QStringLiteral("local-hash"), hashA, QStringLiteral("C:/local/a.wav"),
        QStringLiteral("Local mix state"));
    sameHash.gainDb = -7.5;
    sameHash.muted = true;
    sameHash.solo = true;
    sameHash.localOnly = true;
    sameHash.originKind = QStringLiteral("recorded");
    LooperLane conflict = lane(
        QStringLiteral("conflict"), hashB, QStringLiteral("C:/local/b.wav"),
        QStringLiteral("Local conflict"));
    conflict.gainDb = -3.0;
    LooperLane removedWav = lane(
        QStringLiteral("removed-wav"), hashC, QStringLiteral("C:/local/c.wav"),
        QStringLiteral("Retained lane"));
    removedWav.gainDb = -9.0;
    removedWav.solo = true;
    const LooperLane unrelated = lane(
        QStringLiteral("omitted"), hashE, QStringLiteral("C:/local/e.wav"),
        QStringLiteral("Authoritatively omitted"));
    require(local.appendLane(0, sameHash) && local.appendLane(0, conflict) &&
            local.appendLane(0, removedWav) && local.appendLane(0, unrelated),
        "could not construct local synchronized lanes");

    LooperProject remote;
    LooperLane remoteHash = lane(
        QStringLiteral("remote-hash"), hashA, QStringLiteral("remote/a.wav"),
        QStringLiteral("Remote arrangement name"));
    remoteHash.gainDb = 0.0;
    LooperLane remoteConflict = lane(
        QStringLiteral("conflict"), hashD, QStringLiteral("remote/d.wav"),
        QStringLiteral("Remote conflict"));
    LooperLane withoutWav = lane(
        QStringLiteral("removed-wav"), {}, {}, QStringLiteral("Retained lane"));
    require(remote.appendLane(0, remoteHash) && remote.appendLane(0, remoteConflict) &&
            remote.appendLane(0, withoutWav),
        "could not construct remote synchronized lanes");

    QJsonObject song{{QStringLiteral("looper"), remote.toJson(true)}};
    require(mergeSynchronizedLooperLanes(song, local) == 1,
        "one same-ID/different-asset conflict must preserve one re-keyed local lane");
    LooperProject merged;
    require(merged.loadJson(song.value(QStringLiteral("looper")).toObject()) &&
            merged.banks().at(0).lanes.size() == 4,
        "synchronized merge must retain remote authority plus the real conflict");

    const LooperLane* matched = findHash(merged, hashA);
    const LooperLane* localConflict = findHash(merged, hashB);
    const LooperLane* remoteConflictResult = findHash(merged, hashD);
    require(matched != nullptr && matched->name == QStringLiteral("Remote arrangement name") &&
                matched->assetPath == sameHash.assetPath && matched->localOnly &&
                matched->originKind == sameHash.originKind && matched->muted && matched->solo &&
                std::abs(matched->gainDb - sameHash.gainDb) < 0.000001,
            "same-hash merge must keep remote arrangement data and exact local mix/path state");
    require(localConflict != nullptr && remoteConflictResult != nullptr &&
            localConflict->id != QStringLiteral("conflict") &&
            remoteConflictResult->id == QStringLiteral("conflict") &&
            localConflict->assetPath == conflict.assetPath,
        "same-ID/different-asset merge must keep both lanes under unique stable IDs");
    require(findHash(merged, hashE) == nullptr,
        "authoritatively omitted unrelated lanes must not bounce back");
    const auto removed = std::find_if(
        merged.banks().at(0).lanes.cbegin(), merged.banks().at(0).lanes.cend(),
        [](const LooperLane& candidate) {
            return candidate.id == QStringLiteral("removed-wav");
        });
    require(removed != merged.banks().at(0).lanes.cend() &&
            removed->assetHash.isEmpty() && removed->assetPath.isEmpty() &&
            removed->solo && std::abs(removed->gainDb + 9.0) < 0.000001,
        "authoritative WAV removal must keep lane-local mix without cloning deleted audio");

    const QString conflictId = localConflict->id;
    require(mergeSynchronizedLooperLanes(song, local) == 0,
        "repeating a synchronized merge must not preserve another clone");
    LooperProject repeated;
    require(repeated.loadJson(song.value(QStringLiteral("looper")).toObject()) &&
            repeated.banks().at(0).lanes.size() == 4 &&
            findHash(repeated, hashB) != nullptr &&
            findHash(repeated, hashB)->id == conflictId,
        "repeated synchronized merge must be lane- and ID-idempotent");

    QJsonObject invalid{{QStringLiteral("title"), QStringLiteral("unchanged")},
        {QStringLiteral("looper"), QJsonObject{{QStringLiteral("banks"), QJsonArray{}}}}};
    const QJsonObject original = invalid;
    require(mergeSynchronizedLooperLanes(invalid, local) == 0 && invalid == original &&
            mergeLocalOnlyLooperLanes(invalid, local) == 0 && invalid == original,
        "invalid incoming looper data must reject without mutating its song object");
}

void testSharedRecordingHistory()
{
    LooperProject project;
    LooperLane root;
    root.id = "root";
    root.name = "Guitar";
    require(project.appendLane(0, root), "shared recording root");
    TrackEditController editor(project);
    auto captured = lane("capture", QString(64, 'a'), "capture.wav", "Guitar");
    captured.sourceFrames = 2500;
    captured.sampleRate = 48000;
    captured.originKind = "recorded";
    TrackRecordingPlan plan;
    plan.loopEnd = 1000;
    plan.mode = TrackRecordMode::Overdub;
    require(editor.attachRecordingPasses(0, 0, captured, plan), "record shared layers");
    QJsonObject shared{{"looper", project.toJson(true)}};
    mergeSynchronizedLooperLanes(shared, project);
    require(project.loadJson(shared.value("looper").toObject()), "apply authoritative shared layer metadata");
    require(editor.undo() && project.banks()[0].lanes.size() == 3,
            "sharing preserves local provenance so latest recorded layer remains undoable");
    require(editor.redo() && project.banks()[0].lanes.size() == 4, "redo restores only last shared layer");
    project.banks()[0].lanes.last().startFrame += 1;
    require(!editor.undo(), "actual timeline modification still protects history from conflicting undo");
}

void testPendingRecordingItems()
{
    LooperProject project;
    LooperLane root; root.id = "grouped"; root.name = "Guitar";
    require(project.appendLane(0, root), "pending publication root");
    TrackEditController editor(project);
    auto captured = lane("capture", QString(64, 'a'), "capture.wav", "Guitar");
    captured.sourceFrames = 2500; captured.sampleRate = 48000;
    TrackRecordingPlan plan; plan.loopEnd = 1000; plan.mode = TrackRecordMode::Overdub;
    require(editor.attachRecordingPasses(0, 0, captured, plan), "pending publication layer stack");
    plan.mode = TrackRecordMode::NewTake; captured.assetHash = QString(64, 'b'); captured.sourceFrames = 500;
    require(editor.attachRecordingPasses(0, 0, captured, plan), "pending publication independent take");
    int first = -1, second = -1;
    for (int i = 0; i < project.banks()[0].lanes.size(); ++i)
        if (project.banks()[0].lanes[i].itemKind == TrackItemKind::Take)
        {
            if (project.banks()[0].lanes[i].takeNumber == 1) first = i;
            if (project.banks()[0].lanes[i].takeNumber == 2) second = i;
        }
    require(first >= 0 && second >= 0, "pending publication retains both take rows");
    const auto saved = project.toJson();
    auto incoming = QJsonObject{{"looper", saved}};
    auto incomingLooper = saved; auto pendingBanks = incomingLooper["banks"].toArray();
    auto pendingBank = pendingBanks[0].toObject(); auto pendingItems = pendingBank["lanes"].toArray();
    const auto headerId = project.banks()[0].lanes[first].id;
    pendingItems.removeAt(first); pendingBank["lanes"] = pendingItems; pendingBanks[0] = pendingBank;
    incomingLooper["banks"] = pendingBanks; incoming["looper"] = incomingLooper;
    const QSet<QString> pendingRecording{headerId, "grouped", project.banks()[0].lanes[second].id};
    require(!reconcilePendingRecordedItems(incoming, project, pendingRecording),
            "a WAV acknowledgement alone does not acknowledge an omitted layer-only take header");
    LooperProject retained;
    require(retained.loadJson(incoming["looper"].toObject()) && retained.toJson(true) == project.toJson(true) &&
                reconcilePendingRecordedItems(incoming, project, pendingRecording),
            "pending recording reconciliation preserves the complete typed take edit until acknowledgement");
}

void testLocalOnlyLaneMerge(const QString& root)
{
    const QString hashA(64, QLatin1Char('a'));
    const QString hashB(64, QLatin1Char('b'));
    const QString hashC(64, QLatin1Char('c'));
    const QString hashD(64, QLatin1Char('d'));
    const QString hashE(64, QLatin1Char('e'));
    const QString localFolder = QDir(root).absoluteFilePath(QStringLiteral("local"));

    LooperProject local;
    LooperLane hashed = lane(
        QStringLiteral("hashed-local"), hashA,
        QDir(localFolder).absoluteFilePath(QStringLiteral("hashed.wav")),
        QStringLiteral("Hashed local take"));
    hashed.localOnly = true;
    hashed.originKind = QStringLiteral("recorded");
    LooperLane pathOnly = lane(
        QStringLiteral("path-only"), {},
        QDir(localFolder).absoluteFilePath(QStringLiteral("path-only.wav")),
        QStringLiteral("Path-only local take"));
    pathOnly.localOnly = true;
    pathOnly.originKind = QStringLiteral("recorded");
    LooperLane reference = lane(
        QStringLiteral("reference"), hashB,
        QDir(localFolder).absoluteFilePath(QStringLiteral("reference.wav")),
        QStringLiteral("Reference"));
    reference.localOnly = true;
    reference.referenceKind = QStringLiteral("chords");
    LooperLane legacyReference = lane(
        QStringLiteral("legacy-reference"), hashC,
        QDir(localFolder).absoluteFilePath(QStringLiteral("legacy.wav")),
        QStringLiteral("Practice Drums"));
    legacyReference.localOnly = true;
    LooperLane nonLocal = lane(
        QStringLiteral("non-local"), hashE,
        QDir(localFolder).absoluteFilePath(QStringLiteral("non-local.wav")),
        QStringLiteral("Shared lane"));
    LooperLane noPath = lane(
        QStringLiteral("no-path"), {}, {}, QStringLiteral("No path"));
    noPath.localOnly = true;
    require(local.appendLane(0, hashed) && local.appendLane(0, pathOnly) &&
            local.appendLane(0, reference) && local.appendLane(0, legacyReference) &&
            local.appendLane(0, nonLocal) && local.appendLane(0, noPath),
        "could not construct local-only lane fixtures");

    LooperProject remote;
    LooperLane collision = lane(
        QStringLiteral("path-only"), hashD, QStringLiteral("remote/collision.wav"),
        QStringLiteral("Remote collision"));
    require(remote.appendLane(0, collision), "could not construct remote collision");
    QJsonObject song{{QStringLiteral("looper"), remote.toJson()}};

    require(mergeLocalOnlyLooperLanes(song, local) == 2,
        "only the hashed and path-only local takes must be preserved");
    LooperProject merged;
    require(merged.loadJson(song.value(QStringLiteral("looper")).toObject()) &&
            merged.banks().at(0).lanes.size() == 3 &&
            findHash(merged, hashA) != nullptr && findHash(merged, hashB) == nullptr &&
            findHash(merged, hashC) == nullptr && findHash(merged, hashE) == nullptr,
        "local-only merge must exclude managed references and non-local lanes");
    const auto pathMatches = std::count_if(
        merged.banks().at(0).lanes.cbegin(), merged.banks().at(0).lanes.cend(),
        [&pathOnly](const LooperLane& candidate) {
            return candidate.assetPath == pathOnly.assetPath;
        });
    const auto preservedPath = std::find_if(
        merged.banks().at(0).lanes.cbegin(), merged.banks().at(0).lanes.cend(),
        [&pathOnly](const LooperLane& candidate) {
            return candidate.assetPath == pathOnly.assetPath;
        });
    require(pathMatches == 1 && preservedPath != merged.banks().at(0).lanes.cend() &&
            preservedPath->id != pathOnly.id && preservedPath->localOnly,
        "a path-only local lane must survive an ID collision exactly once under a new ID");
    const QString preservedPathId = preservedPath->id;

    require(mergeLocalOnlyLooperLanes(song, local) == 0,
        "repeating a local-only merge must not append hashless WAV lanes again");
    LooperProject repeated;
    require(repeated.loadJson(song.value(QStringLiteral("looper")).toObject()) &&
            repeated.banks().at(0).lanes.size() == 3,
        "repeated local-only merge must preserve the exact lane count");
    const auto repeatedPath = std::find_if(
        repeated.banks().at(0).lanes.cbegin(), repeated.banks().at(0).lanes.cend(),
        [&pathOnly](const LooperLane& candidate) {
            return candidate.assetPath == pathOnly.assetPath;
        });
    require(repeatedPath != repeated.banks().at(0).lanes.cend() &&
            repeatedPath->id == preservedPathId,
        "repeated path-only preservation must retain the first generated lane identity");
}

void testSynchronizedSongStructure()
{
    const auto section = [](const QString& id, const QString& chord) {
        return QJsonObject{{"id", id}, {"label", id}, {"name", id}, {"beats", 32},
            {"chords", QJsonArray{chord}}, {"generated_kind", "practice"}};
    };
    const auto bank = [](const QString& id, const QString& laneId) {
        return QJsonObject{{"id", id}, {"lanes", QJsonArray{QJsonObject{{"id", laneId}}}},
            {"timing", QJsonObject{{"bpm", 120}}}};
    };
    const QJsonArray steps{QJsonObject{{"bank", 0}, {"repeats", 1}},
        QJsonObject{{"bank", 1}, {"repeats", 1}}};
    const QJsonObject localLooper{{"banks", QJsonArray{bank("A", "custom-A"), bank("B", "custom-B")}},
        {"active_bank", 1}, {"arrangement", QJsonObject{{"steps", steps}}}};
    QJsonObject local{{"sections", QJsonArray{section("old-A", "C"), section("old-B", "Dm")}},
        {"looper", localLooper}};
    const QJsonObject incomingLooper{{"banks", QJsonArray{
        bank("A", "remote-A"), bank("B", "remote-B"), bank("C", "remote-C")}}};
    QJsonObject incoming{{"sections", QJsonArray{section("old-A", "F"), section("old-B", "G"),
        section("new-C", "Am")}}, {"looper", incomingLooper}};
    require(reconcileSynchronizedSongStructure(local, incoming), "valid added section must merge");
    auto sections = local.value("sections").toArray();
    auto banks = local.value("looper").toObject().value("banks").toArray();
    require(sections.size() == 3 && banks.size() == 3 &&
            sections[0].toObject().value("chords").toArray()[0] == QJsonValue("C") &&
            sections[2].toObject().value("id") == QJsonValue("new-C") &&
            !sections[2].toObject().contains("chords") &&
            !sections[2].toObject().contains("generated_kind") &&
            banks[0].toObject().value("lanes").toArray()[0].toObject().value("id") == QJsonValue("custom-A") &&
            banks[2].toObject().value("lanes").toArray().isEmpty(),
        "structure must grow atomically without importing unshared ideas or WAV lanes");
    const QJsonObject once = local;
    require(reconcileSynchronizedSongStructure(local, incoming) && local == once,
        "repeated structure snapshots must be idempotent");
    // A replacement identity at the same position must not inherit old notes.
    incoming.insert("sections", QJsonArray{section("replacement-A", "F")});
    incoming.insert("looper", QJsonObject{{"banks", QJsonArray{bank("A", "remote-A")}}});
    require(reconcileSynchronizedSongStructure(local, incoming), "removed sections must merge");
    sections = local.value("sections").toArray();
    const auto looper = local.value("looper").toObject();
    require(sections.size() == 1 && !sections[0].toObject().contains("chords") &&
            looper.value("banks").toArray().size() == 1 && looper.value("active_bank").toInt() == 0 &&
            looper.value("arrangement").toObject().value("steps").toArray().size() == 1,
        "removal must drop corresponding banks, stale notes and invalid arrangement references");
    const QJsonObject valid = local;
    incoming.insert("sections", QJsonArray{section("x", "F"), section("x", "G")});
    require(!reconcileSynchronizedSongStructure(local, incoming) && local == valid,
        "mismatched section and bank counts must reject without partial mutation");
    incoming.insert("looper", QJsonObject{{"banks", QJsonArray{bank("A", "a"), bank("B", "b")}}});
    require(!reconcileSynchronizedSongStructure(local, incoming) && local == valid,
        "duplicate section identities must reject without partial mutation");
}

void testPendingWavPresentation()
{
    LooperLane playing;
    playing.id = "playing"; playing.assetHash = "old"; playing.assetPath = "old.wav";
    playing.sourceFrames = 48000;
    LooperLane incoming;
    incoming.id = "new"; incoming.assetHash = "new-hash"; incoming.name = "Incoming";
    incoming.sampleRate = 48000; incoming.sourceFrames = 96000;
    incoming.startFrame = 12000; incoming.stopFrame = 108000;
    QVector<PendingTrackLane> pending{{incoming}};
    auto views = presentPendingTrackLanes({playing}, pending, {}, {}, 0, 0);
    require(views.size() == 2 && !views[0].pending() && views[0].lane.assetPath == "old.wav" &&
        views[1].availability == TrackWavAvailability::Waiting &&
        views[1].lane.sourceFrames == 96000 && views[1].lane.startFrame == 12000 &&
        views[1].lane.stopFrame == 108000 && views[1].lane.assetPath.isEmpty(),
        "metadata displays the pending extent without changing the playing lane");
    views = presentPendingTrackLanes({playing}, pending, {}, "new-hash", 25, 100);
    require(views[1].availability == TrackWavAvailability::Receiving &&
        views[1].receivedBytes == 25 && views[1].totalBytes == 100,
        "accepted bytes are attached only to their WAV");
    views = presentPendingTrackLanes({playing}, pending, {}, "other-hash", 25, 100);
    require(views[1].totalBytes == 0 && views[1].availability == TrackWavAvailability::Waiting,
        "unrelated transfers cannot advance another placeholder");
    views = presentPendingTrackLanes({playing}, pending, {}, "new-hash", 150, 100);
    require(views[1].receivedBytes == 100 && views[1].availability == TrackWavAvailability::Validating,
        "full byte arrival still waits for validation");
    views = presentPendingTrackLanes({playing}, pending, {"new-hash"}, {}, 0, 0);
    require(views[1].availability == TrackWavAvailability::WaitingForBatch,
        "validated bytes wait for atomic batch application");
    incoming.assetPath = "validated.wav";
    views = presentPendingTrackLanes({playing, incoming}, pending, {"new-hash"}, {}, 0, 0);
    require(views.size() == 2 && !views[1].pending() && views[1].lane.assetPath == "validated.wav",
        "validated application replaces the placeholder without duplicating the lane");
    views = presentPendingTrackLanes({playing}, {}, {}, {}, 0, 0);
    require(views.size() == 1 && views[0].lane.id == "playing",
        "cancellation removes the overlay and retains playing audio");
    incoming.id = "playing"; incoming.assetPath.clear();
    views = presentPendingTrackLanes({playing}, {{incoming, true, "contribution"}}, {}, {}, 0, 0);
    require(views.size() == 2 && !views[0].pending() && views[1].lane.id == "contribution",
        "an occupied contribution target retains its lane and gets a distinct placeholder");
    incoming.id = "new";
    auto olderOffer = incoming; olderOffer.startFrame = 0;
    views = presentPendingTrackLanes({playing},
        {{incoming}, {olderOffer, true, "contribution"}}, {}, {}, 0, 0);
    require(views.size() == 2 && views[1].lane.startFrame == 12000,
        "a batch offer does not overwrite newer snapshot placement or duplicate its placeholder");
}

void testSharedReferenceClassification()
{
    QJsonObject wire;
    TrackReferenceMetadata{"drums", "recipe-hash", 123.0, true}.writeTo(wire);
    LooperLane received;
    received.originKind = "peer";
    TrackReferenceMetadata::fromJson(wire).applyTo(received);
    require(received.referenceKind == "drums" && received.referenceSourceSignature == "recipe-hash" &&
        received.referenceBpm == 123.0 && received.referenceStale,
        "generic WAV sharing must retain reference identity so idea clearing can remove it");
    const auto legacy = TrackReferenceMetadata::fromJson({});
    require(legacy.kind.isEmpty() && legacy.bpm == 0 && !legacy.stale,
        "legacy custom track offers remain ordinary WAV tracks");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    try {
        QTemporaryDir root = makeRoot();
        testSharedReferenceClassification();
        SharedSongProposalStaging proposals;
        const QJsonObject applied{{"idea", "old"}, {"tracks", "old"}};
        auto idea = applied; idea["idea"] = "cleared";
        proposals.stage(idea, 12, 41, SharedSongScope::IdeaFull);
        auto tracks = proposals.base(applied, 12, 41); tracks["tracks"] = "removed-reference";
        proposals.stage(tracks, 12, 42);
        proposals.reject(41);
        require(proposals.scopes(12, 42) == QVector<SharedSongScope>{SharedSongScope::IdeaFull, SharedSongScope::Tracks},
            "superseding validation lost an earlier scope's required publication");
        require(proposals.base(applied, 12, 42).value("idea") == "cleared" &&
            proposals.base(applied, 12, 42).value("tracks") == "removed-reference",
            "a later track scope or stale completion discarded the pending Idea edit");
        require(proposals.base(applied, 13, 42) == applied &&
            proposals.base(applied, 12, 43) == applied,
            "committed or cancelled proposal leaked into a different authority/generation");
        proposals.reject(42);
        require(proposals.base(applied, 12, 42) == applied,
            "failed asset validation retained its staged proposal");
        proposals.stage(applied, 13, 43);
        require(proposals.scopes(13, 43) == QVector<SharedSongScope>{SharedSongScope::Tracks},
            "a committed or rejected scope leaked into a new proposal");
        const auto song=[](const QString& name,const QString& hash,double gain=0) {
            return QJsonObject{{"looper",QJsonObject{{"banks",QJsonArray{QJsonObject{
                {"lanes",QJsonArray{QJsonObject{{"id","lane"},{"name",name},{"asset_hash",hash},{"gain_db",0}},
                    QJsonObject{{"id","other"},{"name","Other"},{"asset_hash",""},{"gain_db",gain}}}}}
            }}}}};
        };
        SharedSongProposalStaging pending;
        const auto empty=song("Empty Track 2",{});
        const auto imported=song("remove-during-transfer",QString(64,'a'));
        pending.stage(imported,20,1,SharedSongScope::Tracks,"A",imported);
        const auto other=song("Empty Track 2",{},-6);
        auto composed=mergeConcurrentLooperMetadata(empty,pending.base(empty,20,1),other);
        pending.stage(composed,20,2,SharedSongScope::Tracks,"B",other);
        const auto removal=song("remove-during-transfer",{});
        const auto editBase=pending.trackProposalBase(empty,"A",20,2);
        require(editBase==imported,"same-source superseding edit forgot its pending proposal base");
        const auto merged=mergeConcurrentLooperMetadata(editBase,pending.base(empty,20,2),removal);
        const auto lanes=merged.value("looper").toObject().value("banks").toArray().first().toObject()
            .value("lanes").toArray();
        const auto lane=lanes.first().toObject();
        require(lane.value("asset_hash").toString().isEmpty() && lane.value("name")=="remove-during-transfer" &&
            lanes.at(1).toObject().value("gain_db")==-6,"cancelling an unpublished WAV lost its name or a different peer's edit to another lane");
        require(pending.trackProposalBase(empty,"A",21,2)==empty &&
            pending.trackProposalBase(empty,"A",20,3)==empty,
            "pending peer edit survived a committed or cancelled generation");
        testPendingWavPresentation();
        testMetadataAndRejection(root.path());
        testTrackSidecarJson(root.path());
        testExactStagingAndRepair(root.path());
        testResampledStagingAndRepair(root.path());
        testImportConversion(root.path());
        testInvalidImportFormats(root.path());
        testStagingBoundaryValidation(root.path());
        testTransactionalAssetMaterialization(root.path());
        testSynchronizedSongStructure();
        testSynchronizedLaneMerge();
        testFourPeerReturnedTake();
        testSharedRecordingHistory();
        testPendingRecordingItems();
        testLocalOnlyLaneMerge(root.path());
        std::cout << "Track workspace support tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Track workspace support tests failed: " << error.what() << '\n';
        return 1;
    }
}
