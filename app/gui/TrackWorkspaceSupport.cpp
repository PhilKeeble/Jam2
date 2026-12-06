#include "TrackWorkspaceSupport.hpp"

#include "GuiLoopbackRecorder.hpp"

#include "pcm16_wav.hpp"
#include "runtime_limits.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <vector>

QJsonObject SharedSongProposalStaging::base(const QJsonObject& applied,
    quint64 authorityRevision, quint64 validationGeneration) const
{
    return !song_.isEmpty() && authorityRevision == authorityRevision_ &&
        validationGeneration == validationGeneration_ ? song_ : applied;
}

QJsonObject SharedSongProposalStaging::trackProposalBase(const QJsonObject& applied,
    const QString& source, quint64 authorityRevision, quint64 validationGeneration) const
{
    if (!song_.isEmpty() && authorityRevision==authorityRevision_ && validationGeneration==validationGeneration_)
        for (const auto& proposal : proposals_)
            if (proposal.source==source) return proposal.song;
    return applied;
}

void SharedSongProposalStaging::stage(const QJsonObject& composed,
    quint64 authorityRevision, quint64 validationGeneration, SharedSongScope scope,
    const QString& source, const QJsonObject& proposed)
{
    if (song_.isEmpty() || authorityRevision != authorityRevision_ ||
        validationGeneration == 0 || validationGeneration - 1 != validationGeneration_) {
        scopes_.clear(); proposals_.clear();
    }
    if (!scopes_.contains(scope)) scopes_.append(scope);
    if (scope==SharedSongScope::Tracks && !source.isEmpty() && !proposed.isEmpty()) {
        auto found=std::find_if(proposals_.begin(),proposals_.end(),[&](const Proposal& item) {
            return item.source==source;
        });
        if (found==proposals_.end()) proposals_.append({source,proposed});
        else found->song=proposed;
    }
    song_ = composed;
    authorityRevision_ = authorityRevision;
    validationGeneration_ = validationGeneration;
}

QVector<SharedSongScope> SharedSongProposalStaging::scopes(quint64 authorityRevision,
    quint64 validationGeneration) const
{
    return !song_.isEmpty() && authorityRevision == authorityRevision_ &&
        validationGeneration == validationGeneration_ ? scopes_ : QVector<SharedSongScope>{};
}

void SharedSongProposalStaging::reject(quint64 validationGeneration)
{
    if (validationGeneration == validationGeneration_) { song_ = {}; proposals_.clear(); }
}

TrackReferenceMetadata TrackReferenceMetadata::fromJson(const QJsonObject& object)
{
    return {object.value(QStringLiteral("reference_kind")).toString(),
        object.value(QStringLiteral("reference_source_signature")).toString(),
        object.value(QStringLiteral("reference_bpm")).toDouble(),
        object.value(QStringLiteral("reference_stale")).toBool()};
}

void TrackReferenceMetadata::writeTo(QJsonObject& object) const
{
    if (kind.isEmpty()) return;
    object.insert(QStringLiteral("reference_kind"), kind);
    object.insert(QStringLiteral("reference_source_signature"), sourceSignature);
    object.insert(QStringLiteral("reference_bpm"), bpm);
    object.insert(QStringLiteral("reference_stale"), stale);
}

void TrackReferenceMetadata::applyTo(LooperLane& lane) const
{
    lane.referenceKind = kind;
    lane.referenceSourceSignature = sourceSignature;
    lane.referenceBpm = bpm;
    lane.referenceStale = stale;
}

QVector<TrackLanePresentation> presentPendingTrackLanes(
    const QVector<LooperLane>& applied,
    const QVector<PendingTrackLane>& pending,
    const QSet<QString>& validatedHashes,
    const QString& incomingHash,
    qint64 receivedBytes,
    qint64 totalBytes)
{
    QVector<TrackLanePresentation> result;
    result.reserve(applied.size() + pending.size());
    for (const auto& lane : applied) result.append({lane});
    for (const auto& item : pending) {
        if (item.lane.assetHash.isEmpty() || item.lane.sourceFrames <= 0) continue;
        int index = -1;
        bool alreadyApplied = false;
        for (int i = 0; i < result.size(); ++i) {
            const auto& current = result.at(i);
            if (current.lane.id == item.lane.id ||
                (item.contribution && current.lane.assetHash == item.lane.assetHash)) {
                index = i;
                alreadyApplied = current.lane.assetHash == item.lane.assetHash &&
                    ((item.contribution && current.pending()) || !current.lane.assetPath.isEmpty());
                break;
            }
        }
        if (alreadyApplied) continue;
        LooperLane lane = item.lane;
        // Contributions may fill an empty target; an occupied target retains
        // its audio and a separate placeholder uses the contribution identity.
        if (item.contribution && index >= 0 &&
            !result.at(index).lane.assetHash.isEmpty() &&
            result.at(index).lane.assetHash != lane.assetHash) {
            lane.id = item.fallbackId;
            index = -1;
            for (int i = 0; i < result.size(); ++i)
                if (result.at(i).lane.id == lane.id) { index = i; break; }
        }
        lane.assetPath.clear();
        TrackLanePresentation view{lane, TrackWavAvailability::Waiting};
        if (validatedHashes.contains(lane.assetHash)) {
            view.availability = TrackWavAvailability::WaitingForBatch;
        } else if (lane.assetHash == incomingHash && totalBytes > 0) {
            view.totalBytes = totalBytes;
            view.receivedBytes = qBound<qint64>(0, receivedBytes, totalBytes);
            view.availability = view.receivedBytes == totalBytes
                ? TrackWavAvailability::Validating : TrackWavAvailability::Receiving;
        }
        if (index >= 0) result[index] = std::move(view);
        else result.append(std::move(view));
    }
    return result;
}

namespace {

std::filesystem::path nativeFilePath(const QString& path)
{
#if defined(_WIN32)
    return std::filesystem::path(path.toStdWString());
#else
    return std::filesystem::path(path.toUtf8().constData());
#endif
}

QString sha256FileHex(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        const QByteArray block = file.read(1024 * 1024);
        if (block.isEmpty() && file.error() != QFileDevice::NoError) return {};
        hash.addData(block);
    }
    return QString::fromLatin1(hash.result().toHex());
}

Qt::CaseSensitivity pathCaseSensitivity()
{
#if defined(_WIN32)
    return Qt::CaseInsensitive;
#else
    return Qt::CaseSensitive;
#endif
}

QString normalizedPath(const QString& path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed()));
}

bool samePath(const QString& first, const QString& second)
{
    return normalizedPath(first).compare(
        normalizedPath(second), pathCaseSensitivity()) == 0;
}

bool isSafeAssetFolder(const QString& folder)
{
    if (folder.isEmpty() || folder == QStringLiteral(".") ||
        folder == QStringLiteral("..")) {
        return false;
    }
    return std::all_of(folder.cbegin(), folder.cend(), [](QChar character) {
        return character.isLetterOrNumber() || character == QLatin1Char('-') ||
            character == QLatin1Char('_');
    });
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

QByteArray pcm16WavHeader(
    std::uint16_t channels,
    std::uint32_t sampleRate,
    std::uint32_t dataBytes)
{
    QByteArray header;
    header.reserve(44);
    header.append("RIFF", 4);
    appendLe32(header, 36U + dataBytes);
    header.append("WAVEfmt ", 8);
    appendLe32(header, 16U);
    appendLe16(header, 1U);
    appendLe16(header, channels);
    appendLe32(header, sampleRate);
    const std::uint16_t blockAlign = static_cast<std::uint16_t>(channels * 2U);
    appendLe32(header, sampleRate * static_cast<std::uint32_t>(blockAlign));
    appendLe16(header, blockAlign);
    appendLe16(header, 16U);
    header.append("data", 4);
    appendLe32(header, dataBytes);
    return header;
}

std::vector<std::int16_t> readPcm16Samples(
    const QString& path,
    const jam2::wav::Pcm16Info& info)
{
    if (info.data_bytes > static_cast<std::uint64_t>(
            (std::numeric_limits<std::size_t>::max)())) {
        throw std::length_error("WAV audio data is too large to import");
    }
    std::vector<std::int16_t> samples(
        static_cast<std::size_t>(info.data_bytes / sizeof(std::int16_t)));
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly) ||
        !source.seek(static_cast<qint64>(info.data_offset))) {
        throw std::runtime_error("could not open WAV audio data for resampling");
    }
    char* destination = reinterpret_cast<char*>(samples.data());
    qint64 remaining = static_cast<qint64>(info.data_bytes);
    while (remaining > 0) {
        const qint64 read = source.read(destination, remaining);
        if (read <= 0) {
            throw std::runtime_error("failed while reading WAV audio data for resampling");
        }
        destination += read;
        remaining -= read;
    }
#if Q_BYTE_ORDER == Q_BIG_ENDIAN
    for (std::int16_t& sample : samples) {
        sample = qFromLittleEndian(sample);
    }
#endif
    return samples;
}

QByteArray pcm16Bytes(const std::vector<std::int16_t>& samples)
{
    const auto byteCount = static_cast<qsizetype>(
        samples.size() * sizeof(std::int16_t));
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
    return QByteArray::fromRawData(
        reinterpret_cast<const char*>(samples.data()), byteCount);
#else
    QByteArray bytes(byteCount, Qt::Uninitialized);
    for (std::size_t index = 0; index < samples.size(); ++index) {
        qToLittleEndian(samples[index], bytes.data() + index * sizeof(std::int16_t));
    }
    return bytes;
#endif
}

std::vector<double> readImportSamples(const QString& path,
    const jam2::wav::PcmImportInfo& info, quint64& nonFiniteSamples)
{
    const std::size_t bytesPerSample = info.bits_per_sample / 8U;
    std::vector<double> samples(static_cast<std::size_t>(info.data_bytes / bytesPerSample));
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly) || !source.seek(static_cast<qint64>(info.data_offset))) {
        throw std::runtime_error("could not open WAV sample data for conversion");
    }
    std::array<unsigned char, 16384> bytes{};
    std::size_t cursor = 0;
    while (cursor < samples.size()) {
        const std::size_t count = std::min(samples.size() - cursor, bytes.size() / bytesPerSample);
        const qint64 byteCount = static_cast<qint64>(count * bytesPerSample);
        if (source.read(reinterpret_cast<char*>(bytes.data()), byteCount) != byteCount) {
            throw std::runtime_error("failed while reading WAV sample data for conversion");
        }
        for (std::size_t index = 0; index < count; ++index) {
            std::uint32_t raw = 0;
            for (std::size_t byte = 0; byte < bytesPerSample; ++byte) {
                raw |= static_cast<std::uint32_t>(bytes[index * bytesPerSample + byte]) << (byte * 8U);
            }
            double value = 0;
            if (info.floating_point) {
                value = static_cast<double>(std::bit_cast<float>(raw)) * 32768.0;
                if (!std::isfinite(value)) {
                    value = 0;
                    ++nonFiniteSamples;
                }
            } else {
                const unsigned unusedBits = info.bits_per_sample - info.valid_bits_per_sample;
                raw &= ~((std::uint32_t{1} << unusedBits) - 1U);
                const std::int64_t midpoint = std::int64_t{1} << (info.bits_per_sample - 1U);
                const std::int64_t signedValue = info.bits_per_sample == 8U
                    ? static_cast<std::int64_t>(raw) - midpoint
                    : (raw & static_cast<std::uint32_t>(midpoint)) != 0
                        ? static_cast<std::int64_t>(raw) - midpoint * 2
                        : static_cast<std::int64_t>(raw);
                value = static_cast<double>(signedValue) * (32768.0 / static_cast<double>(midpoint));
            }
            samples[cursor + index] = value;
        }
        cursor += count;
    }
    return samples;
}

std::vector<std::int16_t> quantizeImportSamples(const std::vector<double>& samples,
    bool dither, const QString& sourceHash, quint64& clippedSamples)
{
    // Content-seeded TPDF dither makes repeated imports byte-identical. Apply
    // only at the final reduction to 16 bits, after any sample-rate conversion.
    std::uint32_t state = sourceHash.left(8).toUInt(nullptr, 16);
    if (state == 0) state = 0x6d2b79f5U;
    const auto uniform = [&state] {
        state ^= state << 13U;
        state ^= state >> 17U;
        state ^= state << 5U;
        return static_cast<double>(state) / 4294967296.0;
    };
    std::vector<std::int16_t> output(samples.size());
    for (std::size_t index = 0; index < samples.size(); ++index) {
        double value = samples[index];
        if (value < -32768.0 || value > 32768.0) ++clippedSamples;
        value = std::clamp(value, -32768.0, 32767.0);
        if (dither) {
            const double first = uniform();
            value += first - uniform();
        }
        output[index] = static_cast<std::int16_t>(
            std::clamp(std::round(value), -32768.0, 32767.0));
    }
    return output;
}

bool isManagedPracticeReference(const LooperLane& lane)
{
    return !lane.referenceKind.isEmpty() ||
        lane.name == QStringLiteral("Practice Chords") ||
        lane.name == QStringLiteral("Practice Drums") ||
        lane.name == QStringLiteral("Practice Melody") ||
        lane.name == QStringLiteral("Practice Bass") ||
        lane.name == QStringLiteral("Practice Support");
}

} // namespace

QString StagedPcm16Asset::conversionLog() const
{
    if (!formatConverted && !resampled) return {};
    return QStringLiteral("WAV import converted %1: source_format=%2 source_bits=%3 source_valid_bits=%4 "
        "output_format=pcm16 channels=%5 source_rate=%6 target_rate=%7 source_frames=%8 "
        "output_frames=%9 clipped_samples=%10 nonfinite_samples=%11")
        .arg(QFileInfo(sourcePath).fileName())
        .arg(sourceFloatingPoint ? QStringLiteral("float") : QStringLiteral("pcm"))
        .arg(sourceBitsPerSample).arg(sourceValidBitsPerSample).arg(metadata.channels)
        .arg(sourceSampleRate).arg(metadata.sampleRate).arg(sourceFrames).arg(metadata.frames)
        .arg(clippedSamples).arg(nonFiniteSamples);
}

WavMetadata readWavMetadata(const QString& path)
{
    const jam2::wav::InspectResult inspected = jam2::wav::inspect_pcm16_file(nativeFilePath(path));
    if (!inspected) throw std::runtime_error(inspected.error);
    WavMetadata meta;
    meta.audioFormat = 1;
    meta.sampleRate = static_cast<int>(inspected.info.sample_rate);
    meta.channels = static_cast<int>(inspected.info.channels);
    meta.bitsPerSample = 16;
    meta.dataBytes = static_cast<qint64>(inspected.info.data_bytes);
    meta.frames = static_cast<qint64>(inspected.info.frames);
    const std::uint64_t durationMs = inspected.info.frames * 1000ULL / inspected.info.sample_rate;
    meta.durationMs = static_cast<int>(std::min<std::uint64_t>(
        durationMs,
        std::numeric_limits<int>::max()));
    meta.sha256 = sha256FileHex(path);
    if (meta.sha256.isEmpty()) throw std::runtime_error("failed to hash WAV");
    return meta;
}

QJsonObject readTrackSidecarJson(const QString& wavPath)
{
    QFile file(wavPath + QStringLiteral(".json"));
    constexpr qint64 kMaxSidecarBytes = 1024 * 1024;
    if (!file.open(QIODevice::ReadOnly) ||
        file.size() < 0 || file.size() > kMaxSidecarBytes) {
        return {};
    }
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    return document.isObject() ? document.object() : QJsonObject{};
}

StagedPcm16Asset stagePcm16Asset(
    const QString& sourcePath,
    const QString& stagingFolder,
    int expectedSampleRate,
    const QString& assetFolder)
{
    StagedPcm16Asset result;
    const QFileInfo sourceInfo(sourcePath);
    result.sourcePath = sourceInfo.absoluteFilePath();
    result.displayName = sourceInfo.completeBaseName();
    const QString trimmedStagingFolder = stagingFolder.trimmed();
    if (trimmedStagingFolder.isEmpty() ||
        !QFileInfo(trimmedStagingFolder).isAbsolute()) {
        result.error = QStringLiteral("WAV staging folder must be an absolute path");
        return result;
    }
    if (!isSafeAssetFolder(assetFolder)) {
        result.error = QStringLiteral(
            "WAV asset folder must be one safe directory name");
        return result;
    }
    if (expectedSampleRate != 0 &&
        !jam2::limits::valid_sample_rate(expectedSampleRate)) {
        result.error = QStringLiteral("requested WAV sample rate is outside the supported range");
        return result;
    }
    const auto inspected = jam2::wav::inspect_pcm_import_file(nativeFilePath(result.sourcePath));
    if (!inspected) {
        result.error = QString::fromStdString(inspected.error);
        return result;
    }
    result.sourceSampleRate = static_cast<int>(inspected.info.sample_rate);
    result.sourceFrames = static_cast<qint64>(inspected.info.frames);
    result.sourceBitsPerSample = inspected.info.bits_per_sample;
    result.sourceValidBitsPerSample = inspected.info.valid_bits_per_sample;
    result.sourceFloatingPoint = inspected.info.floating_point;
    result.formatConverted = !inspected.info.canonical_pcm16;
    result.resampled = expectedSampleRate > 0 && result.sourceSampleRate != expectedSampleRate;
    const int outputSampleRate = expectedSampleRate > 0 ? expectedSampleRate : result.sourceSampleRate;
    try {
        result.sha256 = sha256FileHex(result.sourcePath);
        if (result.sha256.isEmpty()) throw std::runtime_error("failed to hash source WAV");
    } catch (const std::exception& error) {
        result.error = QString::fromUtf8(error.what());
        return result;
    }
    if (result.formatConverted || result.resampled) {
        try {
            const std::uint64_t bytesPerFrame =
                static_cast<std::uint64_t>(inspected.info.channels) * sizeof(std::int16_t);
            const std::uint64_t maximumDataBytes = std::min<std::uint64_t>(
                std::numeric_limits<std::uint32_t>::max() - 36ULL,
                jam2::wav::kDefaultMaxFileBytes - 44ULL);
            const std::uint64_t maximumOutputFrames = maximumDataBytes / bytesPerFrame;
            const long double exactOutputFrames =
                static_cast<long double>(inspected.info.frames) * outputSampleRate /
                inspected.info.sample_rate;
            if (!std::isfinite(exactOutputFrames) ||
                exactOutputFrames > static_cast<long double>(maximumOutputFrames) + 0.499L) {
                throw std::length_error("converted WAV exceeds the managed file-size limit");
            }
            const std::uint64_t expectedOutputFrames = std::max<std::uint64_t>(
                1ULL, static_cast<std::uint64_t>(std::llround(exactOutputFrames)));
            std::vector<std::int16_t> converted;
            if (result.formatConverted) {
                constexpr std::uint64_t maxWorkingBytes = 512ULL * 1024ULL * 1024ULL;
                const std::uint64_t inputSamples = inspected.info.frames * inspected.info.channels;
                const std::uint64_t outputSamples = expectedOutputFrames * inspected.info.channels;
                const std::uint64_t workingBytes = inputSamples * sizeof(double) +
                    outputSamples * (sizeof(std::int16_t) + (result.resampled ? sizeof(double) : 0U));
                if (workingBytes > maxWorkingBytes) {
                    throw std::length_error("WAV conversion exceeds the 512 MiB worker-memory limit");
                }
                auto samples = readImportSamples(result.sourcePath, inspected.info, result.nonFiniteSamples);
                if (result.resampled) {
                    samples = jam2::gui::resample_f64_interleaved(samples,
                        inspected.info.channels, result.sourceSampleRate, outputSampleRate);
                }
                converted = quantizeImportSamples(samples,
                    inspected.info.floating_point || inspected.info.valid_bits_per_sample > 16U || result.resampled,
                    result.sha256, result.clippedSamples);
            } else {
                const auto sourceSamples = readPcm16Samples(result.sourcePath, inspected.info);
                converted = jam2::gui::resample_pcm16_interleaved(sourceSamples,
                    inspected.info.channels, result.sourceSampleRate, outputSampleRate);
            }
            if (converted.size() != expectedOutputFrames * inspected.info.channels) {
                throw std::runtime_error("WAV conversion produced an unexpected frame count");
            }

            const std::uint64_t dataBytes64 =
                static_cast<std::uint64_t>(converted.size()) * sizeof(std::int16_t);
            if (dataBytes64 > std::numeric_limits<std::uint32_t>::max() - 36ULL ||
                dataBytes64 + 44ULL > jam2::wav::kDefaultMaxFileBytes) {
                throw std::length_error("resampled WAV exceeds the managed file-size limit");
            }
            const std::uint32_t dataBytes = static_cast<std::uint32_t>(dataBytes64);
            const QByteArray header = pcm16WavHeader(
                inspected.info.channels,
                static_cast<std::uint32_t>(outputSampleRate),
                dataBytes);
            const QByteArray audioBytes = pcm16Bytes(converted);
            QCryptographicHash hash(QCryptographicHash::Sha256);
            hash.addData(header);
            hash.addData(audioBytes);
            result.sha256 = QString::fromLatin1(hash.result().toHex());
            result.stagedPath = QDir(trimmedStagingFolder).absoluteFilePath(
                assetFolder + QLatin1Char('/') + result.sha256 + QStringLiteral(".wav"));
            if (samePath(result.sourcePath, result.stagedPath) ||
                (QFileInfo::exists(result.stagedPath) &&
                 samePath(QFileInfo(result.sourcePath).canonicalFilePath(),
                          QFileInfo(result.stagedPath).canonicalFilePath()))) {
                throw std::runtime_error("conversion destination would replace the original WAV");
            }
            if (!QDir().mkpath(QFileInfo(result.stagedPath).absolutePath())) {
                throw std::runtime_error("could not create the WAV staging folder");
            }
            if (!QFileInfo::exists(result.stagedPath) ||
                sha256FileHex(result.stagedPath) != result.sha256) {
                QSaveFile destination(result.stagedPath);
                if (!destination.open(QIODevice::WriteOnly) ||
                    destination.write(header) != header.size() ||
                    destination.write(audioBytes) != audioBytes.size() ||
                    !destination.commit()) {
                    throw std::runtime_error("could not atomically write the resampled WAV");
                }
                result.stagedFileCreated = true;
            }

            result.metadata.audioFormat = 1;
            result.metadata.sampleRate = outputSampleRate;
            result.metadata.channels = static_cast<int>(inspected.info.channels);
            result.metadata.bitsPerSample = 16;
            result.metadata.dataBytes = static_cast<qint64>(dataBytes);
            result.metadata.frames = static_cast<qint64>(
                converted.size() / inspected.info.channels);
            result.metadata.durationMs = static_cast<int>(
                std::min<std::uint64_t>(
                    static_cast<std::uint64_t>(result.metadata.frames) * 1000ULL /
                        static_cast<std::uint64_t>(outputSampleRate),
                    std::numeric_limits<int>::max()));
            result.metadata.sha256 = result.sha256;
            return result;
        } catch (const std::exception& error) {
            result.stagedPath.clear();
            result.sha256.clear();
            result.error = QStringLiteral("could not convert WAV from %1 Hz to %2 Hz: %3")
                .arg(result.sourceSampleRate)
                .arg(outputSampleRate)
                .arg(QString::fromUtf8(error.what()));
            return result;
        }
    }
    result.metadata.audioFormat = 1;
    result.metadata.sampleRate = result.sourceSampleRate;
    result.metadata.channels = inspected.info.channels;
    result.metadata.bitsPerSample = 16;
    result.metadata.dataBytes = static_cast<qint64>(inspected.info.data_bytes);
    result.metadata.frames = result.sourceFrames;
    result.metadata.durationMs = static_cast<int>(std::min<std::uint64_t>(
        inspected.info.frames * 1000ULL / inspected.info.sample_rate, std::numeric_limits<int>::max()));
    result.metadata.sha256 = result.sha256;
    const QString managedFolder = QDir(trimmedStagingFolder).absoluteFilePath(assetFolder);
    if (assetFolder == QStringLiteral("recorded") &&
        samePath(sourceInfo.absolutePath(), managedFolder)) {
        result.stagedPath = result.sourcePath;
        return result;
    }
    result.stagedPath = QDir(trimmedStagingFolder).absoluteFilePath(
        assetFolder + QLatin1Char('/') + result.sha256 + QStringLiteral(".wav"));
    if (!QDir().mkpath(QFileInfo(result.stagedPath).absolutePath())) {
        result.error = QStringLiteral("could not create the WAV staging folder");
        return result;
    }
    if (QFileInfo::exists(result.stagedPath) &&
        sha256FileHex(result.stagedPath) == result.sha256) {
        return result;
    }
    QFile source(result.sourcePath);
    QSaveFile destination(result.stagedPath);
    if (!source.open(QIODevice::ReadOnly) || !destination.open(QIODevice::WriteOnly)) {
        result.error = QStringLiteral("could not open the WAV for atomic staging");
        return result;
    }
    constexpr qint64 kCopyBlockBytes = 1024 * 1024;
    while (!source.atEnd()) {
        const QByteArray block = source.read(kCopyBlockBytes);
        if (block.isEmpty() && source.error() != QFileDevice::NoError) {
            result.error = QStringLiteral("failed while reading the WAV for staging");
            return result;
        }
        if (destination.write(block) != block.size()) {
            result.error = QStringLiteral("failed while writing the staged WAV");
            return result;
        }
    }
    if (!destination.commit()) {
        result.error = QStringLiteral("could not atomically commit the staged WAV");
        return result;
    }
    result.stagedFileCreated = true;
    if (sha256FileHex(result.stagedPath) != result.sha256) {
        result.error = QStringLiteral(
            "source WAV changed while it was being staged");
    }
    return result;
}

bool isDefaultEmptyTrackName(const QString& name)
{
    const QString trimmed = name.trimmed();
    if (trimmed == QStringLiteral("Empty Track") || trimmed == QStringLiteral("Empty Lane")) {
        return true;
    }
    const QString prefix = QStringLiteral("Empty Track ");
    if (!trimmed.startsWith(prefix)) {
        return false;
    }
    bool ok = false;
    const int number = trimmed.mid(prefix.size()).toInt(&ok);
    return ok && number > 0;
}

SharedTrackContributionResult applySharedTrackContribution(LooperProject& project,
    const SharedTrackContribution& contribution, const QString& assetPath,
    bool targetReserved, bool matchingAssetAvailable)
{
    using Result = SharedTrackContributionResult;
    if (contribution.bankIndex < 0 || contribution.bankIndex >= project.banks().size() ||
        contribution.targetLaneId.isEmpty() || contribution.assetHash.isEmpty() || assetPath.isEmpty()) return Result::Rejected;
    auto& lanes = project.banks()[contribution.bankIndex].lanes;
    const int match = matchingSharedTrackItem(lanes, contribution.targetLaneId, contribution.assetHash, contribution.item);
    if (match >= 0) {
        auto& lane = lanes[match];
        bool changed = false;
        if (!matchingAssetAvailable) {
            lane.assetPath = assetPath; lane.sampleRate = contribution.sampleRate;
            lane.sampleRateCompatible = true; lane.sourceFrames = contribution.sourceFrames;
            changed = true;
        }
        if (lane.referenceKind.isEmpty() && !contribution.reference.kind.isEmpty()) {
            contribution.reference.applyTo(lane);
            if (lane.id == contribution.targetLaneId && lane.itemKind == contribution.item.kind)
                contribution.item.applyTo(lane);
            changed = true;
        }
        if (lane.localOnly) { lane.localOnly = false; changed = true; }
        return changed ? Result::Changed : Result::Unchanged;
    }
    int target = -1;
    for (int i = 0; i < lanes.size(); ++i) {
        if (lanes[i].id == contribution.targetLaneId) target = i;
        if (lanes[i].id == contribution.contributionId && lanes[i].assetHash == contribution.assetHash) return Result::Unchanged;
    }
    const bool fill = target >= 0 && !targetReserved && lanes[target].assetHash.isEmpty() && lanes[target].assetPath.isEmpty();
    LooperLane lane = fill ? lanes[target] : LooperLane{};
    if (!fill) lane.id = target < 0 ? contribution.targetLaneId : contribution.contributionId;
    lane.assetPath = assetPath; lane.assetHash = contribution.assetHash; lane.sampleRate = contribution.sampleRate;
    lane.sampleRateCompatible = true; lane.sourceFrames = contribution.sourceFrames; lane.localOnly = false;
    lane.originKind = QStringLiteral("peer");
    contribution.reference.applyTo(lane); contribution.item.applyTo(lane);
    if (!fill || lane.name.trimmed().isEmpty() || isDefaultEmptyTrackName(lane.name))
        lane.name = contribution.name.trimmed().isEmpty() ? QStringLiteral("Peer track") : contribution.name;
    lane.startFrame = contribution.startFrame; lane.stopFrame = contribution.stopFrame;
    lane.loopStartFrame = contribution.loopStartFrame; lane.loopEndFrame = contribution.loopEndFrame;
    lane.loopEnabled = contribution.loopEnabled;
    if (fill) { lanes[target] = std::move(lane); return Result::Changed; }
    return project.appendLane(contribution.bankIndex, std::move(lane)) ? Result::Changed : Result::Rejected;
}

int matchingSharedTrackItem(const QVector<LooperLane>& lanes, const QString& targetId,
    const QString& hash, const TrackItemMetadata& item)
{
    if (hash.isEmpty()) return -1;
    for (int i = 0; i < lanes.size(); ++i)
        if (lanes[i].id == targetId && lanes[i].assetHash == hash) return i;
    if (item.kind != TrackItemKind::Track) return -1;
    // A peer can re-offer the former main WAV while the newer take is downloading.
    // Its bytes already belong to this track's retained performance, not a new lane.
    for (int i = 0; i < lanes.size(); ++i) {
        const auto& lane = lanes[i];
        if (lane.itemKind == TrackItemKind::Take && lane.trackId == targetId && lane.assetHash == hash &&
            (item.takeNumber == 0 || lane.takeNumber == item.takeNumber)) return i;
    }
    if (item.takeNumber == 0)
        for (int i = 0; i < lanes.size(); ++i)
            if (lanes[i].itemKind == TrackItemKind::Track && lanes[i].assetHash == hash) return i;
    return -1;
}

int mergeSynchronizedLooperLanes(
    QJsonObject& song,
    const LooperProject& localProject)
{
    LooperProject received;
    const QJsonObject receivedLooper = song.value(QStringLiteral("looper")).toObject();
    if (receivedLooper.isEmpty() || !received.loadJson(receivedLooper)) return 0;

    int preserved = 0;
    for (int bankIndex = 0;
         bankIndex < localProject.banks().size() && bankIndex < received.banks().size();
         ++bankIndex) {
        auto& remoteLanes = received.banks()[bankIndex].lanes;
        const QVector<LooperLane>& localLanes = localProject.banks().at(bankIndex).lanes;
        for (LooperLane& remote : remoteLanes) {
            auto match = std::find_if(
                localLanes.cbegin(), localLanes.cend(),
                [&remote](const LooperLane& local) {
                    if (!remote.assetHash.isEmpty() &&
                        local.assetHash == remote.assetHash) {
                        return true;
                    }
                    if (remote.id.isEmpty() || local.id != remote.id) return false;
                    if (!local.localOnly && remote.assetHash.isEmpty() &&
                        remote.assetPath.trimmed().isEmpty()) {
                        return true;
                    }
                    return local.assetHash == remote.assetHash ||
                        (local.assetHash.isEmpty() && local.assetPath.trimmed().isEmpty());
                });
            if (match != localLanes.cend()) {
                const double gainDb = match->gainDb;
                const bool muted = match->muted;
                const bool solo = match->solo;
                const bool localOnly = match->localOnly;
                const QString localPath = match->assetPath;
                remote.gainDb = gainDb;
                remote.muted = muted;
                remote.solo = solo;
                remote.localOnly = localOnly;
                // This is local provenance, deliberately absent from shared JSON.
                // Retaining it also keeps recording edit history comparable after sync.
                remote.originKind = match->originKind;
                if (!localPath.trimmed().isEmpty() && !remote.assetHash.isEmpty()) {
                    remote.assetPath = localPath;
                }
            }
        }

        for (const LooperLane& local : localLanes) {
            const bool alreadyPresent = std::any_of(
                remoteLanes.cbegin(), remoteLanes.cend(),
                [&local](const LooperLane& remote) {
                    if (!local.assetHash.isEmpty() &&
                        remote.assetHash == local.assetHash) {
                        return true;
                    }
                    if (local.id.isEmpty() || remote.id != local.id) return false;
                    if (!local.localOnly && remote.assetHash.isEmpty() &&
                        remote.assetPath.trimmed().isEmpty()) {
                        return true;
                    }
                    return remote.assetHash == local.assetHash ||
                        (local.assetHash.isEmpty() && local.assetPath.trimmed().isEmpty());
                });
            if (alreadyPresent) continue;

            const bool conflictingSameLaneId = std::any_of(
                remoteLanes.cbegin(), remoteLanes.cend(),
                [&local](const LooperLane& remote) {
                    return !local.id.isEmpty() && remote.id == local.id;
                });
            // An incoming authoritative arrangement may deliberately omit a
            // managed reference. Re-adding every omitted reference here makes
            // deletions bounce back from another peer indefinitely.
            if (!conflictingSameLaneId) {
                continue;
            }

            LooperLane preservedLane = local;
            if (conflictingSameLaneId) preservedLane.id.clear();
            if (received.appendLane(bankIndex, std::move(preservedLane))) ++preserved;
        }
    }
    song.insert(QStringLiteral("looper"), received.toJson());
    return preserved;
}

int mergeLocalOnlyLooperLanes(
    QJsonObject& song,
    const LooperProject& localProject)
{
    LooperProject received;
    const QJsonObject receivedLooper = song.value(QStringLiteral("looper")).toObject();
    if (receivedLooper.isEmpty() || !received.loadJson(receivedLooper)) return 0;
    int preserved = 0;
    for (int bankIndex = 0;
         bankIndex < localProject.banks().size() && bankIndex < received.banks().size();
        ++bankIndex) {
        for (const LooperLane& local : localProject.banks().at(bankIndex).lanes) {
            if (local.assetPath.trimmed().isEmpty() ||
                isManagedPracticeReference(local) ||
                !local.localOnly) {
                continue;
            }
            const bool alreadyPresent = std::any_of(
                received.banks().at(bankIndex).lanes.cbegin(),
                received.banks().at(bankIndex).lanes.cend(),
                [&local](const LooperLane& candidate) {
                    if (!local.assetHash.isEmpty()) {
                        return candidate.assetHash == local.assetHash;
                    }
                    return candidate.assetHash.isEmpty() &&
                        !candidate.assetPath.trimmed().isEmpty() &&
                        samePath(candidate.assetPath, local.assetPath);
                });
            if (alreadyPresent) continue;
            LooperLane preservedLane = local;
            const bool idCollision = std::any_of(
                received.banks().at(bankIndex).lanes.cbegin(),
                received.banks().at(bankIndex).lanes.cend(),
                [&preservedLane](const LooperLane& candidate) {
                    return !preservedLane.id.isEmpty() && candidate.id == preservedLane.id;
                });
            if (idCollision) preservedLane.id.clear();
            if (received.appendLane(bankIndex, std::move(preservedLane))) ++preserved;
        }
    }
    if (preserved > 0) song.insert(QStringLiteral("looper"), received.toJson());
    return preserved;
}

bool reconcileSynchronizedSongStructure(
    QJsonObject& localSong,
    const QJsonObject& incomingSong)
{
    const QJsonArray incomingSections = incomingSong.value("sections").toArray();
    const QJsonArray incomingBanks = incomingSong.value("looper").toObject()
        .value("banks").toArray();
    if (incomingSections.isEmpty() || incomingSections.size() != incomingBanks.size()) {
        return false;
    }
    const QJsonArray localSections = localSong.value("sections").toArray();
    QJsonObject looper = localSong.value("looper").toObject();
    const QJsonArray localBanks = looper.value("banks").toArray();
    QJsonArray sections;
    QJsonArray banks;
    QStringList sectionIds;
    QStringList bankIds;
    for (int index = 0; index < incomingSections.size(); ++index) {
        const QJsonObject incomingSection = incomingSections.at(index).toObject();
        const QJsonObject incomingBank = incomingBanks.at(index).toObject();
        const QString sectionId = incomingSection.value("id").toString();
        const QString bankId = incomingBank.value("id").toString();
        if (sectionId.isEmpty() || bankId.isEmpty() ||
            sectionIds.contains(sectionId) || bankIds.contains(bankId)) return false;
        sectionIds.append(sectionId);
        bankIds.append(bankId);
        QJsonObject section;
        for (const QJsonValue& value : localSections) {
            if (value.toObject().value("id").toString() == sectionId) {
                section = value.toObject();
                break;
            }
        }
        for (const QString& field : {QStringLiteral("id"), QStringLiteral("label"),
                 QStringLiteral("name"), QStringLiteral("beats")}) {
            section.insert(field, incomingSection.value(field));
        }
        sections.append(section);
        QJsonObject bank = incomingBank;
        bank.insert("lanes", QJsonArray{});
        for (const QJsonValue& value : localBanks) {
            if (value.toObject().value("id").toString() == bankId) {
                bank.insert("lanes", value.toObject().value("lanes"));
                break;
            }
        }
        banks.append(bank);
    }
    looper.insert("banks", banks);
    looper.insert("active_bank", qBound(0, looper.value("active_bank").toInt(),
        static_cast<int>(banks.size()) - 1));
    QJsonObject arrangement = looper.value("arrangement").toObject();
    QJsonArray steps;
    for (const QJsonValue& value : arrangement.value("steps").toArray()) {
        const int bank = value.toObject().value("bank").toInt(-1);
        if (bank >= 0 && bank < banks.size()) steps.append(value);
    }
    arrangement.insert("steps", steps);
    looper.insert("arrangement", arrangement);
    localSong.insert("sections", sections);
    localSong.insert("looper", looper);
    return true;
}

bool reconcilePendingRecordedItems(QJsonObject& song, const LooperProject& local,
                                   const QSet<QString>& pendingIds)
{
    if (pendingIds.isEmpty()) return true;
    LooperProject received;
    if (!received.loadJson(song.value(QStringLiteral("looper")).toObject())) return false;
    auto incoming = received.toJson(true);
    auto banks = incoming.value("banks").toArray();
    const auto expectedBanks = local.toJson(true).value("banks").toArray();
    bool complete = true;
    for (const auto& bankValue : expectedBanks)
    {
        const auto expectedBank = bankValue.toObject();
        for (int bankIndex = 0; bankIndex < banks.size(); ++bankIndex)
        {
            auto bank = banks[bankIndex].toObject();
            if (bank.value("id") != expectedBank.value("id")) continue;
            auto items = bank.value("lanes").toArray();
            const auto expectedItems = expectedBank.value("lanes").toArray();
            for (int expectedIndex = 0; expectedIndex < expectedItems.size(); ++expectedIndex)
            {
                const auto expected = expectedItems[expectedIndex].toObject();
                if (!pendingIds.contains(expected.value("id").toString())) continue;
                int found = -1;
                for (int i = 0; i < items.size(); ++i)
                    if (items[i].toObject().value("id") == expected.value("id")) { found = i; break; }
                bool matches = found >= 0;
                const auto actual = found >= 0 ? items[found].toObject() : QJsonObject{};
                for (const auto* key : {"asset_hash", "item_kind", "track_id", "take_number", "parent_take_number",
                        "source_frames", "start_frame", "stop_frame", "loop_start_frame", "loop_end_frame",
                        "loop_enabled", "fade_in_frames", "fade_out_frames"})
                    matches = matches && actual.value(key) == expected.value(key);
                if (matches) continue;
                complete = false;
                if (found >= 0) items[found] = expected;
                else items.insert(qMin(expectedIndex, static_cast<int>(items.size())), expected);
            }
            bank.insert("lanes", items); banks[bankIndex] = bank;
            break;
        }
    }
    if (!complete)
    {
        incoming.insert("banks", banks);
        song.insert("looper", incoming);
    }
    return complete;
}
