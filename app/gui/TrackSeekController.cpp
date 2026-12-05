#include "TrackSeekController.hpp"
#include "SharedBankLaunchCoordinator.hpp"
#include "transport_timing.hpp"
#include <QUuid>
#include <cmath>

bool TrackSeekController::request(qint64 ms)
{
    if (!context)
        return false;
    const auto c = context();
    if (c.recording || !c.clock.engineAnchored || c.clock.sampleRate <= 0 || c.preparedFrames <= 0 ||
        ms < 0 || ms > 300000 || !std::isfinite(c.listeningSpeed) || c.listeningSpeed <= 0)
        return false;
    update();
    if (!pending_.id.isEmpty())
        return false;
    const auto source = static_cast<quint64>(
        std::llround(ms * c.clock.sampleRate / 1000.0 / qBound(0.1, c.listeningSpeed, 2.0)));
    if (source >= static_cast<quint64>(c.preparedFrames))
        return false;
    if (!c.network || !c.shared)
    {
        if (!workflow_.seekPrepared(source, c.clock.rawCurrentFrame))
            return false;
        workflow_.noteManualPreparedSeek(source, c.clock.rawCurrentFrame);
        if (log)
            log(QStringLiteral("track seek immediate: source_ms=%1 source_frame=%2 raw_frame=%3")
                    .arg(ms)
                    .arg(source)
                    .arg(c.clock.rawCurrentFrame));
        return true;
    }
    const qint64 barMs =
        static_cast<qint64>(std::llround(c.clock.secondsPerBeat * 1000 * c.beatsPerBar * c.listeningSpeed));
    if (barMs <= 0 || !c.clock.running)
        return false;
    ms = (ms / barMs) * barMs;
    if (!c.creator)
        return send &&
               send({{"type", "track.seek.request"}, {"source_ms", QString::number(ms)}, {"bank", c.bank}});
    quint64 beat = (c.clock.absoluteBeat / qMax(1, c.beatsPerBar) + 1) * qMax(1, c.beatsPerBar);
    quint64 raw = 0;
    for (int n = 0; n < 65; ++n)
    {
        raw = jam2::transport_raw_frame_from_musical(c.clock.frameAtBeat(beat), c.clock.renderOffsetFrames);
        if (raw > c.clock.rawCurrentFrame + static_cast<quint64>(c.clock.sampleRate) * minimumLeadMs() / 1000)
            break;
        beat += qMax(1, c.beatsPerBar);
    }
    const QJsonObject message{{"type", "track.seek.set"},
                              {"source_ms", QString::number(ms)},
                              {"bank", c.bank},
                              {"target_abs_beat", QString::number(beat)},
                              {"seek_id", QUuid::createUuid().toString(QUuid::WithoutBraces)}};
    if (!schedule(message, c))
        return false;
    if (send && !send(message))
    {
        if (log)
            log(QStringLiteral("track seek could not be advertised to every peer"));
    }
    return true;
}
bool TrackSeekController::schedule(const QJsonObject& m, const TrackSeekContext& c)
{
    bool ok = false, sourceOk = false;
    const quint64 beat = m.value("target_abs_beat").toString().toULongLong(&ok);
    const qint64 ms = m.value("source_ms").toString().toLongLong(&sourceOk);
    const auto id = m.value("seek_id").toString();
    if (c.recording || !ok || !sourceOk || ms < 0 || ms > 300000 || !std::isfinite(c.listeningSpeed) ||
        c.listeningSpeed <= 0 || id.isEmpty() || id == lastId_ || !pending_.id.isEmpty() ||
        m.value("bank").toInt(-1) != c.bank || !c.clock.engineAnchored || !c.clock.running ||
        beat <= c.clock.absoluteBeat || beat > c.clock.absoluteBeat + 64ULL * qMax(1, c.beatsPerBar) ||
        beat % qMax(1, c.beatsPerBar) != 0 || c.clock.sampleRate <= 0 || c.preparedFrames <= 0)
        return false;
    const auto raw =
        jam2::transport_raw_frame_from_musical(c.clock.frameAtBeat(beat), c.clock.renderOffsetFrames);
    const auto source = static_cast<quint64>(
        std::llround(ms * c.clock.sampleRate / 1000.0 / qBound(0.1, c.listeningSpeed, 2.0)));
    if (raw <= c.clock.rawCurrentFrame || source >= static_cast<quint64>(c.preparedFrames) ||
        !workflow_.seekPrepared(source, raw))
        return false;
    pending_ = {id, ms, beat, raw, source};
    lastId_ = id;
    if (log)
        log(QStringLiteral(
                "track seek queued: source_ms=%1 source_frame=%2 target_beat=%3 raw_frame=%4 lead_ms=%5")
                .arg(ms)
                .arg(source)
                .arg(beat)
                .arg(raw)
                .arg((raw - c.clock.rawCurrentFrame) * 1000 / c.clock.sampleRate));
    return true;
}
bool TrackSeekController::receive(const QJsonObject& message)
{
    if (!context)
        return false;
    const auto c = context();
    if (!c.network || !c.shared || c.recording)
        return false;
    if (message.value("type") == QStringLiteral("track.seek.request"))
    {
        bool ok = false;
        const auto ms = message.value("source_ms").toString().toLongLong(&ok);
        return c.creator && ok && message.value("bank").toInt(-1) == c.bank && request(ms);
    }
    if (message.value("type") == QStringLiteral("track.seek.set") && !c.creator)
    {
        update();
        return schedule(message, c);
    }
    return false;
}
void TrackSeekController::update()
{
    if (!context || pending_.id.isEmpty())
        return;
    const auto c = context();
    if (c.clock.rawCurrentFrame >= pending_.targetFrame)
    {
        workflow_.noteManualPreparedSeek(pending_.sourceFrame, pending_.targetFrame);
        pending_ = {};
    }
}
