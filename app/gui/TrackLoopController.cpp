#include "TrackLoopController.hpp"
#include "ContentLimits.hpp"
#include <limits>

QJsonObject TrackLoopController::message(const Context& state) const
{
    return {{"type", "track.loop.set"}, {"bank", state.bank},
        {"start_ms", state.range.startMs}, {"end_ms", state.range.endMs},
        {"loop_revision", QString::number(revision_)}};
}
bool TrackLoopController::sendCurrent(const QString& peer)
{
    if (!context || !send) return false;
    const auto c = context();
    if (!c.network || !c.shared || !c.creator || !c.range.valid()) return false;
    if (revision_ == 0) revision_ = 1;
    return send(message(c), peer);
}
bool TrackLoopController::request(TrackLoopRange range)
{
    if (!context || !apply || !range.valid()) return false;
    const auto c = context();
    if (c.recording) return false;
    if (c.network && c.shared) {
        if (!send) return false;
        if (!c.creator) {
            if (!send({{"type", "track.loop.request"}, {"bank", c.bank},
                    {"start_ms", range.startMs}, {"end_ms", range.endMs}}, {})) return false;
            knownBank_ = -1;
            apply(range);
            return true;
        }
        if (revision_ >= static_cast<quint64>((std::numeric_limits<qint64>::max)())) return false;
        ++revision_;
    }
    knownBank_ = c.network && c.shared ? c.bank : -1;
    knownRange_ = range;
    apply(range);
    return !c.network || !c.shared || sendCurrent();
}
bool TrackLoopController::receive(const QJsonObject& m)
{
    if (!context || !apply) return false;
    const auto c = context();
    if (!c.network || !c.shared) return false;
    const TrackLoopRange range{m.value("start_ms").toInteger(-2), m.value("end_ms").toInteger(-2)};
    const bool startOk = m.value("start_ms").isDouble() && m.value("start_ms").toDouble() == range.startMs;
    const bool endOk = m.value("end_ms").isDouble() && m.value("end_ms").toDouble() == range.endMs;
    const int bank = m.value("bank").toInt(-1);
    if (!startOk || !endOk || !range.valid() || bank < 0 || bank >= jam2::application::limits::kMaximumLooperBankCount) return false;
    if (m.value("type") == "track.loop.request") {
        if (!c.creator || bank != c.bank) return false;
        if (c.recording) { sendCurrent(); return false; }
        return request(range);
    }
    if (m.value("type") != "track.loop.set" || c.creator) return false;
    bool ok = false;
    const auto revision = m.value("loop_revision").toString().toULongLong(&ok);
    if (!ok || revision == 0 || revision > static_cast<quint64>((std::numeric_limits<qint64>::max)()) || revision < revision_) return false;
    revision_ = revision;
    knownBank_ = bank; knownRange_ = range;
    if (bank == c.bank && range != c.range) apply(range);
    return true;
}
void TrackLoopController::update()
{
    if (!context || !apply || knownBank_ < 0) return;
    const auto c = context();
    if (c.network && c.shared && c.bank == knownBank_ && c.range != knownRange_) apply(knownRange_);
}
