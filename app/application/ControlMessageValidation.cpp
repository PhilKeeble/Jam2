#include "ControlMessageValidation.hpp"
#include "PeerName.hpp"
#include "ContentLimits.hpp"
#include "ControlProtocol.hpp"
#include "GenerationRecipe.hpp"
#include "JamSyncPolicy.hpp"
#include "ListeningToolsController.hpp"
#include "protocol.hpp"

#include <QJsonArray>
#include <QJsonValue>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <cmath>
#include <limits>

namespace {

namespace limits = jam2::application::limits;

bool isSha256Hex(const QString& value)
{
    static const QRegularExpression expression(QStringLiteral("^[0-9a-f]{64}$"));
    return expression.match(value).hasMatch();
}

bool isUuid(const QString& value)
{
    static const QRegularExpression expression(QStringLiteral(
        "^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"));
    return expression.match(value).hasMatch();
}

bool isBoundedInteger(const QJsonValue& value, qint64 minimum, qint64 maximum)
{
    if (!value.isDouble()) {
        return false;
    }
    const double number = value.toDouble();
    return std::isfinite(number) && std::floor(number) == number &&
        number >= static_cast<double>(minimum) && number <= static_cast<double>(maximum);
}

bool isBoundedString(const QJsonValue& value, qsizetype maximum)
{
    return value.isString() && value.toString().size() <= maximum;
}

bool readJsonFrame(const QJsonValue& value, qint64 fallback, qint64& result);

bool isValidTrackOffer(const QJsonObject& track)
{
    const QString targetLaneId = track.value(QStringLiteral("target_lane_id")).toString();
    const QString hash = track.value(QStringLiteral("sha256")).toString().toLower();
    qint64 sourceFrames = 0;
    qint64 startFrame = 0;
    qint64 stopFrame = -1;
    qint64 loopStartFrame = -1;
    qint64 loopEndFrame = -1;
    const auto optionalText = [&](const char* key, qsizetype maximum) {
        return track.value(key).isUndefined() || isBoundedString(track.value(key), maximum);
    };
    const auto bpm = track.value("reference_bpm");
    const auto signature = track.value("reference_source_signature").toString();
    qint64 fadeIn=0,fadeOut=0;
    return optionalText("reference_kind", 16) && optionalText("reference_source_signature", 64) &&
           optionalText("track_id", limits::kMaximumLooperIdCharacters) &&
           (track.value("item_kind").isUndefined() || isBoundedInteger(track.value("item_kind"), 0, 3)) &&
           (track.value("take_number").isUndefined() ||
            isBoundedInteger(track.value("take_number"), 0, 1000000)) &&
           (track.value("parent_take_number").isUndefined() ||
            isBoundedInteger(track.value("parent_take_number"), 0, 1000000)) &&
           (track.value("item_kind").toInt() == 0 ? track.value("track_id").toString().isEmpty()
                                                  : !track.value("track_id").toString().isEmpty()) &&
           readJsonFrame(track.value("fade_in_frames"), 0, fadeIn) && fadeIn >= 0 &&
           fadeIn <= limits::kMaximumAssetFrames &&
           readJsonFrame(track.value("fade_out_frames"), 0, fadeOut) && fadeOut >= 0 &&
           fadeOut <= limits::kMaximumAssetFrames && (signature.isEmpty() || isSha256Hex(signature)) &&
           (bpm.isUndefined() || (bpm.isDouble() && std::isfinite(bpm.toDouble()) && bpm.toDouble() >= 0 &&
                                  bpm.toDouble() <= 400)) &&
           (track.value("reference_stale").isUndefined() || track.value("reference_stale").isBool()) &&
           isUuid(track.value(QStringLiteral("recording_id")).toString()) &&
           isBoundedInteger(track.value(QStringLiteral("bank")), 0, limits::kMaximumLooperBankCount - 1) &&
           !targetLaneId.isEmpty() && targetLaneId.size() <= 80 && isSha256Hex(hash) &&
           isBoundedString(track.value(QStringLiteral("name")), 512) &&
           isBoundedInteger(track.value(QStringLiteral("sample_rate")), limits::kMinimumSampleRate,
                            limits::kMaximumSampleRate) &&
           readJsonFrame(track.value(QStringLiteral("source_frames")), 0, sourceFrames) &&
           readJsonFrame(track.value(QStringLiteral("start_frame")), 0, startFrame) &&
           readJsonFrame(track.value(QStringLiteral("stop_frame")), -1, stopFrame) &&
           readJsonFrame(track.value(QStringLiteral("loop_start_frame")), -1, loopStartFrame) &&
           readJsonFrame(track.value(QStringLiteral("loop_end_frame")), -1, loopEndFrame) &&
           sourceFrames >= 0 && sourceFrames <= limits::kMaximumAssetFrames && startFrame >= 0 &&
           startFrame <= limits::kMaximumLooperTimelineFrames && (stopFrame < 0 || stopFrame >= startFrame) &&
           (stopFrame < 0 || stopFrame <= limits::kMaximumLooperTimelineFrames) &&
           (loopStartFrame < 0 || loopStartFrame <= limits::kMaximumAssetFrames) &&
           (loopEndFrame < 0 || loopEndFrame <= limits::kMaximumAssetFrames) &&
           (loopStartFrame < 0 || loopEndFrame < 0 || loopEndFrame > loopStartFrame) &&
           (sourceFrames <= 0 || loopStartFrame < 0 || loopStartFrame < sourceFrames) &&
           (sourceFrames <= 0 || loopEndFrame < 0 || loopEndFrame <= sourceFrames) &&
           (track.value(QStringLiteral("loop_enabled")).isUndefined() ||
            track.value(QStringLiteral("loop_enabled")).isBool());
}

bool isOptionalBoundedString(const QJsonObject& object, const QString& key, qsizetype maximum)
{
    const QJsonValue value = object.value(key);
    return value.isUndefined() || isBoundedString(value, maximum);
}

bool isOptionalBoolean(const QJsonObject& object, const QString& key)
{
    const QJsonValue value = object.value(key);
    return value.isUndefined() || value.isBool();
}

bool validateTextArray(
    const QJsonObject& object,
    const QString& key,
    int maximumCount,
    QString& reason)
{
    const QJsonValue value = object.value(key);
    if (value.isUndefined()) {
        return true;
    }
    if (!value.isArray() || value.toArray().size() > maximumCount) {
        reason = QStringLiteral("song grid text array is invalid");
        return false;
    }
    for (const QJsonValue& cell : value.toArray()) {
        if (!isBoundedString(cell, limits::kMaximumCellCharacters)) {
            reason = QStringLiteral("song grid cell text is invalid");
            return false;
        }
    }
    return true;
}

bool validateMusicalSteps(const QJsonValue& value, int division)
{
    if (!value.isArray() || value.toArray().size() != division) return false;
    for (const QJsonValue& stepValue : value.toArray()) {
        if (!stepValue.isObject()) return false;
        const QJsonObject step = stepValue.toObject();
        const QString state = step.value(QStringLiteral("state")).toString();
        if ((state != QStringLiteral("rest") && state != QStringLiteral("hold") &&
             state != QStringLiteral("onset")) ||
            !isBoundedString(step.value(QStringLiteral("value")), limits::kMaximumCellCharacters) ||
            !isBoundedInteger(step.value(QStringLiteral("velocity")), 1, 127)) return false;
        const QJsonValue articulation = step.value(QStringLiteral("articulation"));
        if (!articulation.isUndefined() &&
            !isBoundedString(articulation, 96)) return false;
    }
    return true;
}

bool validateBeatGrid(const QJsonObject& grid, QString& reason)
{
    if (!isOptionalBoundedString(grid, QStringLiteral("title"), limits::kMaximumTitleCharacters) ||
        !grid.value(QStringLiteral("sections")).isArray()) {
        reason = QStringLiteral("song grid header is invalid");
        return false;
    }

    const QJsonArray sections = grid.value(QStringLiteral("sections")).toArray();
    if (sections.isEmpty() || sections.size() > limits::kMaximumSongSections) {
        reason = QStringLiteral("song grid section count is invalid");
        return false;
    }
    static const QList<int> allowedDivisions{1, 2, 3, 4, 6, 8};
    const int maximumBeatLanes = limits::kMaximumBeatLanes;
    for (const QJsonValue& sectionValue : sections) {
        if (!sectionValue.isObject()) {
            reason = QStringLiteral("song grid section is not an object");
            return false;
        }
        const QJsonObject section = sectionValue.toObject();
        const QJsonValue beatsValue = section.value(QStringLiteral("beats"));
        const QString generatedKind = section.value(QStringLiteral("generated_kind")).toString();
        const QJsonValue generatedRecipe = section.value(QStringLiteral("generated_recipe"));
        const QJsonValue drumKit = section.value(QStringLiteral("drum_kit"));
        const int beats = beatsValue.isUndefined() ? 8 : beatsValue.toInt(-1);
        if (!isOptionalBoundedString(section, QStringLiteral("label"), limits::kMaximumCellCharacters) ||
            !isOptionalBoundedString(section, QStringLiteral("name"), limits::kMaximumCellCharacters) ||
            !isOptionalBoundedString(section, QStringLiteral("id"), limits::kMaximumCellCharacters) ||
            (!drumKit.isUndefined() &&
             (!drumKit.isString() ||
              (drumKit.toString() != QStringLiteral("acoustic") &&
               drumKit.toString() != QStringLiteral("electronic")))) ||
            !isOptionalBoundedString(section, QStringLiteral("generated_kind"), limits::kMaximumCellCharacters) ||
            (!beatsValue.isUndefined() && !isBoundedInteger(
                beatsValue, limits::kMinimumBeatsPerSection, limits::kMaximumBeatsPerSection)) ||
            (!generatedRecipe.isUndefined() && !generatedRecipe.isObject()) ||
            beats < limits::kMinimumBeatsPerSection ||
            beats > limits::kMaximumBeatsPerSection ||
            !validateTextArray(section, QStringLiteral("chords"), beats, reason) ||
            !validateTextArray(section, QStringLiteral("targets"), beats, reason) ||
            !validateTextArray(section, QStringLiteral("beat_notes"), beats, reason) ||
            !validateTextArray(section, QStringLiteral("lyrics"), beats, reason)) {
            if (reason.isEmpty()) {
                reason = QStringLiteral("song grid section fields are invalid");
            }
            return false;
        }
        if (!generatedKind.isEmpty()) {
            jam2::practice::GenerationRecipe recipe;
            if (!generatedRecipe.isObject() ||
                !jam2::practice::generationRecipeFromJson(generatedRecipe.toObject(), recipe)) {
                reason = QStringLiteral("generated song section does not contain a valid generation recipe");
                return false;
            }
        }

        const QJsonValue patternsValue = section.value(QStringLiteral("beat_patterns"));
        if (!patternsValue.isUndefined() &&
            (!patternsValue.isArray() || patternsValue.toArray().size() > beats)) {
            reason = QStringLiteral("song beat pattern count is invalid");
            return false;
        }
        for (const QJsonValue& patternValue : patternsValue.isArray()
                 ? patternsValue.toArray() : QJsonArray{}) {
            if (!patternValue.isObject()) {
                reason = QStringLiteral("song beat pattern is not an object");
                return false;
            }
            const QJsonObject pattern = patternValue.toObject();
            const QJsonValue divisionValue = pattern.value(QStringLiteral("division"));
            const int division = divisionValue.isUndefined() ? 4 : divisionValue.toInt(-1);
            if ((!divisionValue.isUndefined() && !isBoundedInteger(divisionValue, 1, 8)) ||
                !allowedDivisions.contains(division)) {
                reason = QStringLiteral("song beat division is invalid");
                return false;
            }
            if (!validateTextArray(
                    pattern, QStringLiteral("lanes"), maximumBeatLanes, reason)) {
                return false;
            }
        }
        const QJsonValue musicalValue = section.value(QStringLiteral("musical_patterns"));
        if (!musicalValue.isUndefined() &&
            (!musicalValue.isArray() || musicalValue.toArray().size() > beats)) {
            reason = QStringLiteral("song musical pattern count is invalid");
            return false;
        }
        for (const QJsonValue& patternValue : musicalValue.isArray()
                 ? musicalValue.toArray() : QJsonArray{}) {
            if (!patternValue.isObject()) {
                reason = QStringLiteral("song musical pattern is not an object");
                return false;
            }
            const QJsonObject pattern = patternValue.toObject();
            const int division = pattern.value(QStringLiteral("division")).toInt(-1);
            if (!isBoundedInteger(pattern.value(QStringLiteral("division")), 1, 4) ||
                !QList<int>{1, 2, 4, 3}.contains(division) ||
                !validateMusicalSteps(pattern.value(QStringLiteral("chords")), division) ||
                !validateMusicalSteps(pattern.value(QStringLiteral("melody")), division) ||
                (!pattern.value(QStringLiteral("bass")).isUndefined() &&
                 !validateMusicalSteps(pattern.value(QStringLiteral("bass")), division)) ||
                (!pattern.value(QStringLiteral("support")).isUndefined() &&
                 !validateMusicalSteps(pattern.value(QStringLiteral("support")), division))) {
                reason = QStringLiteral("song musical pattern is invalid");
                return false;
            }
        }
    }
    return true;
}

bool readJsonFrame(const QJsonValue& value, qint64 fallback, qint64& result)
{
    if (value.isUndefined()) {
        result = fallback;
        return true;
    }
    if (value.isString()) {
        bool ok = false;
        result = value.toString().toLongLong(&ok);
        return ok;
    }
    if (!value.isDouble()) {
        return false;
    }
    const double number = value.toDouble();
    constexpr double maximumExactJsonInteger = 9007199254740991.0;
    if (!std::isfinite(number) || std::floor(number) != number ||
        number < -maximumExactJsonInteger || number > maximumExactJsonInteger) {
        return false;
    }
    result = static_cast<qint64>(number);
    return true;
}

bool validateRemoteLooper(const QJsonObject& looper, QString& reason)
{
    const QJsonValue activeBank = looper.value(QStringLiteral("active_bank"));
    if ((!activeBank.isUndefined() &&
         !isBoundedInteger(activeBank, 0, limits::kMaximumLooperBankCount - 1)) ||
        !isOptionalBoolean(looper, QStringLiteral("grid_lock")) ||
        !looper.value(QStringLiteral("banks")).isArray()) {
        reason = QStringLiteral("song looper header is invalid");
        return false;
    }
    const QJsonArray banks = looper.value(QStringLiteral("banks")).toArray();
    if (banks.size() < limits::kMinimumLooperBankCount ||
        banks.size() > limits::kMaximumLooperBankCount ||
        (!activeBank.isUndefined() && activeBank.toInt() >= banks.size())) {
        reason = QStringLiteral("song looper bank count is invalid");
        return false;
    }
    for (int bankIndex = 0; bankIndex < banks.size(); ++bankIndex) {
        const QJsonValue& bankValue = banks[bankIndex];
        if (!bankValue.isObject()) {
            reason = QStringLiteral("song looper bank is not an object");
            return false;
        }
        const QJsonObject bank = bankValue.toObject();
        const QJsonValue bankId = bank.value(QStringLiteral("id"));
        const QJsonValue lanesValue = bank.value(QStringLiteral("lanes"));
        if ((!bankId.isUndefined() &&
             bankId.toString() != QString(QChar(static_cast<ushort>('A' + bankIndex)))) ||
            !lanesValue.isArray() ||
            lanesValue.toArray().size() > limits::kMaximumLooperLanesPerBank) {
            reason = QStringLiteral("song looper bank fields are invalid");
            return false;
        }
        for (const QJsonValue& laneValue : lanesValue.toArray()) {
            if (!laneValue.isObject()) {
                reason = QStringLiteral("song looper lane is not an object");
                return false;
            }
            const QJsonObject lane = laneValue.toObject();
            if (!isOptionalBoundedString(lane, QStringLiteral("id"), limits::kMaximumLooperIdCharacters) ||
                !isOptionalBoundedString(lane, QStringLiteral("asset_path"),
                                         limits::kMaximumLooperPathCharacters) ||
                !isOptionalBoundedString(lane, QStringLiteral("asset_hash"), 64) ||
                !isOptionalBoundedString(lane, QStringLiteral("name"),
                                         limits::kMaximumLooperNameCharacters) ||
                !isOptionalBoundedString(lane, QStringLiteral("track_id"),
                                         limits::kMaximumLooperIdCharacters) ||
                (!lane.value("item_kind").isUndefined() &&
                 !isBoundedInteger(lane.value("item_kind"), 0, 3)) ||
                (!lane.value("take_number").isUndefined() &&
                 !isBoundedInteger(lane.value("take_number"), 0, 1000000)) ||
                (!lane.value("parent_take_number").isUndefined() &&
                 !isBoundedInteger(lane.value("parent_take_number"), 0, 1000000)) ||
                !isOptionalBoundedString(lane, QStringLiteral("reference_kind"), 16) ||
                !isOptionalBoundedString(lane, QStringLiteral("reference_source_signature"), 64) ||
                !isOptionalBoolean(lane, QStringLiteral("muted")) ||
                !isOptionalBoolean(lane, QStringLiteral("solo")) ||
                !isOptionalBoolean(lane, QStringLiteral("reference_stale")) ||
                !isOptionalBoolean(lane, QStringLiteral("loop_enabled"))) {
                reason = QStringLiteral("song looper lane fields are invalid");
                return false;
            }
            const QString hash = lane.value(QStringLiteral("asset_hash")).toString();
            const QString referenceSignature = lane.value(QStringLiteral("reference_source_signature")).toString();
            const QJsonValue sampleRate = lane.value(QStringLiteral("sample_rate"));
            const QJsonValue gain = lane.value(QStringLiteral("gain_db"));
            const QJsonValue referenceBpm = lane.value(QStringLiteral("reference_bpm"));
            qint64 startFrame = 0;
            qint64 sourceFrames = 0;
            qint64 stopFrame = -1;
            qint64 loopStartFrame = -1;
            qint64 loopEndFrame = -1;
            qint64 fadeInFrame=0,fadeOutFrame=0;
            if ((!hash.isEmpty() && !isSha256Hex(hash)) ||
                (!referenceSignature.isEmpty() && !isSha256Hex(referenceSignature)) ||
                (!sampleRate.isUndefined() &&
                 !isBoundedInteger(sampleRate, 0, limits::kMaximumSampleRate)) ||
                (!hash.isEmpty() && !isBoundedInteger(
                    sampleRate, limits::kMinimumSampleRate, limits::kMaximumSampleRate)) ||
                (!gain.isUndefined() &&
                 (!gain.isDouble() || !std::isfinite(gain.toDouble()) ||
                  gain.toDouble() < -120.0 || gain.toDouble() > 24.0)) ||
                (!referenceBpm.isUndefined() &&
                 (!referenceBpm.isDouble() || !std::isfinite(referenceBpm.toDouble()) ||
                  referenceBpm.toDouble() < 0.0 || referenceBpm.toDouble() > 400.0)) ||
                !readJsonFrame(lane.value("fade_in_frames"),0,fadeInFrame) || fadeInFrame<0 || fadeInFrame>limits::kMaximumAssetFrames ||
                !readJsonFrame(lane.value("fade_out_frames"),0,fadeOutFrame) || fadeOutFrame<0 || fadeOutFrame>limits::kMaximumAssetFrames ||
                !readJsonFrame(lane.value(QStringLiteral("source_frames")), 0, sourceFrames) ||
                !readJsonFrame(lane.value(QStringLiteral("start_frame")), 0, startFrame) ||
                !readJsonFrame(lane.value(QStringLiteral("stop_frame")), -1, stopFrame) ||
                !readJsonFrame(lane.value(QStringLiteral("loop_start_frame")), -1, loopStartFrame) ||
                !readJsonFrame(lane.value(QStringLiteral("loop_end_frame")), -1, loopEndFrame) ||
                sourceFrames < 0 || sourceFrames > limits::kMaximumAssetFrames ||
                startFrame < 0 || startFrame > limits::kMaximumLooperTimelineFrames ||
                (stopFrame >= 0 && stopFrame < startFrame) ||
                stopFrame > limits::kMaximumLooperTimelineFrames ||
                loopStartFrame > limits::kMaximumAssetFrames ||
                loopEndFrame > limits::kMaximumAssetFrames ||
                (loopStartFrame >= 0 && loopEndFrame >= 0 && loopEndFrame <= loopStartFrame) ||
                (sourceFrames > 0 && loopStartFrame >= sourceFrames) ||
                (sourceFrames > 0 && loopEndFrame > sourceFrames)) {
                reason = QStringLiteral("song looper lane values are invalid");
                return false;
            }
        }
    }
    const QJsonValue arrangementValue = looper.value(QStringLiteral("arrangement"));
    if (!arrangementValue.isUndefined()) {
        if (!arrangementValue.isObject()) {
            reason = QStringLiteral("song arrangement is not an object");
            return false;
        }
        const QJsonObject arrangement = arrangementValue.toObject();
        const QJsonArray steps = arrangement.value(QStringLiteral("steps")).toArray();
        if (!isBoundedInteger(arrangement.value(QStringLiteral("version")), 1, 1) ||
            !arrangement.value(QStringLiteral("loop")).isBool() ||
            !arrangement.value(QStringLiteral("steps")).isArray() || steps.size() > 64) {
            reason = QStringLiteral("song arrangement header is invalid");
            return false;
        }
        for (const QJsonValue& value : steps) {
            const QJsonObject step = value.toObject();
            if (!value.isObject() ||
                !isBoundedInteger(
                    step.value(QStringLiteral("bank")), 0, banks.size() - 1) ||
                !isBoundedInteger(step.value(QStringLiteral("repeats")), 1, 64)) {
                reason = QStringLiteral("song arrangement step is invalid");
                return false;
            }
        }
    }
    return true;
}

bool validateRemoteSong(const QJsonObject& song, QString& reason)
{
    if (!validateBeatGrid(song, reason)) {
        return false;
    }
    const QJsonValue looperValue = song.value(QStringLiteral("looper"));
    if (looperValue.isUndefined()) {
        return true;
    }
    if (!looperValue.isObject()) {
        reason = QStringLiteral("song looper field is not an object");
        return false;
    }
    if (looperValue.toObject().isEmpty()) return true;
    if (!validateRemoteLooper(looperValue.toObject(), reason)) return false;
    if (looperValue.toObject().value(QStringLiteral("banks")).toArray().size() !=
        song.value(QStringLiteral("sections")).toArray().size()) {
        reason = QStringLiteral("song section and looper bank counts differ");
        return false;
    }
    return true;
}

}

bool jam2::application::isTrackSyncControlMessageType(const QString& type) noexcept
{
    return type == QStringLiteral("song.set") || type == QStringLiteral("practice.references.render") ||
           type == QStringLiteral("looper.track.share.request") ||
           type == QStringLiteral("looper.track.batch.offer") ||
           type == QStringLiteral("looper.track.batch.complete") ||
           type == QStringLiteral("looper.recording.state") ||
           type == QStringLiteral("looper.recording.group.start") ||
           type == QStringLiteral("looper.recording.group.finish") ||
           type == QStringLiteral("looper.recording.group.stop") ||
           type == QStringLiteral("looper.recording.group.recover.request") ||
           type == QStringLiteral("looper.recording.group.stop.request") ||
           type == QStringLiteral("looper.recording.group.recover") ||
           type == QStringLiteral("looper.recording.resync.request") ||
           type == QStringLiteral("looper.recording.resync.state") ||
           type == QStringLiteral("looper.asset.request") || type == QStringLiteral("looper.asset.start") ||
           type == QStringLiteral("looper.asset.unavailable") ||
           type == QStringLiteral("looper.asset.done") || type == QStringLiteral("bank.request") ||
           type == QStringLiteral("bank.prepare") || type == QStringLiteral("bank.ready") ||
           type == QStringLiteral("bank.cancel") || type == QStringLiteral("bank.switch") ||
           type == QStringLiteral("track.seek.request") || type == QStringLiteral("track.seek.set") ||
           type == QStringLiteral("track.loop.request") || type == QStringLiteral("track.loop.set");
}

bool jam2::application::isManualTrackShareControlMessageType(const QString& type) noexcept
{
    return type == QStringLiteral("looper.track.share.request") ||
        type == QStringLiteral("looper.track.batch.offer") ||
        type == QStringLiteral("looper.track.batch.complete") ||
        type == QStringLiteral("looper.asset.unavailable") ||
        type == QStringLiteral("looper.asset.request");
}

bool jam2::application::isEditorControlMessageType(const QString& type) noexcept
{
    return type == QStringLiteral("beat.set") ||
        type == QStringLiteral("beat.hit") ||
        type == QStringLiteral("beat.division") ||
        type == QStringLiteral("music.step") ||
        type == QStringLiteral("music.division") ||
        type == QStringLiteral("grid.resize");
}

bool jam2::application::isArrangementControlMessageType(const QString& type) noexcept
{
    return type == QStringLiteral("song.set") ||
        type == QStringLiteral("bank.switch");
}

bool jam2::application::validateControlMessage(
    const QJsonObject& message,
    QString& reason)
{
    const QString type = message.value(QStringLiteral("type")).toString();
    if (type.isEmpty() || type.size() > 64) {
        reason = QStringLiteral("message type is missing or too long");
        return false;
    }
    const QJsonValue revision = message.value(QStringLiteral("revision"));
    if (!revision.isUndefined() &&
        !isBoundedInteger(revision, 0, (std::numeric_limits<int>::max)())) {
        reason = QStringLiteral("message revision is invalid");
        return false;
    }
    if (type == QStringLiteral("session.membership")) {
        const QJsonValue peersValue = message.value(QStringLiteral("peers"));
        const int pageIndex = message.value(QStringLiteral("page_index")).toInt(-1);
        const int pageCount = message.value(QStringLiteral("page_count")).toInt(-1);
        if (!peersValue.isArray() || peersValue.toArray().size() > 64 ||
            pageIndex < 0 || pageCount <= 0 || pageIndex >= pageCount) {
            reason = QStringLiteral("network membership page is invalid");
            return false;
        }
        if (!jam2::control_protocol::peerIdFromToken(
                message.value(QStringLiteral("coordinator_token")).toString()).has_value()) {
            reason = QStringLiteral("mesh coordinator token is invalid");
            return false;
        }
        for (const QJsonValue& peerValue : peersValue.toArray()) {
            const QJsonObject peer = peerValue.toObject();
            const auto peerId = jam2::control_protocol::peerIdFromToken(
                peer.value(QStringLiteral("token")).toString());
            bool encodedIdOk = false;
            const quint64 encodedId = peer.value(QStringLiteral("peer_id"))
                .toString().toULongLong(&encodedIdOk);
            if (!peerValue.isObject() ||
                !PeerName::fromWire(peer.value(QStringLiteral("name")).toString().toUtf8()) ||
                !peerId || !encodedIdOk || encodedId != *peerId ||
                !isBoundedString(peer.value(QStringLiteral("endpoint")), 255)) {
                reason = QStringLiteral("mesh peer entry is invalid");
                return false;
            }
        }
        return true;
    }
    if (type == QStringLiteral("session.contract")) {
        return isBoundedInteger(
                   message.value(QStringLiteral("protocol_version")),
                   jam2::protocol::kProtocolVersion,
                   jam2::protocol::kProtocolVersion) &&
            jam2::protocol::parse_audio_format(
                message.value(QStringLiteral("audio_format")).toString().toStdString()).has_value() &&
            isBoundedString(message.value(QStringLiteral("profile")), 128) &&
            isBoundedInteger(message.value(QStringLiteral("sample_rate")),
                limits::kMinimumSampleRate, limits::kMaximumSampleRate) &&
            isBoundedInteger(message.value(QStringLiteral("frame_size")), 1, 8192) &&
            jam2::control_protocol::peerIdFromToken(
                message.value(QStringLiteral("coordinator_token")).toString()).has_value()
            ? true : (reason = QStringLiteral("session contract is invalid"), false);
    }
    if (type == QStringLiteral("session.heartbeat") ||
        type == QStringLiteral("session.heartbeat.ack")) {
        return isBoundedInteger(message.value(QStringLiteral("sequence")), 1,
            (std::numeric_limits<int>::max)())
            ? true : (reason = QStringLiteral("heartbeat sequence is invalid"), false);
    }
    if (type == QStringLiteral("session.udp.recover")) {
        return jam2::control_protocol::peerIdFromToken(message.value(QStringLiteral("peer")).toString()).has_value()
            ? true : (reason = QStringLiteral("UDP repair target is invalid"), false);
    }
    if (type == QStringLiteral("session.udp.introduce")) {
        return jam2::control_protocol::decodeHex(message.value(QStringLiteral("nonce")).toString(), 16).size() == 16 &&
            jam2::control_protocol::peerIdFromToken(message.value(QStringLiteral("peer")).toString()).has_value()
            ? true : (reason = QStringLiteral("UDP introduction is invalid"), false);
    }
    if (type == QStringLiteral("session.connection.failure")) {
        return jam2::control_protocol::peerIdFromToken(message.value(QStringLiteral("a")).toString()).has_value() &&
            jam2::control_protocol::peerIdFromToken(message.value(QStringLiteral("b")).toString()).has_value() &&
            isBoundedString(message.value(QStringLiteral("detail")), 2048)
            ? true : (reason = QStringLiteral("connection failure is invalid"), false);
    }
    if (type == QStringLiteral("session.endpoint.update")) {
        const QString endpoint = message.value(QStringLiteral("udp_endpoint")).toString();
        return !endpoint.isEmpty() && endpoint.size() <= 255 &&
            endpoint.lastIndexOf(QLatin1Char(':')) > 0
            ? true : (reason = QStringLiteral("UDP endpoint update is invalid"), false);
    }
    if (type == QStringLiteral("session.end")) {
        const QJsonValue detail = message.value(QStringLiteral("detail"));
        return detail.isUndefined() || isBoundedString(detail, 512)
            ? true : (reason = QStringLiteral("session end detail is invalid"), false);
    }
    if (type == QStringLiteral("session.error")) {
        return isBoundedString(message.value(QStringLiteral("message")), 4096)
            ? true : (reason = QStringLiteral("session error text is invalid"), false);
    }
    if (type.startsWith(QStringLiteral("jam.listening."))) {
        return jam2::gui::validateListeningMessage(message, reason);
    }
    if (type == QStringLiteral("jam.sync.set") ||
        type == QStringLiteral("jam.sync.request")) {
        JamSyncPolicy policy;
        return jam2ParseJamSyncPolicyMessage(message, policy, reason);
    }
    if (type == QStringLiteral("jam.metronome.state.set") ||
        type == QStringLiteral("jam.metronome.state.request")) {
        return message.value(QStringLiteral("enabled")).isBool()
            ? true : (reason = QStringLiteral("shared metronome state is invalid"), false);
    }
    if (type == QStringLiteral("beat.set")) {
        const QString lane = message.value(QStringLiteral("lane")).toString();
        return isBoundedInteger(message.value(QStringLiteral("section")), 0,
            limits::kMaximumSongSections - 1) &&
            isBoundedInteger(message.value(QStringLiteral("beat")), 0, 511) &&
            (lane == QStringLiteral("chord") || lane == QStringLiteral("target") ||
             lane == QStringLiteral("beat") ||
             lane == QStringLiteral("lyric")) &&
            isBoundedString(message.value(QStringLiteral("text")), 4096)
            ? true : (reason = QStringLiteral("beat cell update is invalid"), false);
    }
    if (type == QStringLiteral("grid.resize")) {
        const QString lane = message.value(QStringLiteral("lane")).toString();
        return (lane == QStringLiteral("chord") || lane == QStringLiteral("beat")) &&
            isBoundedInteger(message.value(QStringLiteral("section")), 0,
                limits::kMaximumSongSections - 1) &&
            isBoundedInteger(message.value(QStringLiteral("beats")), 4, 512)
            ? true : (reason = QStringLiteral("grid resize is invalid"), false);
    }
    if (type == QStringLiteral("beat.hit")) {
        return isBoundedInteger(message.value(QStringLiteral("section")), 0,
            limits::kMaximumSongSections - 1) &&
            isBoundedInteger(message.value(QStringLiteral("beat")), 0, 511) &&
            isBoundedInteger(
                message.value(QStringLiteral("lane")),
                0,
                limits::kMaximumBeatLanes - 1) &&
            isBoundedString(message.value(QStringLiteral("text")), 4096)
            ? true : (reason = QStringLiteral("beat hit is invalid"), false);
    }
    if (type == QStringLiteral("beat.division")) {
        const int division = message.value(QStringLiteral("division")).toInt(-1);
        return isBoundedInteger(message.value(QStringLiteral("section")), 0,
            limits::kMaximumSongSections - 1) &&
            isBoundedInteger(message.value(QStringLiteral("beat")), 0, 511) &&
            QList<int>{1, 2, 3, 4, 6, 8}.contains(division)
            ? true : (reason = QStringLiteral("beat division is invalid"), false);
    }
    if (type == QStringLiteral("music.division")) {
        const int division = message.value(QStringLiteral("division")).toInt(-1);
        return isBoundedInteger(message.value(QStringLiteral("section")), 0,
            limits::kMaximumSongSections - 1) &&
            isBoundedInteger(message.value(QStringLiteral("beat")), 0, 511) &&
            QList<int>{1, 2, 4, 3}.contains(division)
            ? true : (reason = QStringLiteral("musical division is invalid"), false);
    }
    if (type == QStringLiteral("music.step")) {
        const QString lane = message.value(QStringLiteral("lane")).toString();
        return isBoundedInteger(message.value(QStringLiteral("section")), 0,
            limits::kMaximumSongSections - 1) &&
            isBoundedInteger(message.value(QStringLiteral("beat")), 0, 511) &&
            isBoundedInteger(message.value(QStringLiteral("step")), 0, 3) &&
            (lane == QStringLiteral("chord") || lane == QStringLiteral("melody") ||
             lane == QStringLiteral("bass") || lane == QStringLiteral("support")) &&
            isBoundedString(message.value(QStringLiteral("text")), 4096)
            ? true : (reason = QStringLiteral("musical step is invalid"), false);
    }
    if (type == QStringLiteral("song.set")) {
        const QJsonValue songValue = message.value(QStringLiteral("song"));
        const QJsonValue syncScopeValue = message.value(QStringLiteral("sync_scope"));
        const QString syncScope = syncScopeValue.toString();
        if (!songValue.isObject() ||
            (!syncScopeValue.isUndefined() &&
             (syncScopeValue.isString() == false ||
              (syncScope != QStringLiteral("tracks") &&
               syncScope != QStringLiteral("idea.full") &&
               syncScope != QStringLiteral("idea.chords") &&
               syncScope != QStringLiteral("idea.beats")))) ||
            !isBoundedInteger(
                message.value(QStringLiteral("arrangement_revision")),
                0,
                (std::numeric_limits<int>::max)()) ||
            (!message.value(QStringLiteral("host_authoritative")).isUndefined() &&
             !message.value(QStringLiteral("host_authoritative")).isBool()) ||
            (!message.value(QStringLiteral("base_arrangement_revision")).isUndefined() &&
             !isBoundedInteger(
                 message.value(QStringLiteral("base_arrangement_revision")),
                 0,
                 (std::numeric_limits<int>::max)())) ||
            (!message.value(QStringLiteral("track_playing")).isUndefined() &&
             !message.value(QStringLiteral("track_playing")).isBool())) {
            reason = QStringLiteral("song snapshot or revision is invalid");
            return false;
        }
        return validateRemoteSong(songValue.toObject(), reason);
    }
    if (type == QStringLiteral("practice.references.render")) {
        const bool anyPart =
            message.value(QStringLiteral("render_chords")).toBool(false) ||
            message.value(QStringLiteral("render_drums")).toBool(false) ||
            message.value(QStringLiteral("render_melody")).toBool(false) ||
            message.value(QStringLiteral("render_bass")).toBool(false) ||
            message.value(QStringLiteral("render_support")).toBool(false);
        return isUuid(message.value(QStringLiteral("request_id")).toString()) &&
            isSha256Hex(message.value(QStringLiteral("render_signature"))
                .toString().toLower()) &&
            message.value(QStringLiteral("render_chords")).isBool() &&
            message.value(QStringLiteral("render_drums")).isBool() &&
            message.value(QStringLiteral("render_melody")).isBool() &&
            message.value(QStringLiteral("render_bass")).isBool() &&
            message.value(QStringLiteral("render_support")).isBool() && anyPart
            && isBoundedInteger(
                message.value(QStringLiteral("chord_voicing")), 0, 3)
            && isBoundedInteger(
                message.value(QStringLiteral("drum_kit")), 0, 2)
            ? true : (reason = QStringLiteral("reference render request is invalid"), false);
    }
    if (type == QStringLiteral("bank.request")) {
        const QJsonValue targetValue = message.value(QStringLiteral("target_abs_beat"));
        const QString targetText = targetValue.toString();
        bool targetOk = false;
        const quint64 targetBeat = targetText.toULongLong(&targetOk);
        const bool targetValid = targetValue.isUndefined() ||
            (targetValue.isString() &&
                (targetText.isEmpty() ||
                    (targetOk && targetBeat <= static_cast<quint64>((std::numeric_limits<qint64>::max)()))));
        return isBoundedInteger(message.value(QStringLiteral("bank")), 0,
            limits::kMaximumLooperBankCount - 1) && targetValid
            ? true : (reason = QStringLiteral("bank transition is invalid"), false);
    }
    if (type == QStringLiteral("bank.prepare") ||
        type == QStringLiteral("bank.ready") ||
        type == QStringLiteral("bank.cancel")) {
        return isBoundedInteger(message.value(QStringLiteral("bank")), 0,
            limits::kMaximumLooperBankCount - 1) &&
            isUuid(message.value(QStringLiteral("switch_id")).toString())
            ? true : (reason = QStringLiteral("bank preparation is invalid"), false);
    }
    if (type == QStringLiteral("track.loop.request") || type == QStringLiteral("track.loop.set")) {
        qint64 start = -2, end = -2, loopRevision = 0;
        const bool range = readJsonFrame(message.value("start_ms"), -2, start) &&
            readJsonFrame(message.value("end_ms"), -2, end) &&
            start >= -1 && start < 300000 && end >= -1 && end <= 300000 &&
            (end == -1 || end > qMax<qint64>(0, start));
        return range && isBoundedInteger(message.value("bank"), 0, limits::kMaximumLooperBankCount - 1) &&
            (type == "track.loop.request" || (readJsonFrame(message.value("loop_revision"), 0, loopRevision) && loopRevision > 0))
            ? true : (reason = QStringLiteral("track loop range is invalid"), false);
    }
    if (type == QStringLiteral("track.seek.request") || type == QStringLiteral("track.seek.set")) {
        qint64 sourceMs=-1;bool targetOk=false;
        const auto target=message.value("target_abs_beat").toString().toULongLong(&targetOk);
        return isBoundedInteger(message.value("bank"),0,limits::kMaximumLooperBankCount-1) &&
            readJsonFrame(message.value("source_ms"),-1,sourceMs) && sourceMs>=0 && sourceMs<=300000 &&
            (type==QStringLiteral("track.seek.request") ||
             (isUuid(message.value("seek_id").toString())&&targetOk&&target<=static_cast<quint64>((std::numeric_limits<qint64>::max)())))
            ? true : (reason=QStringLiteral("track seek is invalid"),false);
    }
    if (type == QStringLiteral("bank.switch")) {
        if (message.contains("epoch_source_offset")) {
            qint64 offset = 0;
            if (!readJsonFrame(message.value("epoch_source_offset"), 0, offset) ||
                offset <= 0 || offset >= (1LL << 52)) {
                reason = QStringLiteral("bank source offset is invalid");
                return false;
            }
        }
        bool targetOk = false;
        const quint64 targetBeat = message.value(QStringLiteral("target_abs_beat"))
            .toString().toULongLong(&targetOk);
        return isBoundedInteger(message.value(QStringLiteral("bank")), 0,
            limits::kMaximumLooperBankCount - 1) &&
            isUuid(message.value(QStringLiteral("switch_id")).toString()) &&
            targetOk && targetBeat <= static_cast<quint64>((std::numeric_limits<qint64>::max)())
            ? true : (reason = QStringLiteral("bank transition is invalid"), false);
    }
    if (type == QStringLiteral("looper.track.share.request")) {
        return isUuid(message.value(QStringLiteral("batch_id")).toString())
            ? true : (reason = QStringLiteral("track share batch id is invalid"), false);
    }
    if (type == QStringLiteral("looper.track.batch.offer")) {
        const QJsonValue tracksValue = message.value(QStringLiteral("tracks"));
        const QJsonArray tracks = tracksValue.toArray();
        if (!isUuid(message.value(QStringLiteral("batch_id")).toString()) ||
            !tracksValue.isArray() ||
            tracks.size() > limits::kMaximumLooperBankCount * limits::kMaximumLooperLanesPerBank) {
            reason = QStringLiteral("track batch manifest is invalid");
            return false;
        }
        QSet<QString> recordingIds;
        for (const QJsonValue& track : tracks) {
            const QJsonObject entry = track.toObject();
            const QString recordingId =
                entry.value(QStringLiteral("recording_id")).toString().toLower();
            if (!track.isObject() || !isValidTrackOffer(entry) ||
                recordingIds.contains(recordingId)) {
                reason = QStringLiteral("track batch entry is invalid");
                return false;
            }
            recordingIds.insert(recordingId);
        }
        return true;
    }
    if (type == QStringLiteral("looper.track.batch.complete")) {
        return isUuid(message.value(QStringLiteral("batch_id")).toString()) &&
            isBoundedInteger(message.value(QStringLiteral("tracks")), 0,
                limits::kMaximumLooperBankCount * limits::kMaximumLooperLanesPerBank)
            ? true : (reason = QStringLiteral("track batch completion is invalid"), false);
    }
    if (type == QStringLiteral("looper.recording.state")) {
        const QString phase = message.value(QStringLiteral("phase")).toString();
        const QString sourceToken = message.value(
            QStringLiteral("source_peer_token")).toString();
        const bool validPhase = phase == QStringLiteral("idle") ||
            phase == QStringLiteral("armed") ||
            phase == QStringLiteral("ready") ||
            phase == QStringLiteral("waiting") ||
            phase == QStringLiteral("count-in") ||
            phase == QStringLiteral("recording") ||
            phase == QStringLiteral("complete") ||
            phase == QStringLiteral("finalizing");
        const bool laneRequired = phase != QStringLiteral("idle");
        const QString laneId = message.value(QStringLiteral("lane_id")).toString();
        return validPhase &&
            isBoundedInteger(message.value(QStringLiteral("state_revision")),
                0, (std::numeric_limits<int>::max)()) &&
            isBoundedInteger(message.value(QStringLiteral("bank")), 0,
                limits::kMaximumLooperBankCount - 1) &&
            isBoundedString(message.value(QStringLiteral("lane_id")),
                limits::kMaximumLooperIdCharacters) &&
            (!laneRequired || !laneId.isEmpty()) &&
            isBoundedString(message.value(QStringLiteral("lane_name")),
                limits::kMaximumLooperNameCharacters) &&
            isBoundedInteger(message.value(QStringLiteral("count_in_remaining")),
                0, limits::kMaximumBeatsPerSection * 8) &&
            isBoundedInteger(message.value(QStringLiteral("count_in_bars")), 0, 8) &&
            (message.value(QStringLiteral("group_id")).toString().isEmpty() ||
             isUuid(message.value(QStringLiteral("group_id")).toString())) &&
            (sourceToken.isEmpty() ||
             jam2::control_protocol::peerIdFromToken(sourceToken).has_value())
            ? true : (reason = QStringLiteral("track recording state is invalid"), false);
    }
    if (type == QStringLiteral("looper.recording.group.start")) {
        const QJsonValue participantsValue = message.value(QStringLiteral("participants"));
        const QJsonArray participants = participantsValue.toArray();
        bool countdownOk = false;
        bool targetOk = false;
        const quint64 countdownBeat = message.value(
            QStringLiteral("countdown_abs_beat")).toString().toULongLong(&countdownOk);
        const quint64 targetBeat = message.value(
            QStringLiteral("target_abs_beat")).toString().toULongLong(&targetOk);
        QSet<QString> uniqueParticipants;
        for (const QJsonValue& value : participants) {
            const QString token = value.toString();
            if (!value.isString() ||
                !jam2::control_protocol::peerIdFromToken(token).has_value() ||
                uniqueParticipants.contains(token)) {
                reason = QStringLiteral("recording group participant is invalid");
                return false;
            }
            uniqueParticipants.insert(token);
        }
        return isUuid(message.value(QStringLiteral("group_id")).toString()) &&
            participantsValue.isArray() && !participants.isEmpty() &&
            participants.size() <= 64 &&
            isBoundedInteger(message.value(QStringLiteral("count_in_bars")), 0, 8) &&
            countdownOk && targetOk && targetBeat >= countdownBeat &&
            targetBeat <= static_cast<quint64>((std::numeric_limits<qint64>::max)())
            ? true : (reason = QStringLiteral("recording group start is invalid"), false);
    }
    if (type == QStringLiteral("looper.recording.group.stop.request") ||
        type == QStringLiteral("looper.recording.group.stop")) {
        if (!isUuid(message.value(QStringLiteral("group_id")).toString())) {
            reason = QStringLiteral("recording stop group is invalid");
            return false;
        }
        if (type.endsWith(QStringLiteral(".request")))
            return true;
        const auto target = message.value(QStringLiteral("target_abs_beat"));
        bool ok = false;
        target.toString().toULongLong(&ok);
        if (!ok)
            reason = QStringLiteral("recording stop beat is invalid");
        return ok;
    }
    if (type == QStringLiteral("looper.recording.group.finish")) {
        return isUuid(message.value(QStringLiteral("group_id")).toString())
            ? true : (reason = QStringLiteral("recording group finish is invalid"), false);
    }
    if (type == QStringLiteral("looper.recording.group.recover.request") ||
        type == QStringLiteral("looper.recording.group.recover")) {
        return isUuid(message.value(QStringLiteral("group_id")).toString())
            ? true : (reason = QStringLiteral("recording group recovery is invalid"), false);
    }
    if (type == QStringLiteral("looper.recording.resync.request")) {
        return true;
    }
    if (type == QStringLiteral("looper.recording.resync.state")) {
        return message.value(QStringLiteral("track_playing")).isBool() &&
            isBoundedInteger(message.value(QStringLiteral("active_bank")), 0,
                limits::kMaximumLooperBankCount - 1)
            ? true : (reason = QStringLiteral("recording resync state is invalid"), false);
    }
    if (type == QStringLiteral("looper.asset.request")) {
        const QJsonValue arrangementRevision =
            message.value(QStringLiteral("arrangement_revision"));
        const QJsonArray hashes = message.value(QStringLiteral("hashes")).toArray();
        if (!message.value(QStringLiteral("hashes")).isArray() ||
            hashes.isEmpty() || hashes.size() > limits::kMaximumAssetRequests ||
            (arrangementRevision.isUndefined() ||
             isBoundedInteger(
                 arrangementRevision, 0, (std::numeric_limits<int>::max)())) == false) {
            reason = QStringLiteral("asset request is invalid");
            return false;
        }
        for (const QJsonValue& hash : hashes) {
            if (!hash.isString() || !isSha256Hex(hash.toString().toLower())) {
                reason = QStringLiteral("asset request hash is invalid");
                return false;
            }
        }
        return true;
    }
    if (type == QStringLiteral("looper.asset.start")) {
        return isSha256Hex(message.value(QStringLiteral("sha256")).toString().toLower()) &&
            isBoundedInteger(message.value(QStringLiteral("file_bytes")), 44,
                limits::kMaximumAssetBytes) &&
            isBoundedInteger(message.value(QStringLiteral("chunk_size")),
                limits::kMaximumAssetChunkBytes,
                limits::kMaximumAssetChunkBytes)
            ? true : (reason = QStringLiteral("asset start is invalid"), false);
    }
    if (type == QStringLiteral("looper.asset.unavailable")) {
        return isSha256Hex(message.value(QStringLiteral("sha256")).toString().toLower()) &&
            isBoundedString(message.value(QStringLiteral("reason")), 256)
            ? true : (reason = QStringLiteral("asset failure is invalid"), false);
    }
    if (type == QStringLiteral("looper.asset.done")) {
        return isSha256Hex(message.value(QStringLiteral("sha256")).toString().toLower()) &&
            isBoundedInteger(message.value(QStringLiteral("chunks")), 1,
                limits::kMaximumAssetChunks)
            ? true : (reason = QStringLiteral("asset completion is invalid"), false);
    }
    reason = QStringLiteral("unknown message type");
    return false;
}

jam2::application::ControlMessageDecision jam2::application::evaluateControlMessage(
    const QJsonObject& message,
    ControlMessageSource source)
{
    ControlMessageDecision decision;
    if (!validateControlMessage(message, decision.reason)) {
        return decision;
    }

    const QString type = message.value(QStringLiteral("type")).toString();
    const bool coordinatorOnly =
        type == QStringLiteral("track.loop.set") ||
        type == QStringLiteral("track.seek.set") || type == QStringLiteral("session.udp.introduce") ||
        type == QStringLiteral("session.connection.failure") || type == QStringLiteral("session.contract") ||
        type == QStringLiteral("session.membership") || type == QStringLiteral("session.heartbeat") ||
        type == QStringLiteral("session.end") || type == QStringLiteral("jam.sync.set") ||
        type == QStringLiteral("jam.metronome.state.set") || type == QStringLiteral("jam.listening.cancel") ||
        type == QStringLiteral("jam.listening.state") || type == QStringLiteral("jam.listening.reset") ||
        type == QStringLiteral("bank.prepare") || type == QStringLiteral("bank.cancel") ||
        type == QStringLiteral("bank.switch") || type == QStringLiteral("looper.recording.group.start") ||
        type == QStringLiteral("looper.recording.group.finish") ||
        type == QStringLiteral("looper.recording.group.stop") ||
        type == QStringLiteral("looper.recording.group.recover") ||
        type == QStringLiteral("looper.recording.resync.state");

    const bool peerOnly =
        type == QStringLiteral("track.loop.request") ||
        type == QStringLiteral("track.seek.request") || (type == QStringLiteral("jam.listening.applied")) ||
        type == QStringLiteral("session.udp.recover") || type == QStringLiteral("session.heartbeat.ack") ||
        type == QStringLiteral("session.endpoint.update") || type == QStringLiteral("jam.sync.request") ||
        type == QStringLiteral("jam.metronome.state.request") ||
        type == QStringLiteral("jam.listening.request") || type == QStringLiteral("jam.listening.failed") ||
        type == QStringLiteral("bank.ready") || type == QStringLiteral("bank.request") ||
        type == QStringLiteral("looper.recording.group.recover.request") ||
        type == QStringLiteral("looper.recording.group.stop.request") ||
        type == QStringLiteral("looper.recording.resync.request");
    const bool authorized = coordinatorOnly
            ? source == ControlMessageSource::Coordinator ||
                source == ControlMessageSource::LocalCreator
            : peerOnly
                ? source == ControlMessageSource::AuthenticatedPeer ||
                    source == ControlMessageSource::LocalJoiner
                : source != ControlMessageSource::Internal;
    if (!authorized) {
        decision.rejection = ControlMessageRejection::Authorization;
        decision.reason = QStringLiteral("message family is not authorized for its authenticated source");
        return decision;
    }
    decision.accepted = true;
    decision.rejection = ControlMessageRejection::None;
    decision.reason.clear();
    return decision;
}
