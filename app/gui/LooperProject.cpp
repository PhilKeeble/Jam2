#include "LooperProject.hpp"
#include "meter_map.hpp"
#include "ContentLimits.hpp"
#include "SectionTimeline.hpp"
#include "metronome.hpp"

#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

#include <cmath>
#include <algorithm>
#include <limits>

namespace {
constexpr int kMinBankCount = jam2::application::limits::kMinimumLooperBankCount;
constexpr int kMaxBankCount = jam2::application::limits::kMaximumLooperBankCount;
constexpr int kMaxLanesPerBank = jam2::application::limits::kMaximumLooperLanesPerBank;
constexpr int kMaxIdCharacters = jam2::application::limits::kMaximumLooperIdCharacters;
constexpr int kMaxNameCharacters = jam2::application::limits::kMaximumLooperNameCharacters;
constexpr int kMaxPathCharacters = jam2::application::limits::kMaximumLooperPathCharacters;

bool validAssetHash(const QString& hash);
bool validOriginKind(const QString& kind);

bool validLaneState(const LooperLane& lane)
{
    const bool cropUnset = lane.loopStartFrame == -1 && lane.loopEndFrame == -1;
    const bool cropSet = lane.loopStartFrame >= 0 && lane.loopEndFrame > lane.loopStartFrame;
    return lane.id.size() <= kMaxIdCharacters &&
        lane.trackId.size() <= kMaxIdCharacters &&
        static_cast<int>(lane.itemKind) >= 0 && static_cast<int>(lane.itemKind) <= 3 &&
        (lane.itemKind == TrackItemKind::Track ? lane.trackId.isEmpty() : !lane.trackId.isEmpty()) &&
        lane.takeNumber >= 0 && lane.takeNumber <= 1000000 &&
        lane.parentTakeNumber >= 0 && lane.parentTakeNumber <= 1000000 &&
        lane.fadeInFrames >= 0 && lane.fadeOutFrames >= 0 &&
        lane.fadeInFrames <= jam2::application::limits::kMaximumAssetFrames &&
        lane.fadeOutFrames <= jam2::application::limits::kMaximumAssetFrames &&
        lane.name.size() <= kMaxNameCharacters &&
        lane.assetPath.size() <= kMaxPathCharacters &&
        validAssetHash(lane.assetHash) &&
        lane.referenceKind.size() <= 16 &&
        validAssetHash(lane.referenceSourceSignature) &&
        validOriginKind(lane.originKind) &&
        (lane.sampleRate == 0 ||
         (lane.sampleRate >= jam2::application::limits::kMinimumSampleRate &&
          lane.sampleRate <= jam2::application::limits::kMaximumSampleRate)) &&
        std::isfinite(lane.gainDb) && lane.gainDb >= -120.0 && lane.gainDb <= 24.0 &&
        std::isfinite(lane.referenceBpm) && lane.referenceBpm >= 0.0 && lane.referenceBpm <= 400.0 &&
        lane.sourceFrames >= 0 &&
        lane.sourceFrames <= jam2::application::limits::kMaximumAssetFrames &&
        lane.startFrame >= 0 &&
        lane.startFrame <= jam2::application::limits::kMaximumLooperTimelineFrames &&
        (lane.stopFrame == -1 ||
         (lane.stopFrame > lane.startFrame &&
          lane.stopFrame <= jam2::application::limits::kMaximumLooperTimelineFrames)) &&
        (cropUnset || cropSet) &&
        lane.loopStartFrame <= jam2::application::limits::kMaximumAssetFrames &&
        lane.loopEndFrame <= jam2::application::limits::kMaximumAssetFrames &&
        (lane.sourceFrames <= 0 || cropUnset ||
         (lane.loopStartFrame < lane.sourceFrames &&
          lane.loopEndFrame <= lane.sourceFrames));
}

LooperLane* mutableLane(QVector<LooperBank>& banks, int bankIndex, int laneIndex)
{
    if (bankIndex < 0 || bankIndex >= banks.size() ||
        laneIndex < 0 || laneIndex >= banks.at(bankIndex).lanes.size()) {
        return nullptr;
    }
    return &banks[bankIndex].lanes[laneIndex];
}

QString laneId(const QString& value)
{
    return value.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : value;
}

qint64 jsonFrame(const QJsonObject& object, const char* key, qint64 fallback)
{
    const QJsonValue value = object.value(QString::fromLatin1(key));
    if (value.isString()) {
        bool ok = false;
        const qint64 parsed = value.toString().toLongLong(&ok);
        return ok ? parsed : fallback;
    }
    if (value.isDouble()) {
        const double number = value.toDouble();
        if (std::isfinite(number) && std::floor(number) == number &&
            number >= static_cast<double>(std::numeric_limits<qint64>::min()) &&
            number <= static_cast<double>(std::numeric_limits<qint64>::max())) {
            return static_cast<qint64>(number);
        }
    }
    return fallback;
}

bool validBankId(const QString& id, int index)
{
    return id == QString(QChar('A' + index));
}

bool validAssetHash(const QString& hash)
{
    static const QRegularExpression expression(QStringLiteral("^[0-9a-f]{64}$"));
    return hash.isEmpty() || expression.match(hash).hasMatch();
}

bool validOriginKind(const QString& kind)
{
    return kind.isEmpty() || kind == QStringLiteral("imported") ||
        kind == QStringLiteral("recorded") || kind == QStringLiteral("generated") ||
        kind == QStringLiteral("peer");
}

bool validJsonFrameValue(const QJsonValue& value)
{
    if (value.isUndefined()) {
        return true;
    }
    if (value.isString()) {
        bool ok = false;
        (void)value.toString().toLongLong(&ok);
        return ok;
    }
    if (!value.isDouble()) {
        return false;
    }
    const double number = value.toDouble();
    return std::isfinite(number) && std::floor(number) == number &&
        number >= static_cast<double>(std::numeric_limits<qint64>::min()) &&
        number <= static_cast<double>(std::numeric_limits<qint64>::max());
}

std::uint64_t jsonMask(const QJsonObject& object, const char* key, std::uint64_t fallback)
{
    const QJsonValue value = object.value(QString::fromLatin1(key));
    if (!value.isString()) return fallback;
    bool ok = false;
    const qulonglong parsed = value.toString().toULongLong(&ok);
    return ok ? static_cast<std::uint64_t>(parsed) : fallback;
}

jam2::metronome::PatternSnapshot bankPattern(const LooperBankTiming& timing)
{
    jam2::metronome::PatternSnapshot pattern;
    pattern.bpm = timing.bpm;
    pattern.beats_per_bar = timing.beatsPerBar;
    pattern.beat_unit = timing.beatUnit;
    pattern.tempo_pulse_units = timing.tempoPulseUnits;
    pattern.division = timing.division;
    pattern.play_mask_low = timing.playMaskLow;
    pattern.play_mask_high = timing.playMaskHigh;
    pattern.accent_mask_low = timing.accentMaskLow;
    pattern.accent_mask_high = timing.accentMaskHigh;
    return jam2::metronome::sanitize(pattern);
}

LooperBankTiming sanitizedTiming(LooperBankTiming timing, bool allowInheritance)
{
    const auto pattern = bankPattern(timing);
    timing.bpm = pattern.bpm;
    timing.beatsPerBar = pattern.beats_per_bar;
    timing.beatUnit = pattern.beat_unit;
    timing.tempoPulseUnits = pattern.tempo_pulse_units;
    timing.division = pattern.division;
    timing.playMaskLow = pattern.play_mask_low;
    timing.playMaskHigh = pattern.play_mask_high;
    timing.accentMaskLow = pattern.accent_mask_low;
    timing.accentMaskHigh = pattern.accent_mask_high;
    timing.inheritsBankA = allowInheritance && timing.inheritsBankA;
    return timing;
}
}

qint64 jam2::gui::looperLaneTimelineEnd(
    const LooperLane& lane,
    qint64 resolvedSourceFrames,
    int timelineSampleRate) noexcept
{
    constexpr qint64 maximum =
        jam2::application::limits::kMaximumLooperTimelineFrames;
    const qint64 start = qBound<qint64>(0, lane.startFrame, maximum);
    if (lane.stopFrame > start) {
        return qBound<qint64>(start, lane.stopFrame, maximum);
    }
    if (resolvedSourceFrames <= 0 || timelineSampleRate <= 0) {
        return start;
    }
    resolvedSourceFrames = qMin(
        resolvedSourceFrames,
        jam2::application::limits::kMaximumAssetFrames);
    const qint64 sourceStart = lane.loopStartFrame >= 0
        ? qBound<qint64>(0, lane.loopStartFrame, resolvedSourceFrames - 1)
        : 0;
    const qint64 sourceEnd = lane.loopEndFrame > sourceStart
        ? qBound<qint64>(sourceStart + 1, lane.loopEndFrame, resolvedSourceFrames)
        : resolvedSourceFrames;
    long double visibleFrames = static_cast<long double>(sourceEnd - sourceStart);
    if (lane.sampleRate > 0 && lane.sampleRate != timelineSampleRate) {
        visibleFrames = visibleFrames * static_cast<long double>(timelineSampleRate) /
            static_cast<long double>(lane.sampleRate);
    }
    const long double rounded = std::round(visibleFrames);
    const qint64 available = maximum - start;
    const qint64 boundedVisible = !std::isfinite(rounded) ||
            rounded >= static_cast<long double>(available)
        ? available
        : qMax<qint64>(1, static_cast<qint64>(rounded));
    return start + boundedVisible;
}

LooperProject::LooperProject()
{
    for (int index = 0; index < kMinBankCount; ++index) {
        LooperBankTiming timing;
        timing.inheritsBankA = index > 0;
        banks_.append(LooperBank{
            QString(QChar(QLatin1Char('A').unicode() + index)), {}, timing});
    }
}

const QVector<LooperBank>& LooperProject::banks() const { return banks_; }
QVector<LooperBank>& LooperProject::banks() { return banks_; }
bool LooperProject::addBank()
{
    if (banks_.size() >= kMaxBankCount) return false;
    const int index = banks_.size();
    LooperBankTiming timing;
    timing.inheritsBankA = index > 0;
    banks_.append(LooperBank{
        QString(QChar(QLatin1Char('A').unicode() + index)), {}, timing});
    return true;
}
bool LooperProject::removeLastBank()
{
    if (banks_.size() <= kMinBankCount) return false;
    const int removed = banks_.size() - 1;
    for (const ArrangementStep& step : arrangement_.steps) {
        if (step.bankIndex == removed) return false;
    }
    banks_.removeLast();
    setActiveBankIndex(activeBankIndex_);
    return true;
}
int LooperProject::activeBankIndex() const { return activeBankIndex_; }
void LooperProject::setActiveBankIndex(int index) { activeBankIndex_ = qBound(0, index, banks_.size() - 1); }
bool LooperProject::gridLockEnabled() const { return gridLockEnabled_; }
void LooperProject::setGridLockEnabled(bool enabled) { gridLockEnabled_ = enabled; }
bool LooperProject::trackSyncEnabled() const { return trackSyncEnabled_; }
void LooperProject::setTrackSyncEnabled(bool enabled) { trackSyncEnabled_ = enabled; }
LooperBankTiming LooperProject::resolvedTiming(int bankIndex) const
{
    const int bounded = qBound(0, bankIndex, banks_.size() - 1);
    if (bounded > 0 && banks_.at(bounded).timing.inheritsBankA) {
        LooperBankTiming timing = banks_.front().timing;
        timing.inheritsBankA = true;
        return timing;
    }
    return banks_.at(bounded).timing;
}
bool LooperProject::setTiming(int bankIndex, LooperBankTiming timing)
{
    if (bankIndex < 0 || bankIndex >= banks_.size()) return false;
    const auto& map = banks_.at(bankIndex).meterMap;
    return setTimingMap(bankIndex, timing, map ? map->changes() : std::span<const jam2::metronome::MeterChange>{});
}

bool LooperProject::setTimingMap(int bankIndex, LooperBankTiming timing,
    std::span<const jam2::metronome::MeterChange> changes)
{
    using jam2::metronome::MeterMap;
    if (bankIndex < 0 || bankIndex >= banks_.size()) return false;
    timing = sanitizedTiming(timing, bankIndex > 0);
    if ((!changes.empty() && timing.inheritsBankA) || !MeterMap::valid(timing.beatsPerBar, changes))
        return false;
    auto map = changes.empty() ? nullptr : std::make_shared<const MeterMap>(bankPattern(timing), changes);
    auto& bank = banks_[bankIndex];
    bank.timing = timing;
    bank.meterMap = std::move(map);
    hasSerializedTiming_ = true;
    return true;
}
bool looperLaneAudible(const LooperLane& lane, const QVector<LooperLane>& lanes) noexcept
{
    if (lane.itemKind == TrackItemKind::Take) return false;
    if (lane.itemKind != TrackItemKind::Layer || lane.parentTakeNumber == 0) return true;
    for (const auto& root : lanes)
        if (root.itemKind == TrackItemKind::Track && root.id == lane.trackId)
            return qMax(1, root.takeNumber) == lane.parentTakeNumber;
    return false;
}

int LooperProject::sectionPlaybackBeats(int bankIndex, int minimumBeats, int sampleRate) const noexcept
{
    if (bankIndex < 0 || bankIndex >= banks_.size() || sampleRate <= 0) return 0;
    const auto timing = resolvedTiming(bankIndex);
    qint64 end = 0;
    for (const auto& lane : banks_.at(bankIndex).lanes)
        if (looperLaneAudible(lane, banks_.at(bankIndex).lanes))
            end = qMax(end, jam2::gui::looperLaneTimelineEnd(lane, lane.sourceFrames, sampleRate));
    if (const auto& map = banks_.at(bankIndex).meterMap)
        return qMax(minimumBeats, map->beatsForEnd(end, sampleRate));
    return qMax(qMax(1, minimumBeats), jam2::gui::sectionBeatCountForTimelineEnd(
        end, sampleRate, timing.bpm, timing.tempoPulseUnits, timing.beatsPerBar));
}

qint64 LooperProject::sectionPlaybackFrames(int bankIndex, int minimumBeats, int sampleRate) const noexcept
{
    const int beats = sectionPlaybackBeats(bankIndex, minimumBeats, sampleRate);
    if (beats <= 0) return 0;
    if (const auto& map = banks_.at(bankIndex).meterMap)
        return map->frameAtBeat(beats, sampleRate);
    const auto timing = resolvedTiming(bankIndex);
    const long double frames = static_cast<long double>(beats) * 60.0L * sampleRate /
        (timing.bpm * timing.tempoPulseUnits);
    return frames >= static_cast<long double>((std::numeric_limits<qint64>::max)())
        ? (std::numeric_limits<qint64>::max)() : qMax<qint64>(1, static_cast<qint64>(std::llround(frames)));
}

void LooperProject::trimTiming(int bankIndex, int sectionBeats)
{
    if (bankIndex < 0 || bankIndex >= banks_.size() || sectionBeats <= 0) return;
    const auto& bank = banks_.at(bankIndex);
    if (!bank.meterMap) return;
    auto changes = bank.meterMap->changes();
    if (bank.meterMap->beatAtBar(changes.back().bar) < sectionBeats) return;
    while (!changes.empty() && bank.meterMap->beatAtBar(changes.back().bar) >= sectionBeats)
        changes = changes.first(changes.size() - 1);
    setTimingMap(bankIndex, bank.timing, changes);
}

bool LooperProject::hasSerializedTiming() const { return hasSerializedTiming_; }
const ArrangementDefinition& LooperProject::arrangement() const { return arrangement_; }
bool LooperProject::setArrangement(ArrangementDefinition arrangement)
{
    if (arrangement.steps.size() > 64) return false;
    for (const ArrangementStep& step : arrangement.steps) {
        if (step.bankIndex < 0 || step.bankIndex >= banks_.size() ||
            step.repeats < 1 || step.repeats > 64) return false;
    }
    arrangement_ = std::move(arrangement);
    return true;
}
void LooperProject::setArrangementEnabled(bool enabled)
{
    arrangement_.enabled = enabled;
}
void LooperProject::ensureInitialEmptyLanes()
{
    for (int bankIndex = 0; bankIndex < banks_.size(); ++bankIndex) {
        if (!banks_.at(bankIndex).lanes.isEmpty()) continue;
        LooperLane placeholder;
        // This is one stable visible slot, not independently-created content.
        placeholder.id = QStringLiteral("initial-empty-%1").arg(bankIndex);
        (void)appendLane(bankIndex, std::move(placeholder));
    }
}
bool LooperProject::appendLane(int bankIndex, LooperLane lane)
{
    if (bankIndex < 0 || bankIndex >= banks_.size() ||
        banks_[bankIndex].lanes.size() >= kMaxLanesPerBank ||
        !validLaneState(lane)) {
        return false;
    }
    if (!lane.id.isEmpty()) {
        for (const LooperLane& existing : banks_.at(bankIndex).lanes) {
            if (existing.id == lane.id) return false;
        }
    }
    lane.id = laneId(lane.id);
    if (lane.name.trimmed().isEmpty()) {
        if (lane.assetPath.trimmed().isEmpty()) {
            int number = 1;
            while (true) {
                const QString candidate = QStringLiteral("Empty Track %1").arg(number);
                bool used = false;
                for (const LooperLane& existing : banks_[bankIndex].lanes) {
                    if (existing.name.compare(candidate, Qt::CaseInsensitive) == 0) {
                        used = true;
                        break;
                    }
                }
                if (!used) {
                    lane.name = candidate;
                    break;
                }
                ++number;
            }
        } else {
            lane.name = lane.assetPath.section(QLatin1Char('/'), -1)
                .section(QLatin1Char('\\'), -1).trimmed();
            if (lane.name.isEmpty()) lane.name = QStringLiteral("Track");
            lane.name = lane.name.left(kMaxNameCharacters);
        }
    }
    if (!validLaneState(lane)) return false;
    banks_[bankIndex].lanes.append(std::move(lane));
    return true;
}

bool LooperProject::replaceLane(
    int bankIndex,
    int laneIndex,
    LooperLane lane)
{
    LooperLane* current = mutableLane(banks_, bankIndex, laneIndex);
    if (!current) return false;
    lane.id = current->id;
    if (!validLaneState(lane)) return false;
    *current = std::move(lane);
    return true;
}

bool LooperProject::removeLane(int bankIndex, int laneIndex)
{
    if (bankIndex < 0 || bankIndex >= banks_.size() || laneIndex < 0 || laneIndex >= banks_[bankIndex].lanes.size()) {
        return false;
    }
    const auto lane=banks_[bankIndex].lanes[laneIndex];
    banks_[bankIndex].lanes.removeAt(laneIndex);
    if(lane.itemKind==TrackItemKind::Track){auto& lanes=banks_[bankIndex].lanes;
        lanes.erase(std::remove_if(lanes.begin(),lanes.end(),[&](const auto& child){return child.trackId==lane.id;}),lanes.end());}
    return true;
}

bool LooperProject::moveLane(int bankIndex, int from, int to)
{
    if (bankIndex < 0 || bankIndex >= banks_.size() || from < 0 || to < 0 ||
        from >= banks_[bankIndex].lanes.size() || to >= banks_[bankIndex].lanes.size()) {
        return false;
    }
    banks_[bankIndex].lanes.move(from, to);
    return true;
}

bool LooperProject::renameLane(int bankIndex, int laneIndex, const QString& name)
{
    if (bankIndex < 0 || bankIndex >= banks_.size() || laneIndex < 0 || laneIndex >= banks_[bankIndex].lanes.size()) {
        return false;
    }
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > kMaxNameCharacters) {
        return false;
    }
    banks_[bankIndex].lanes[laneIndex].name = trimmed;
    return true;
}

bool LooperProject::setLaneGainDb(int bankIndex, int laneIndex, double gainDb)
{
    LooperLane* lane = mutableLane(banks_, bankIndex, laneIndex);
    if (!lane || !std::isfinite(gainDb)) return false;
    lane->gainDb = qBound(-60.0, gainDb, 12.0);
    return true;
}

bool LooperProject::setLaneMuted(int bankIndex, int laneIndex, bool muted)
{
    LooperLane* lane = mutableLane(banks_, bankIndex, laneIndex);
    if (!lane) return false;
    lane->muted = muted;
    return true;
}

bool LooperProject::setLaneSolo(int bankIndex, int laneIndex, bool solo)
{
    LooperLane* lane = mutableLane(banks_, bankIndex, laneIndex);
    if (!lane) return false;
    lane->solo = solo;
    return true;
}

bool LooperProject::setLaneRegion(
    int bankIndex,
    int laneIndex,
    const LooperLaneRegion& region)
{
    LooperLane* lane = mutableLane(banks_, bankIndex, laneIndex);
    if (!lane || region.startFrame < 0 ||
        region.startFrame > jam2::application::limits::kMaximumLooperTimelineFrames ||
        (region.stopFrame != -1 &&
         (region.stopFrame <= region.startFrame ||
          region.stopFrame > jam2::application::limits::kMaximumLooperTimelineFrames))) {
        return false;
    }
    const bool cropUnset =
        region.sourceStartFrame == -1 && region.sourceEndFrame == -1;
    const bool cropSet = region.sourceStartFrame >= 0 &&
        region.sourceEndFrame > region.sourceStartFrame &&
        region.sourceEndFrame <= jam2::application::limits::kMaximumAssetFrames;
    if (!cropUnset && !cropSet) return false;
    if (cropSet && lane->sourceFrames > 0 &&
        (region.sourceStartFrame >= lane->sourceFrames ||
         region.sourceEndFrame > lane->sourceFrames)) {
        return false;
    }

    LooperLane updated = *lane;
    updated.startFrame = region.startFrame;
    updated.stopFrame = region.stopFrame;
    updated.loopStartFrame = region.sourceStartFrame;
    updated.loopEndFrame = region.sourceEndFrame;
    updated.loopEnabled = region.loopEnabled;
    if (!validLaneState(updated)) return false;
    *lane = std::move(updated);
    return true;
}

bool LooperProject::clearLaneAsset(
    int bankIndex,
    int laneIndex,
    bool resetTimelineStart)
{
    LooperLane* lane = mutableLane(banks_, bankIndex, laneIndex);
    if (!lane) return false;
    lane->assetPath.clear();
    lane->assetHash.clear();
    lane->sampleRate = 0;
    lane->sourceFrames = 0;
    lane->sampleRateCompatible = true;
    if (resetTimelineStart) lane->startFrame = 0;
    lane->stopFrame = -1;
    lane->loopStartFrame = -1;
    lane->loopEndFrame = -1;
    lane->loopEnabled = false;
    lane->referenceKind.clear();
    lane->referenceSourceSignature.clear();
    lane->referenceBpm = 0.0;
    lane->referenceStale = false;
    lane->localOnly = false;
    lane->originKind.clear();
    return true;
}

LooperLaneTimelineCropResult LooperProject::cropLaneToTimelineEnd(
    int bankIndex,
    int laneIndex,
    qint64 resolvedSourceFrames,
    int timelineSampleRate,
    qint64 timelineEndFrame)
{
    const LooperLane* lane = mutableLane(banks_, bankIndex, laneIndex);
    if (!lane || resolvedSourceFrames < 0 ||
        resolvedSourceFrames > jam2::application::limits::kMaximumAssetFrames ||
        timelineSampleRate < jam2::application::limits::kMinimumSampleRate ||
        timelineSampleRate > jam2::application::limits::kMaximumSampleRate ||
        timelineEndFrame <= 0 ||
        timelineEndFrame > jam2::application::limits::kMaximumLooperTimelineFrames) {
        return {};
    }
    if (jam2::gui::looperLaneTimelineEnd(
            *lane, resolvedSourceFrames, timelineSampleRate) <= timelineEndFrame) {
        return {LooperLaneTimelineCropStatus::Unchanged, {}, {}};
    }

    const jam2::gui::SectionTimelineCrop crop =
        jam2::gui::sectionTimelineCropForEnd(
            lane->startFrame,
            lane->loopStartFrame,
            lane->sampleRate,
            timelineSampleRate,
            timelineEndFrame);
    if (crop.removePlacement) {
        const QString removedPath = lane->assetPath;
        const QString removedHash = lane->assetHash;
        if (!clearLaneAsset(bankIndex, laneIndex, true)) return {};
        return {
            LooperLaneTimelineCropStatus::Cleared,
            removedPath,
            removedHash};
    }

    qint64 sourceStart = crop.sourceStartFrame;
    qint64 sourceEnd = crop.sourceEndFrame;
    if (lane->loopEnabled) {
        sourceStart = lane->loopStartFrame;
        sourceEnd = lane->loopEndFrame;
    } else if (resolvedSourceFrames > 0) {
        sourceStart = qBound<qint64>(0, sourceStart, resolvedSourceFrames - 1);
        sourceEnd = qBound<qint64>(
            sourceStart + 1, sourceEnd, resolvedSourceFrames);
    }
    if (!setLaneRegion(
            bankIndex,
            laneIndex,
            LooperLaneRegion{
                lane->startFrame,
                crop.stopFrame,
                sourceStart,
                sourceEnd,
                lane->loopEnabled})) {
        return {};
    }
    return {LooperLaneTimelineCropStatus::Cropped, {}, {}};
}

QJsonObject LooperProject::toJson(bool syncCompatibleOnly) const
{
    QJsonArray banks;
    for (const LooperBank& bank : banks_) {
        QJsonArray lanes;
        for (const LooperLane& lane : bank.lanes) {
            if (syncCompatibleOnly && !lane.trackId.isEmpty()) {
                const auto root = std::find_if(bank.lanes.cbegin(),bank.lanes.cend(),[&](const auto& value){return value.id==lane.trackId;});
                if(root==bank.lanes.cend() || !root->sampleRateCompatible || (root->localOnly && root->originKind==QStringLiteral("recorded"))) continue;
            }
            if (syncCompatibleOnly &&
                (!lane.sampleRateCompatible ||
                 (lane.localOnly && lane.originKind == QStringLiteral("recorded")))) {
                continue;
            }
            QJsonObject laneObject{{"id", lane.id}, {"asset_hash", lane.assetHash},
                {"item_kind", static_cast<int>(lane.itemKind)}, {"track_id", lane.trackId},
                {"take_number", lane.takeNumber}, {"parent_take_number", lane.parentTakeNumber},
                {"fade_in_frames", QString::number(lane.fadeInFrames)},
                {"fade_out_frames", QString::number(lane.fadeOutFrames)},
                {"name", lane.name}, {"sample_rate", lane.sampleRate},
                {"source_frames", QString::number(lane.sourceFrames)},
                {"start_frame", QString::number(lane.startFrame)}, {"stop_frame", QString::number(lane.stopFrame)},
                {"loop_start_frame", QString::number(lane.loopStartFrame)}, {"loop_end_frame", QString::number(lane.loopEndFrame)},
                {"loop_enabled", lane.loopEnabled},
                {"reference_kind", lane.referenceKind}, {"reference_source_signature", lane.referenceSourceSignature},
                {"reference_bpm", lane.referenceBpm},
                {"reference_stale", lane.referenceStale}};
            if (!syncCompatibleOnly) {
                laneObject.insert(QStringLiteral("asset_path"), lane.assetPath);
                laneObject.insert(QStringLiteral("gain_db"), lane.gainDb);
                laneObject.insert(QStringLiteral("muted"), lane.muted);
                laneObject.insert(QStringLiteral("solo"), lane.solo);
                laneObject.insert(QStringLiteral("local_only"), lane.localOnly);
                laneObject.insert(QStringLiteral("origin_kind"), lane.originKind);
            }
            lanes.append(std::move(laneObject));
        }
        const LooperBankTiming timing = bank.timing;
        QJsonObject clock{
                {"version", bank.meterMap ? 2 : 1},
                {"inherits_bank_a", timing.inheritsBankA},
                {"bpm", timing.bpm},
                {"beats_per_bar", timing.beatsPerBar},
                {"beat_unit", timing.beatUnit},
                {"tempo_pulse_units", timing.tempoPulseUnits},
                {"division", timing.division},
                {"play_mask_low", QString::number(timing.playMaskLow)},
                {"play_mask_high", QString::number(timing.playMaskHigh)},
                {"accent_mask_low", QString::number(timing.accentMaskLow)},
                {"accent_mask_high", QString::number(timing.accentMaskHigh)},
        };
        if (bank.meterMap) {
            QJsonArray changes;
            for (const auto& c : bank.meterMap->changes()) {
                changes.append(QJsonObject{{"bar", c.bar + 1}, {"bpm", c.bpm},
                    {"beats_per_bar", c.beats}, {"beat_unit", c.unit},
                    {"tempo_pulse_units", c.pulse}, {"accents", c.accents}});
            }
            clock.insert("meter_changes", changes);
        }
        banks.append(QJsonObject{{"id", bank.id}, {"lanes", lanes}, {"timing", clock}});
    }
    QJsonArray arrangementSteps;
    for (const ArrangementStep& step : arrangement_.steps) {
        arrangementSteps.append(QJsonObject{
            {QStringLiteral("bank"), step.bankIndex},
            {QStringLiteral("repeats"), step.repeats},
        });
    }
    QJsonObject arrangementObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("loop"), arrangement_.loop},
        {QStringLiteral("steps"), arrangementSteps},
    };
    if (!syncCompatibleOnly) {
        arrangementObject.insert(QStringLiteral("enabled"), arrangement_.enabled);
    }
    return QJsonObject{{"active_bank", activeBankIndex_}, {"grid_lock", gridLockEnabled_},
        {"banks", banks}, {"arrangement", arrangementObject}};
}

bool LooperProject::loadJson(const QJsonObject& object)
{
    const QJsonArray savedBanks = object.value(QStringLiteral("banks")).toArray();
    if (savedBanks.size() < kMinBankCount || savedBanks.size() > kMaxBankCount) return false;
    QVector<LooperBank> loaded;
    bool loadedTiming = true;
    for (int i = 0; i < savedBanks.size(); ++i) {
        const QJsonObject bankObject = savedBanks.at(i).toObject();
        const QString bankId = bankObject.value(QStringLiteral("id")).toString(QString(QChar('A' + i)));
        if (!validBankId(bankId, i)) {
            return false;
        }
        LooperBankTiming bankTiming;
        std::vector<jam2::metronome::MeterChange> changes;
        bankTiming.inheritsBankA = i > 0;
        const QJsonValue timingValue = bankObject.value(QStringLiteral("timing"));
        if (timingValue.isUndefined()) {
            loadedTiming = false;
        } else {
            if (!timingValue.isObject()) return false;
            const QJsonObject timing = timingValue.toObject();
            const int version = timing.value(QStringLiteral("version")).toInt();
            if (version == 2) {
                const auto entries = timing.value("meter_changes").toArray();
                if (entries.isEmpty() || entries.size() >= jam2::metronome::MeterMap::maxBeats ||
                    timing.value("inherits_bank_a").toBool(true)) return false;
                for (const auto& entry : entries) {
                    const auto c = entry.toObject();
                    const int bar = c.value("bar").toInt();
                    if (bar < 2) return false;
                    changes.push_back({bar - 1, c.value("bpm").toInt(),
                        c.value("beats_per_bar").toInt(), c.value("beat_unit").toInt(),
                        c.value("tempo_pulse_units").toInt(), c.value("accents").toInt(-1)});
                }
            } else if (version != 1 || timing.contains("meter_changes")) return false;
            bankTiming.bpm = timing.value(QStringLiteral("bpm")).toInt(120);
            bankTiming.beatsPerBar = timing.value(QStringLiteral("beats_per_bar")).toInt(4);
            bankTiming.beatUnit = timing.value(QStringLiteral("beat_unit")).toInt(4);
            bankTiming.tempoPulseUnits = timing.value(QStringLiteral("tempo_pulse_units")).toInt(1);
            bankTiming.division = timing.value(QStringLiteral("division")).toInt(1);
            bankTiming.playMaskLow = jsonMask(timing, "play_mask_low", 0x0fULL);
            bankTiming.playMaskHigh = jsonMask(timing, "play_mask_high", 0);
            bankTiming.accentMaskLow = jsonMask(timing, "accent_mask_low", 0x01ULL);
            bankTiming.accentMaskHigh = jsonMask(timing, "accent_mask_high", 0);
            bankTiming.inheritsBankA = i > 0 &&
                timing.value(QStringLiteral("inherits_bank_a")).toBool(false);
            bankTiming = sanitizedTiming(std::move(bankTiming), i > 0);
        }
        LooperBank bank{bankId, {}, bankTiming};
        if (!changes.empty()) {
            using jam2::metronome::MeterMap;
            if (!MeterMap::valid(bankTiming.beatsPerBar, changes)) return false;
            bank.meterMap = std::make_shared<const MeterMap>(bankPattern(bankTiming), changes);
        }
        const QJsonArray savedLanes = bankObject.value(QStringLiteral("lanes")).toArray();
        if (savedLanes.size() > kMaxLanesPerBank) {
            return false;
        }
        for (const QJsonValue& value : savedLanes) {
            if (!value.isObject()) {
                return false;
            }
            const QJsonObject laneObject = value.toObject();
            for (const QString& key : {
                    QStringLiteral("id"), QStringLiteral("asset_path"),
                    QStringLiteral("asset_hash"), QStringLiteral("name"),
                    QStringLiteral("reference_kind"), QStringLiteral("reference_source_signature"),
                    QStringLiteral("origin_kind")}) {
                const QJsonValue text = laneObject.value(key);
                if (!text.isUndefined() && !text.isString()) {
                    return false;
                }
            }
            for (const QString& key : {
                    QStringLiteral("source_frames"), QStringLiteral("start_frame"), QStringLiteral("stop_frame"),
                    QStringLiteral("loop_start_frame"), QStringLiteral("loop_end_frame")}) {
                if (!validJsonFrameValue(laneObject.value(key))) {
                    return false;
                }
            }
            for (const QString& key : {
                    QStringLiteral("muted"), QStringLiteral("solo"), QStringLiteral("loop_enabled"),
                    QStringLiteral("reference_stale"), QStringLiteral("local_only")}) {
                const QJsonValue flag = laneObject.value(key);
                if (!flag.isUndefined() && !flag.isBool()) {
                    return false;
                }
            }
            const QJsonValue gain = laneObject.value(QStringLiteral("gain_db"));
            if (!gain.isUndefined() && (!gain.isDouble() || !std::isfinite(gain.toDouble()))) {
                return false;
            }
            const QJsonValue referenceBpm = laneObject.value(QStringLiteral("reference_bpm"));
            if (!referenceBpm.isUndefined() &&
                (!referenceBpm.isDouble() || !std::isfinite(referenceBpm.toDouble()) ||
                 referenceBpm.toDouble() < 0.0 || referenceBpm.toDouble() > 400.0)) {
                return false;
            }
            const QJsonValue sampleRate = laneObject.value(QStringLiteral("sample_rate"));
            if (!sampleRate.isUndefined() &&
                (!sampleRate.isDouble() || sampleRate.toDouble() < 0 ||
                 sampleRate.toDouble() > jam2::application::limits::kMaximumSampleRate ||
                 std::floor(sampleRate.toDouble()) != sampleRate.toDouble())) {
                return false;
            }
            LooperLane lane;
            lane.id = laneId(laneObject.value(QStringLiteral("id")).toString());
            lane.assetPath = laneObject.value(QStringLiteral("asset_path")).toString();
            lane.assetHash = laneObject.value(QStringLiteral("asset_hash")).toString();
            lane.name = laneObject.value(QStringLiteral("name")).toString();
            lane.sampleRate = laneObject.value(QStringLiteral("sample_rate")).toInt();
            lane.sourceFrames = jsonFrame(laneObject, "source_frames", 0);
            lane.startFrame = jsonFrame(laneObject, "start_frame", 0);
            lane.stopFrame = jsonFrame(laneObject, "stop_frame", -1);
            lane.loopStartFrame = jsonFrame(laneObject, "loop_start_frame", -1);
            lane.loopEndFrame = jsonFrame(laneObject, "loop_end_frame", -1);
            lane.gainDb = laneObject.value(QStringLiteral("gain_db")).toDouble();
            lane.muted = laneObject.value(QStringLiteral("muted")).toBool();
            lane.solo = laneObject.value(QStringLiteral("solo")).toBool();
            lane.loopEnabled = laneObject.value(QStringLiteral("loop_enabled")).toBool();
            lane.referenceKind = laneObject.value(QStringLiteral("reference_kind")).toString();
            lane.referenceSourceSignature = laneObject.value(QStringLiteral("reference_source_signature")).toString();
            lane.referenceBpm = laneObject.value(QStringLiteral("reference_bpm")).toDouble();
            lane.referenceStale = laneObject.value(QStringLiteral("reference_stale")).toBool();
            lane.localOnly = laneObject.value(QStringLiteral("local_only")).toBool();
            lane.originKind = laneObject.value(QStringLiteral("origin_kind")).toString();
            const auto kind = laneObject.value("item_kind");
            const auto take = laneObject.value("take_number");
            const auto parentTake = laneObject.value("parent_take_number");
            if ((!kind.isUndefined() && (!kind.isDouble() || kind.toDouble() != kind.toInt() || kind.toInt() < 0 || kind.toInt() > 3)) ||
                (!take.isUndefined() && (!take.isDouble() || take.toDouble() != take.toInt() || take.toInt() < 0 || take.toInt() > 1000000)) ||
                (!parentTake.isUndefined() && (!parentTake.isDouble() || parentTake.toDouble() != parentTake.toInt() || parentTake.toInt() < 0 || parentTake.toInt() > 1000000)) ||
                (!laneObject.value("track_id").isUndefined() && !laneObject.value("track_id").isString()) ||
                !validJsonFrameValue(laneObject.value("fade_in_frames")) ||
                !validJsonFrameValue(laneObject.value("fade_out_frames"))) return false;
            lane.itemKind = static_cast<TrackItemKind>(kind.toInt());
            lane.trackId = laneObject.value("track_id").toString();
            lane.takeNumber = take.toInt();
            lane.parentTakeNumber = parentTake.toInt();
            lane.fadeInFrames = jsonFrame(laneObject, "fade_in_frames", 0);
            lane.fadeOutFrames = jsonFrame(laneObject, "fade_out_frames", 0);
            if (lane.trackId.size() > kMaxIdCharacters ||
                (lane.itemKind == TrackItemKind::Track ? !lane.trackId.isEmpty() : lane.trackId.isEmpty()) ||
                lane.fadeInFrames < 0 || lane.fadeOutFrames < 0 ||
                lane.fadeInFrames > jam2::application::limits::kMaximumAssetFrames ||
                lane.fadeOutFrames > jam2::application::limits::kMaximumAssetFrames) return false;
            if (lane.id.size() > kMaxIdCharacters || lane.name.size() > kMaxNameCharacters ||
                lane.assetPath.size() > kMaxPathCharacters || !validAssetHash(lane.assetHash) ||
                lane.referenceKind.size() > 16 || !validAssetHash(lane.referenceSourceSignature) ||
                !validOriginKind(lane.originKind) ||
                !std::isfinite(lane.gainDb) || lane.gainDb < -120.0 || lane.gainDb > 24.0 ||
                !std::isfinite(lane.referenceBpm) || lane.referenceBpm < 0.0 || lane.referenceBpm > 400.0 ||
                lane.sourceFrames < 0 ||
                lane.sourceFrames > jam2::application::limits::kMaximumAssetFrames ||
                lane.startFrame < 0 ||
                lane.startFrame > jam2::application::limits::kMaximumLooperTimelineFrames ||
                (lane.stopFrame >= 0 && lane.stopFrame < lane.startFrame) ||
                lane.stopFrame > jam2::application::limits::kMaximumLooperTimelineFrames ||
                lane.loopStartFrame > jam2::application::limits::kMaximumAssetFrames ||
                lane.loopEndFrame > jam2::application::limits::kMaximumAssetFrames ||
                (lane.loopStartFrame >= 0 && lane.loopEndFrame >= 0 && lane.loopEndFrame <= lane.loopStartFrame) ||
                (lane.sourceFrames > 0 && lane.loopStartFrame >= lane.sourceFrames) ||
                (lane.sourceFrames > 0 && lane.loopEndFrame > lane.sourceFrames)) {
                return false;
            }
            bank.lanes.append(std::move(lane));
        }
        QSet<QString> itemIds, trackIds;
        for(const auto& lane:bank.lanes){if(itemIds.contains(lane.id))return false;itemIds.insert(lane.id);if(lane.itemKind==TrackItemKind::Track)trackIds.insert(lane.id);}
        for(const auto& lane:bank.lanes)if(lane.itemKind!=TrackItemKind::Track&&!trackIds.contains(lane.trackId))return false;
        loaded.append(std::move(bank));
    }
    ArrangementDefinition arrangement;
    const QJsonValue arrangementValue = object.value(QStringLiteral("arrangement"));
    if (!arrangementValue.isUndefined()) {
        if (!arrangementValue.isObject()) return false;
        const QJsonObject savedArrangement = arrangementValue.toObject();
        const QJsonValue version = savedArrangement.value(QStringLiteral("version"));
        const QJsonValue enabled = savedArrangement.value(QStringLiteral("enabled"));
        const QJsonValue loop = savedArrangement.value(QStringLiteral("loop"));
        const QJsonValue steps = savedArrangement.value(QStringLiteral("steps"));
        if (!version.isDouble() || version.toInt() != 1 ||
            (!enabled.isUndefined() && !enabled.isBool()) ||
            !loop.isBool() || !steps.isArray() || steps.toArray().size() > 64) return false;
        arrangement.enabled = enabled.toBool(false);
        arrangement.loop = loop.toBool(true);
        for (const QJsonValue& stepValue : steps.toArray()) {
            if (!stepValue.isObject()) return false;
            const QJsonObject step = stepValue.toObject();
            const QJsonValue bank = step.value(QStringLiteral("bank"));
            const QJsonValue repeats = step.value(QStringLiteral("repeats"));
            if (!bank.isDouble() || !repeats.isDouble() ||
                bank.toDouble() != std::floor(bank.toDouble()) ||
                repeats.toDouble() != std::floor(repeats.toDouble()) ||
                bank.toInt() < 0 || bank.toInt() >= loaded.size() ||
                repeats.toInt() < 1 || repeats.toInt() > 64) return false;
            arrangement.steps.push_back(ArrangementStep{bank.toInt(), repeats.toInt()});
        }
    }
    banks_ = std::move(loaded);
    hasSerializedTiming_ = loadedTiming;
    arrangement_ = std::move(arrangement);
    setActiveBankIndex(object.value(QStringLiteral("active_bank")).toInt());
    gridLockEnabled_ = object.value(QStringLiteral("grid_lock")).toBool(true);
    return true;
}
