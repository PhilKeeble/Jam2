#include "TrackEditController.hpp"
#include "ContentLimits.hpp"
#include <QUuid>
#include <QSet>
#include <QDir>
#include <QFileInfo>
#include <algorithm>
#include <limits>

namespace
{
QString freshId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
}
int findItem(const QVector<LooperLane>& lanes, const QString& id)
{
    for (int i = 0; i < lanes.size(); ++i)
        if (lanes[i].id == id)
            return i;
    return -1;
}
bool validIndex(const LooperProject& p, int bank, int item)
{
    return bank >= 0 && bank < p.banks().size() && item >= 0 && item < p.banks()[bank].lanes.size();
}
void emptyAsset(LooperLane& lane)
{
    lane.assetPath.clear();
    lane.assetHash.clear();
    lane.sourceFrames = 0;
    lane.startFrame = 0;
    lane.stopFrame = -1;
    lane.loopStartFrame = lane.loopEndFrame = -1;
    lane.fadeInFrames = lane.fadeOutFrames = 0;
    lane.loopEnabled = false;
}
// Bind legacy overdubs before starting another performance, and retain an
// explicit take row when the performance consists entirely of layers.
void retainLayerPerformance(QVector<LooperLane>& lanes, const QString& owner)
{
    const int root = findItem(lanes, owner);
    if (root < 0) return;
    bool layers = false, main = false, retained = false;
    const int number = qMax(1, lanes[root].takeNumber);
    for (auto& lane : lanes)
    {
        if (TrackEditController::ownerId(lane) != owner) continue;
        if (lane.itemKind == TrackItemKind::Layer &&
            (lane.parentTakeNumber == 0 || lane.parentTakeNumber == number))
        {
            lane.parentTakeNumber = number;
            layers = true;
        }
        if (lane.itemKind == TrackItemKind::Take && lane.takeNumber == number) retained = true;
        if ((lane.itemKind == TrackItemKind::Track || lane.itemKind == TrackItemKind::Clip) &&
            !lane.assetHash.isEmpty()) main = true;
    }
    if (!layers) return;
    lanes[root].takeNumber = number;
    if (!main && !retained)
    {
        auto take = lanes[root];
        emptyAsset(take);
        take.id = freshId(); take.trackId = owner; take.itemKind = TrackItemKind::Take;
        take.takeNumber = number;
        lanes.append(take);
    }
}
} // namespace

QString TrackEditController::ownerId(const LooperLane& lane)
{
    return lane.trackId.isEmpty() ? lane.id : lane.trackId;
}
qint64 TrackEditController::sourceStart(const LooperLane& lane)
{
    return qMax<qint64>(0, lane.loopStartFrame);
}
qint64 TrackEditController::endFrame(const LooperLane& lane)
{
    return lane.stopFrame >= 0
               ? lane.stopFrame
               : lane.startFrame +
                     qMax<qint64>(0, (lane.loopEndFrame >= 0 ? lane.loopEndFrame : lane.sourceFrames) -
                                         sourceStart(lane));
}
QString TrackEditController::undoText() const
{
    return undo_.isEmpty() ? QString{} : undo_.last().label;
}
QString TrackEditController::redoText() const
{
    return redo_.isEmpty() ? QString{} : redo_.last().label;
}
void TrackEditController::clearHistory()
{
    undo_.clear();
    redo_.clear();
    clipboard_.clear();
    error_.clear();
    lastRecordedItemId_.clear();
}
void TrackEditController::relocateAssetPaths(const std::function<QString(const QString&)>& relocate)
{
    for (auto* history : {&undo_, &redo_})
        for (auto& edit : *history)
            for (auto* lanes : {&edit.before, &edit.after})
                for (auto& lane : *lanes)
                    lane.assetPath = relocate(lane.assetPath);
    for (auto& lane : clipboard_)
        lane.assetPath = relocate(lane.assetPath);
}
bool TrackEditController::referencesAssetPath(const QString& path, const QString& folder) const
{
    const auto resolve = [&](const QString& value)
    { return QDir::cleanPath(QFileInfo(value).isAbsolute() ? value : QDir(folder).absoluteFilePath(value)); };
    const auto wanted = resolve(path);
    const auto contains = [&](const auto& lanes)
    {
        return std::any_of(lanes.cbegin(), lanes.cend(),
                           [&](const auto& lane) {
            return !lane.assetPath.isEmpty() &&
                   resolve(lane.assetPath).compare(wanted, Qt::CaseInsensitive) == 0;
        });
    };
    if (contains(clipboard_))
        return true;
    for (const auto* history : {&undo_, &redo_})
        for (const auto& edit : *history)
            if (contains(edit.before) || contains(edit.after))
                return true;
    return false;
}

bool TrackEditController::change(int bank, const QString& label,
                                 const std::function<bool(QVector<LooperLane>&)>& action)
{
    error_.clear();
    if (bank < 0 || bank >= project_.banks().size())
        return false;
    LooperProject candidate = project_;
    const auto before = candidate.banks()[bank].lanes;
    auto& after = candidate.banks()[bank].lanes;
    if (!action(after) || before == after)
        return false;
    if (after.size() > jam2::application::limits::kMaximumLooperLanesPerBank)
    {
        error_ = QStringLiteral("This section has reached its clip/take limit (%1).")
                     .arg(jam2::application::limits::kMaximumLooperLanesPerBank);
        return false;
    }
    LooperProject checked;
    if (!checked.loadJson(candidate.toJson()))
    {
        error_ = QStringLiteral("The edit exceeds the supported timeline or WAV bounds.");
        return false;
    }
    undo_.append({label, candidate.banks()[bank].id, before, after});
    if (undo_.size() > historyLimit())
        undo_.removeFirst();
    redo_.clear();
    project_ = std::move(candidate);
    return true;
}

bool TrackEditController::apply(const Edit& edit, bool reverse)
{
    const auto& expected = reverse ? edit.after : edit.before;
    const auto& desired = reverse ? edit.before : edit.after;
    for (int bank = 0; bank < project_.banks().size(); ++bank)
    {
        if (project_.banks()[bank].id != edit.bankId)
            continue;
        auto lanes = project_.banks()[bank].lanes;
        // Remove obsolete items first, then restore items in their timeline-list
        // order. Hash iteration can reorder a take's sections when undoing a clear.
        QVector<QString> ids;
        for (const auto& lane : expected)
            if (findItem(desired, lane.id) < 0)
                ids.append(lane.id);
        for (const auto& lane : desired)
            ids.append(lane.id);
        for (const auto& id : ids)
        {
            const int a = findItem(expected, id), b = findItem(desired, id), c = findItem(lanes, id);
            if (a >= 0 && b >= 0 && expected[a] == desired[b])
                continue;
            auto expectedLane = a >= 0 ? expected[a] : LooperLane{};
            if (a >= 0 && c >= 0 && expectedLane.assetHash == lanes[c].assetHash)
                expectedLane.assetPath = lanes[c].assetPath;
            if ((a < 0 && c >= 0) || (a >= 0 && (c < 0 || lanes[c] != expectedLane)))
            {
                error_ = QStringLiteral("Cannot undo/redo: an affected clip has changed since this edit.");
                return false;
            }
            if (b < 0 && c >= 0)
                lanes.removeAt(c);
            else if (b >= 0)
            {
                auto value = desired[b];
                for (const auto& current : project_.banks()[bank].lanes)
                    if (!value.assetHash.isEmpty() && current.assetHash == value.assetHash)
                    {
                        value.assetPath = current.assetPath;
                        break;
                    }
                if (c >= 0)
                    lanes[c] = value;
                else
                    lanes.insert(qMin(b, static_cast<int>(lanes.size())), value);
            }
        }
        LooperProject checked = project_;
        checked.banks()[bank].lanes = lanes;
        LooperProject validated;
        if (!validated.loadJson(checked.toJson()))
        {
            error_ = QStringLiteral("History no longer fits the section.");
            return false;
        }
        project_ = std::move(checked);
        error_.clear();
        return true;
    }
    error_ = QStringLiteral("The edited section no longer exists.");
    return false;
}
bool TrackEditController::undo()
{
    if (undo_.isEmpty() || !apply(undo_.last(), true))
        return false;
    redo_.append(undo_.takeLast());
    return true;
}
bool TrackEditController::redo()
{
    if (redo_.isEmpty() || !apply(redo_.last(), false))
        return false;
    undo_.append(redo_.takeLast());
    return true;
}

LooperLane TrackEditController::slice(const LooperLane& lane, TrackFrameRange range)
{
    auto result = lane;
    const qint64 end = endFrame(lane), first = sourceStart(lane);
    range.start = qMax(range.start, lane.startFrame);
    range.end = qMin(range.end, end);
    result.startFrame = range.start;
    result.stopFrame = range.end;
    result.loopStartFrame = first + range.start - lane.startFrame;
    result.loopEndFrame = first + range.end - lane.startFrame;
    result.loopEnabled = false;
    result.fadeInFrames =
        range.start == lane.startFrame ? qMin(lane.fadeInFrames, range.end - range.start) : 0;
    result.fadeOutFrames = range.end == end ? qMin(lane.fadeOutFrames, range.end - range.start) : 0;
    return result;
}
bool TrackEditController::split(int bank, int item, qint64 frame)
{
    if (!validIndex(project_, bank, item))
        return false;
    return change(bank, QStringLiteral("Split clip"),
                  [=](auto& lanes)
                  {
        auto original = lanes[item];
        if (original.itemKind == TrackItemKind::Take || frame <= original.startFrame ||
            frame >= endFrame(original))
            return false;
        lanes[item] = slice(original, {original.startFrame, frame});
        auto right = slice(original, {frame, endFrame(original)});
        right.id = freshId();
        right.trackId = ownerId(original);
        right.itemKind = TrackItemKind::Clip;
        lanes.append(right);
        return true;
    });
}
bool TrackEditController::move(int bank, int item, int target, qint64 frame)
{
    if (!validIndex(project_, bank, item) || !validIndex(project_, bank, target) || frame < 0)
        return false;
    return change(bank, QStringLiteral("Move clip"),
                  [=](auto& lanes)
                  {
        auto value = lanes[item];
        if (value.itemKind == TrackItemKind::Take)
            return false;
        const auto owner = ownerId(lanes[target]);
        const auto length = endFrame(value) - value.startFrame;
        if (owner != ownerId(value) && value.itemKind == TrackItemKind::Track)
        {
            emptyAsset(lanes[item]);
            value.id = freshId();
            value.itemKind = TrackItemKind::Clip;
            value.trackId = owner;
            value.startFrame = frame;
            value.stopFrame = frame + length;
            lanes.append(value);
        }
        else
        {
            value.startFrame = frame;
            value.stopFrame = frame + length;
            if (value.itemKind != TrackItemKind::Track)
                value.trackId = owner;
            lanes[item] = value;
        }
        return true;
    });
}
bool TrackEditController::moveTake(int bank, int item, qint64 delta)
{
    if (!validIndex(project_, bank, item) || delta == 0) return false;
    const auto source = project_.banks()[bank].lanes[item];
    if (source.itemKind != TrackItemKind::Take) return false;
    const auto owner = ownerId(source);
    const bool active = isTakeActive(bank, item);
    return change(bank, QStringLiteral("Move take"), [&](auto& lanes) {
        for (auto& lane : lanes)
        {
            if (ownerId(lane) != owner) continue;
            const bool selected = (lane.itemKind == TrackItemKind::Take &&
                (source.takeNumber > 0 ? lane.takeNumber == source.takeNumber : lane.id == source.id)) ||
                (lane.itemKind == TrackItemKind::Layer && source.takeNumber > 0 && lane.parentTakeNumber == source.takeNumber) ||
                (active && (lane.itemKind == TrackItemKind::Track || lane.itemKind == TrackItemKind::Clip));
            if (!selected || lane.assetHash.isEmpty()) continue;
            if (lane.startFrame + delta < 0 || (delta > 0 && endFrame(lane) >
                (std::numeric_limits<qint64>::max)() - delta)) return false;
            lane.stopFrame = endFrame(lane) + delta;
            lane.startFrame += delta;
        }
        return true;
    });
}
bool TrackEditController::trim(int bank, int item, qint64 start, qint64 first, qint64 last)
{
    if (!validIndex(project_, bank, item) || start < 0 || first < 0 || last <= first)
        return false;
    return change(bank, QStringLiteral("Trim clip"),
                  [=](auto& lanes)
                  {
        auto& l = lanes[item];
        if (last > l.sourceFrames)
            return false;
        l.startFrame = start;
        l.stopFrame = start + last - first;
        l.loopStartFrame = first;
        l.loopEndFrame = last;
        l.loopEnabled = false;
        l.fadeInFrames = qMin(l.fadeInFrames, last - first);
        l.fadeOutFrames = qMin(l.fadeOutFrames, last - first);
        return true;
    });
}
bool TrackEditController::setFades(int bank, int item, qint64 in, qint64 out)
{
    if (!validIndex(project_, bank, item) || in < 0 || out < 0)
        return false;
    return change(bank, QStringLiteral("Fade clip"),
                  [=](auto& lanes)
                  {
        auto& l = lanes[item];
        const auto length = endFrame(l) - l.startFrame;
        if (in > length || out > length)
            return false;
        l.fadeInFrames = in;
        l.fadeOutFrames = out;
        return true;
    });
}
bool TrackEditController::takeOwnsItem(const LooperLane& take, const LooperLane& item)
{
    if (take.itemKind != TrackItemKind::Take || ownerId(take) != ownerId(item)) return false;
    if (item.itemKind == TrackItemKind::Take)
        return take.takeNumber > 0 ? item.takeNumber == take.takeNumber : item.id == take.id;
    if (item.itemKind == TrackItemKind::Layer)
        return take.takeNumber > 0 && (item.parentTakeNumber == take.takeNumber ||
                                      (take.takeNumber == 1 && item.parentTakeNumber == 0));
    if (item.takeNumber > 0) return take.takeNumber > 0 && item.takeNumber == take.takeNumber;
    return !take.assetHash.isEmpty() && item.assetHash == take.assetHash &&
        sourceStart(item) >= sourceStart(take) &&
        sourceStart(item) + endFrame(item) - item.startFrame <= sourceStart(take) + endFrame(take) - take.startFrame;
}

bool TrackEditController::removeWav(int bank, int item, WavRemovalScope scope)
{
    if (!validIndex(project_, bank, item))
        return false;
    const auto target = project_.banks()[bank].lanes[item];
    const auto owner = ownerId(target);
    if (scope == WavRemovalScope::Take && target.itemKind != TrackItemKind::Take)
        return false;
    return change(bank, scope == WavRemovalScope::Track ? QStringLiteral("Clear track audio") :
        scope == WavRemovalScope::Take ? QStringLiteral("Remove take") : QStringLiteral("Remove WAV"),
        [=](auto& lanes) {
            if (scope == WavRemovalScope::Track)
            {
                const int root = findItem(lanes, owner);
                if (root < 0 || lanes[root].itemKind != TrackItemKind::Track) return false;
                emptyAsset(lanes[root]);
                lanes[root].takeNumber = 0;
                lanes.erase(std::remove_if(lanes.begin(), lanes.end(), [&](const auto& lane) {
                    return ownerId(lane) == owner && lane.id != owner;
                }), lanes.end());
            }
            else if (scope == WavRemovalScope::Take) {
                for (auto& lane : lanes)
                    if (lane.itemKind == TrackItemKind::Track && takeOwnsItem(target, lane)) {
                        emptyAsset(lane);
                    }
                lanes.erase(std::remove_if(lanes.begin(), lanes.end(), [&](const auto& lane) {
                    return lane.itemKind != TrackItemKind::Track && takeOwnsItem(target, lane);
                }), lanes.end());
            }
            else if (target.itemKind == TrackItemKind::Track)
                emptyAsset(lanes[item]);
            else lanes.removeAt(item);
            return true;
        });
}
bool TrackEditController::removeClip(int bank, int item)
{
    return removeWav(bank, item, WavRemovalScope::Item);
}
bool TrackEditController::removeTrack(int bank, int track)
{
    if (!validIndex(project_, bank, track))
        return false;
    const auto id = ownerId(project_.banks()[bank].lanes[track]);
    return change(bank, QStringLiteral("Remove track"),
                  [=](auto& lanes)
                  {
        lanes.erase(
            std::remove_if(lanes.begin(), lanes.end(), [&](const auto& l) { return ownerId(l) == id; }),
            lanes.end());
        return true;
    });
}
bool TrackEditController::setMix(int bank, int track, double gain, bool muted, bool solo)
{
    if (!validIndex(project_, bank, track))
        return false;
    const auto id = ownerId(project_.banks()[bank].lanes[track]);
    return change(bank, QStringLiteral("Track mix"),
                  [=](auto& lanes)
                  {
        for (auto& l : lanes)
            if (ownerId(l) == id)
            {
                l.gainDb = gain;
                l.muted = muted;
                l.solo = solo;
            }
        return true;
    });
}
bool TrackEditController::copy(int bank, int item, std::optional<TrackFrameRange> range)
{
    if (!validIndex(project_, bank, item))
        return false;
    clipboard_.clear();
    const auto& source = project_.banks()[bank].lanes[item];
    if (range && range->valid())
    {
        for (const auto& lane : project_.banks()[bank].lanes)
            if (lane.itemKind != TrackItemKind::Take && !lane.assetHash.isEmpty() &&
                endFrame(lane) > range->start && lane.startFrame < range->end)
            {
                auto l = slice(lane, *range);
                l.startFrame -= range->start;
                l.stopFrame -= range->start;
                clipboard_.append(l);
            }
    }
    else if (!source.assetHash.isEmpty())
    {
        auto l = source;
        const auto length = endFrame(l) - l.startFrame;
        l.startFrame = 0;
        l.stopFrame = length;
        clipboard_.append(l);
    }
    return !clipboard_.isEmpty();
}
bool TrackEditController::paste(int bank, int target, qint64 frame)
{
    if (!validIndex(project_, bank, target) || frame < 0 || clipboard_.isEmpty())
        return false;
    const auto targetId = ownerId(project_.banks()[bank].lanes[target]);
    QSet<QString> owners;
    for (const auto& clip : clipboard_)
        owners.insert(ownerId(clip));
    return change(bank, QStringLiteral("Paste clips"),
                  [&](auto& lanes)
                  {
        for (auto l : clipboard_)
        {
            const auto originalOwner = ownerId(l);
            l.id = freshId();
            l.itemKind = TrackItemKind::Clip;
            l.trackId = owners.size() == 1 ? targetId : originalOwner;
            if (findItem(lanes, l.trackId) < 0)
                l.trackId = targetId;
            l.startFrame += frame;
            l.stopFrame += frame;
            lanes.append(l);
        }
        return true;
    });
}
bool TrackEditController::duplicate(int bank, int item)
{
    if (!validIndex(project_, bank, item))
        return false;
    const auto end = endFrame(project_.banks()[bank].lanes[item]);
    return copy(bank, item) && paste(bank, item, end);
}
bool TrackEditController::copyTracks(int bank, const QSet<QString>& tracks)
{
    if (bank < 0 || bank >= project_.banks().size() || tracks.isEmpty())
        return false;
    const auto& lanes = project_.banks()[bank].lanes;
    for (const auto& id : tracks)
    {
        const int row = findItem(lanes, id);
        if (row < 0 || lanes[row].itemKind != TrackItemKind::Track)
            return false;
    }
    QVector<LooperLane> copied;
    qint64 first = (std::numeric_limits<qint64>::max)();
    for (const auto& lane : lanes)
        if (tracks.contains(ownerId(lane)) && looperLaneAudible(lane, lanes) &&
            !lane.assetHash.isEmpty())
        {
            copied.append(lane);
            first = qMin(first, lane.startFrame);
        }
    if (copied.isEmpty())
        return false;
    for (auto& lane : copied)
    {
        const auto end = endFrame(lane);
        lane.startFrame -= first;
        lane.stopFrame = end - first;
    }
    clipboard_ = std::move(copied);
    return true;
}

bool TrackEditController::editTracks(int bank, const QSet<QString>& tracks, GroupEdit edit, qint64 delta)
{
    return change(bank,
                  edit == GroupEdit::Move        ? QStringLiteral("Move selected tracks")
                  : edit == GroupEdit::Duplicate ? QStringLiteral("Duplicate selected tracks")
                                                 : QStringLiteral("Remove selected WAVs"),
                  [&](auto& lanes)
                  {
        if (tracks.isEmpty())
            return false;
        for (const auto& id : tracks)
        {
            const int row = findItem(lanes, id);
            if (row < 0 || lanes[row].itemKind != TrackItemKind::Track)
                return false;
        }
        if (edit == GroupEdit::RemoveWavs)
        {
            for (int i = lanes.size() - 1; i >= 0; --i)
                if (tracks.contains(ownerId(lanes[i])))
                {
                    if (lanes[i].itemKind == TrackItemKind::Track)
                    {
                        emptyAsset(lanes[i]);
                        lanes[i].takeNumber = 0;
                    }
                    else lanes.removeAt(i);
                }
            return true;
        }
        const auto chosen = [&](const LooperLane& lane)
        {
            return tracks.contains(ownerId(lane)) && looperLaneAudible(lane, lanes) &&
                   !lane.assetHash.isEmpty();
        };
        qint64 first = (std::numeric_limits<qint64>::max)(), last = 0;
        for (const auto& lane : lanes)
            if (chosen(lane))
            {
                first = qMin(first, lane.startFrame);
                last = qMax(last, endFrame(lane));
            }
        if (last <= first)
            return false;
        if (edit == GroupEdit::Duplicate)
            delta = last - first;
        if (edit == GroupEdit::Move && delta < -first)
            return false;
        const auto originals = lanes;
        for (const auto& lane : originals)
            if (chosen(lane))
            {
                if (delta > 0 && endFrame(lane) > (std::numeric_limits<qint64>::max)() - delta)
                    return false;
                const int row = findItem(lanes, lane.id);
                auto updated = lane;
                updated.startFrame += delta;
                updated.stopFrame = endFrame(lane) + delta;
                if (edit == GroupEdit::Duplicate)
                {
                    updated.trackId = ownerId(lane);
                    updated.itemKind = TrackItemKind::Clip;
                    updated.id = freshId();
                    lanes.append(updated);
                }
                else
                    lanes[row] = updated;
            }
        return true;
    });
}

bool TrackEditController::duplicateTimeline(int bank, qint64 duration)
{
    if (bank < 0 || bank >= project_.banks().size() || duration <= 0)
        return false;
    return change(bank, QStringLiteral("Duplicate timeline"),
                  [=](auto& lanes)
                  {
        const auto originals = lanes;
        for (auto l : originals)
            if (looperLaneAudible(l, originals) && !l.assetHash.isEmpty())
            {
                const auto length = endFrame(l) - l.startFrame;
                l.trackId = ownerId(l);
                l.id = freshId();
                l.itemKind = TrackItemKind::Clip;
                l.startFrame += duration;
                l.stopFrame = l.startFrame + length;
                lanes.append(l);
            }
        return true;
    });
}
void TrackEditController::eraseRange(QVector<LooperLane>& lanes, const QString& owner, TrackFrameRange range)
{
    const auto original = lanes;
    for (const auto& l : original)
    {
        if (ownerId(l) != owner || l.itemKind == TrackItemKind::Take || l.itemKind == TrackItemKind::Layer ||
            l.assetHash.isEmpty() || endFrame(l) <= range.start || l.startFrame >= range.end)
            continue;
        const int index = findItem(lanes, l.id);
        QVector<LooperLane> pieces;
        if (l.startFrame < range.start)
            pieces.append(slice(l, {l.startFrame, range.start}));
        if (endFrame(l) > range.end)
            pieces.append(slice(l, {range.end, endFrame(l)}));
        if (pieces.isEmpty())
        {
            if (l.itemKind == TrackItemKind::Track)
                emptyAsset(lanes[index]);
            else
                lanes.removeAt(index);
        }
        else
        {
            lanes[index] = pieces.first();
            if (pieces.size() > 1)
            {
                auto right = pieces.last();
                right.id = freshId();
                right.trackId = owner;
                right.itemKind = TrackItemKind::Clip;
                lanes.append(right);
            }
        }
    }
}
bool TrackEditController::comp(int bank, int take, TrackFrameRange range)
{
    if (!validIndex(project_, bank, take) || !range.valid())
        return false;
    const auto source = project_.banks()[bank].lanes[take];
    if (source.itemKind != TrackItemKind::Take)
        return false;
    return change(bank, QStringLiteral("Comp take"),
                  [=](auto& lanes)
                  {
        const TrackFrameRange bounded{qMax(range.start, source.startFrame),
                                      qMin(range.end, endFrame(source))};
        if (!bounded.valid())
            return false;
        const auto alternatives = lanes;
        bool added = false;
        for (const auto& section : alternatives)
        {
            if (section.itemKind != TrackItemKind::Take || ownerId(section) != ownerId(source) ||
                (source.takeNumber > 0 ? section.takeNumber != source.takeNumber : section.id != source.id))
                continue;
            const TrackFrameRange overlap{qMax(range.start, section.startFrame),
                                          qMin(range.end, endFrame(section))};
            if (!overlap.valid())
                continue;
            eraseRange(lanes, ownerId(source), overlap);
            auto clip = slice(section, overlap);
            clip.id = freshId();
            clip.itemKind = TrackItemKind::Clip;
            const qint64 fade = qMin<qint64>(clip.sampleRate / 200, (overlap.end - overlap.start) / 2);
            clip.fadeInFrames = clip.fadeOutFrames = fade;
            lanes.append(clip);
            added = true;
        }
        if (!added)
            return false;
        return true;
    });
}
bool TrackEditController::isTakeActive(int bank, int take) const
{
    if (!validIndex(project_, bank, take))
        return false;
    const auto& lanes = project_.banks()[bank].lanes;
    const auto& source = lanes[take];
    if (source.itemKind != TrackItemKind::Take)
        return false;
    const auto owner = ownerId(source);
    QVector<int> active;
    for (int i = 0; i < lanes.size(); ++i)
        if (ownerId(lanes[i]) == owner && lanes[i].itemKind != TrackItemKind::Take &&
            lanes[i].itemKind != TrackItemKind::Layer && !lanes[i].assetHash.isEmpty())
            active.append(i);
    if (source.assetHash.isEmpty())
    {
        const int root = findItem(lanes, owner);
        return root >= 0 && qMax(1, lanes[root].takeNumber) == source.takeNumber && active.isEmpty() &&
            std::any_of(lanes.cbegin(), lanes.cend(), [&](const auto& lane) {
                return lane.itemKind == TrackItemKind::Layer && ownerId(lane) == owner &&
                    lane.parentTakeNumber == source.takeNumber && !lane.assetHash.isEmpty();
            });
    }
    int sections = 0;
    for (const auto& section : lanes)
    {
        if (section.itemKind != TrackItemKind::Take || ownerId(section) != owner ||
            (source.takeNumber > 0 ? section.takeNumber != source.takeNumber : section.id != source.id))
            continue;
        ++sections;
        const auto match = std::find_if(active.begin(), active.end(),
                                        [&](int i)
                                        {
            const auto& clip = lanes[i];
            return clip.takeNumber == section.takeNumber && clip.assetHash == section.assetHash &&
                   clip.startFrame == section.startFrame && endFrame(clip) == endFrame(section) &&
                   sourceStart(clip) == sourceStart(section) && clip.loopEndFrame == section.loopEndFrame &&
                   clip.loopEnabled == section.loopEnabled && clip.fadeInFrames == section.fadeInFrames &&
                   clip.fadeOutFrames == section.fadeOutFrames;
        });
        if (match == active.end())
            return false;
        active.erase(match);
    }
    return sections > 0 && active.isEmpty();
}

bool TrackEditController::useTake(int bank, int take)
{
    error_.clear();
    if (!validIndex(project_, bank, take))
        return false;
    const auto& current = project_.banks()[bank].lanes;
    const auto source = current[take];
    if (source.itemKind != TrackItemKind::Take || isTakeActive(bank, take))
        return false;
    const auto owner = ownerId(source);
    const int root = findItem(current, owner);
    if (root < 0 || current[root].itemKind != TrackItemKind::Track)
        return false;
    QVector<LooperLane> sections;
    bool retainedActive = false;
    for (int i = 0; i < current.size(); ++i)
    {
        const auto& item = current[i];
        if (item.itemKind != TrackItemKind::Take || ownerId(item) != owner)
            continue;
        retainedActive = retainedActive || isTakeActive(bank, i);
        if (source.takeNumber > 0 ? item.takeNumber != source.takeNumber : item.id != source.id)
            continue;
        if (item.assetHash.isEmpty())
        {
            const bool layered = std::any_of(current.cbegin(), current.cend(), [&](const auto& layer) {
                return layer.itemKind == TrackItemKind::Layer && ownerId(layer) == owner &&
                    layer.parentTakeNumber == item.takeNumber && !layer.assetHash.isEmpty();
            });
            if (layered) { sections.append(item); continue; }
        }
        if (item.assetHash.isEmpty() || item.assetPath.isEmpty() || !item.sampleRateCompatible ||
            item.sampleRate <= 0 || endFrame(item) <= item.startFrame)
        {
            error_ = QStringLiteral("This take contains an unavailable or incompatible WAV.");
            return false;
        }
        sections.append(item);
    }
    if (sections.isEmpty())
        return false;
    for (const auto& layer : current)
        if (layer.itemKind == TrackItemKind::Layer && ownerId(layer) == owner &&
            layer.parentTakeNumber == source.takeNumber &&
            (layer.assetHash.isEmpty() || layer.assetPath.isEmpty() || !layer.sampleRateCompatible))
        {
            error_ = QStringLiteral("This take contains an unavailable or incompatible layer.");
            return false;
        }
    std::stable_sort(sections.begin(), sections.end(),
                     [](const auto& a, const auto& b) { return a.startFrame < b.startFrame; });
    return change(bank, QStringLiteral("Use take"),
                  [&](auto& lanes)
                  {
        retainLayerPerformance(lanes, owner);
        const auto original = lanes;
        const auto track = original[root];
        // Keep an edited/comped performance as a complete alternative before replacing it.
        if (!retainedActive)
        {
            int number = 0;
            for (const auto& item : original)
                if (ownerId(item) == owner && item.itemKind != TrackItemKind::Layer)
                    number = qMax(number, item.takeNumber);
            for (auto item : original)
                if (ownerId(item) == owner && item.itemKind != TrackItemKind::Take &&
                    item.itemKind != TrackItemKind::Layer && !item.assetHash.isEmpty())
                {
                    item.id = freshId();
                    item.trackId = owner;
                    item.itemKind = TrackItemKind::Take;
                    item.takeNumber = number + 1;
                    lanes.append(item);
                }
        }
        for (int i = lanes.size() - 1; i >= 0; --i)
            if (ownerId(lanes[i]) == owner && lanes[i].itemKind == TrackItemKind::Clip)
                lanes.removeAt(i);
        const int anchor = findItem(lanes, owner);
        for (int i = 0; i < sections.size(); ++i)
        {
            auto clip = sections[i];
            if (i == 0)
            {
                clip.id = owner;
                clip.trackId.clear();
                clip.itemKind = TrackItemKind::Track;
                clip.name = track.name;
                clip.gainDb = track.gainDb;
                clip.muted = track.muted;
                clip.solo = track.solo;
                clip.localOnly = track.localOnly;
                // Empty tracks use the first performance implicitly. Asset-only
                // contribution batches do not change an empty root's metadata.
                if (clip.assetHash.isEmpty() && clip.takeNumber == 1) clip.takeNumber = 0;
                lanes[anchor] = clip;
            }
            else
            {
                clip.id = freshId();
                clip.trackId = owner;
                clip.itemKind = TrackItemKind::Clip;
                lanes.append(clip);
            }
        }
        return true;
    });
}

int TrackEditController::workingTakeNumber(int bank, int item) const noexcept
{
    if (!validIndex(project_, bank, item))
        return 0;
    const auto owner = ownerId(project_.banks()[bank].lanes[item]);
    int active = 0, latest = 0;
    for (const auto& lane : project_.banks()[bank].lanes)
    {
        if (ownerId(lane) != owner || lane.itemKind == TrackItemKind::Layer)
            continue;
        latest = qMax(latest, lane.takeNumber);
        if (lane.itemKind != TrackItemKind::Take && !lane.assetHash.isEmpty())
            active = qMax(active, lane.takeNumber);
    }
    return active > 0 ? active : latest;
}

bool TrackEditController::attachPass(int bank, const QString& owner, LooperLane pass, TrackRecordMode mode,
                                     int targetTake, bool promote)
{
    return change(bank,
                  mode == TrackRecordMode::Overdub       ? QStringLiteral("Overdub layer")
                  : mode == TrackRecordMode::ReplaceTake ? QStringLiteral("Replace take")
                                                         : QStringLiteral("New take"),
                  [&](auto& lanes)
                  {
        const int anchor = findItem(lanes, owner);
        if (anchor < 0 || lanes[anchor].itemKind != TrackItemKind::Track)
            return false;
        if (mode != TrackRecordMode::Overdub) retainLayerPerformance(lanes, owner);
        const auto track = lanes[anchor];
        const TrackFrameRange range{pass.startFrame, endFrame(pass)};
        if (!range.valid())
            return false;
        pass.trackId = owner;
        pass.name = track.name;
        pass.gainDb = track.gainDb;
        pass.muted = track.muted;
        pass.solo = track.solo;
        if (mode == TrackRecordMode::Overdub)
        {
            int layer = 0;
            for (const auto& lane : lanes)
                if (ownerId(lane) == owner && lane.itemKind == TrackItemKind::Layer)
                    layer = qMax(layer, lane.takeNumber);
            pass.id = freshId();
            pass.itemKind = TrackItemKind::Layer;
            pass.takeNumber = layer + 1;
            pass.parentTakeNumber = qMax(1, track.takeNumber);
            lastRecordedItemId_ = pass.id;
            lanes.append(pass);
            return true;
        }
        int number = 0;
        for (const auto& lane : lanes)
            if (ownerId(lane) == owner && lane.itemKind != TrackItemKind::Layer)
                number = qMax(number, lane.takeNumber);
        // Retain each source section of the current performance, including comped pieces.
        const auto active = lanes;
        for (const auto& lane : active)
        {
            if (ownerId(lane) != owner || lane.itemKind == TrackItemKind::Take ||
                lane.itemKind == TrackItemKind::Layer || lane.assetHash.isEmpty())
                continue;
            const bool exists = std::any_of(lanes.begin(), lanes.end(),
                                            [&](const auto& take)
                                            {
                return take.itemKind == TrackItemKind::Take && ownerId(take) == owner &&
                       take.assetHash == lane.assetHash && sourceStart(take) <= sourceStart(lane) &&
                       sourceStart(take) + endFrame(take) - take.startFrame >=
                           sourceStart(lane) + endFrame(lane) - lane.startFrame;
            });
            if (exists)
                continue;
            auto take = lane;
            take.takeNumber = lane.takeNumber > 0 ? lane.takeNumber : ++number;
            take.id = freshId();
            take.itemKind = TrackItemKind::Take;
            take.trackId = owner;
            const int row = findItem(lanes, lane.id);
            lanes[row].takeNumber = take.takeNumber;
            lanes.append(take);
        }
        number = qMax(number, 0);
        const int takeNumber = mode == TrackRecordMode::NewTake ? number + 1
                               : targetTake > 0                 ? targetTake
                                                                : qMax(1, number);
        if (mode == TrackRecordMode::ReplaceTake && targetTake > 0)
        {
            const bool found = std::any_of(lanes.begin(), lanes.end(),
                                           [&](const auto& lane) {
                return ownerId(lane) == owner && lane.itemKind == TrackItemKind::Take &&
                       lane.takeNumber == targetTake;
            });
            if (!found)
                return false;
        }
        pass.takeNumber = takeNumber;
        const auto prior = lanes;
        // Replace only visited sections of the selected take; preserve its untouched tail.
        if (mode == TrackRecordMode::ReplaceTake)
        {
            for (const auto& lane : prior)
            {
                if (ownerId(lane) != owner || lane.itemKind != TrackItemKind::Take ||
                    lane.takeNumber != takeNumber || lane.startFrame >= range.end ||
                    endFrame(lane) <= range.start)
                    continue;
                const int row = findItem(lanes, lane.id);
                lanes.removeAt(row);
                if (lane.startFrame < range.start)
                {
                    auto left = slice(lane, {lane.startFrame, range.start});
                    left.id = freshId();
                    lanes.append(left);
                }
                if (endFrame(lane) > range.end)
                {
                    auto right = slice(lane, {range.end, endFrame(lane)});
                    right.id = freshId();
                    lanes.append(right);
                }
            }
        }
        auto retained = pass;
        retained.id = freshId();
        retained.itemKind = TrackItemKind::Take;
        lanes.append(retained);
        QVector<TrackFrameRange> destinations;
        if (promote)
        {
            if (mode == TrackRecordMode::NewTake)
                destinations.append(range);
            else
            {
                bool hasBase = false;
                for (const auto& lane : prior)
                {
                    if (ownerId(lane) != owner || lane.itemKind == TrackItemKind::Take ||
                        lane.itemKind == TrackItemKind::Layer || lane.assetHash.isEmpty())
                        continue;
                    hasBase = true;
                    if (lane.takeNumber == takeNumber)
                    {
                        const TrackFrameRange overlap{qMax(range.start, lane.startFrame),
                                                      qMin(range.end, endFrame(lane))};
                        if (overlap.valid())
                            destinations.append(overlap);
                    }
                }
                if (!hasBase)
                    destinations.append(range);
            }
        }
        lastRecordedItemId_ = retained.id;
        for (const auto destination : destinations)
        {
            eraseRange(lanes, owner, destination);
            auto clip = slice(pass, destination);
            clip.id = freshId();
            clip.itemKind = TrackItemKind::Clip;
            const int row = findItem(lanes, owner);
            const bool hasClip = std::any_of(lanes.begin(), lanes.end(),
                                             [&](const auto& lane) {
                return ownerId(lane) == owner && lane.itemKind == TrackItemKind::Clip &&
                       !lane.assetHash.isEmpty();
            });
            if (lanes[row].assetHash.isEmpty() && !hasClip)
            {
                clip.id = owner;
                clip.trackId.clear();
                clip.itemKind = TrackItemKind::Track;
                lanes[row] = clip;
            }
            else
                lanes.append(clip);
            lastRecordedItemId_ = clip.id;
        }
        const int currentRoot = findItem(lanes, owner);
        const auto& audible = lanes[currentRoot];
        int retainedCount = 0;
        for (const auto& item : lanes)
            if (ownerId(item) == owner && item.itemKind == TrackItemKind::Take)
                ++retainedCount;
        if (retainedCount == 1 && audible.assetHash == retained.assetHash &&
            audible.startFrame == retained.startFrame && endFrame(audible) == endFrame(retained) &&
            sourceStart(audible) == sourceStart(retained))
        {
            const int duplicate = findItem(lanes, retained.id);
            if (duplicate >= 0)
                lanes.removeAt(duplicate);
        }
        return true;
    });
}

bool TrackEditController::attachRecordingPasses(int bank, int track, LooperLane recording,
                                                const TrackRecordingPlan& plan)
{
    if (!validIndex(project_, bank, track) || recording.sourceFrames <= 0 || plan.firstFrame < 0 ||
        (plan.looping() &&
         (plan.loopStart < 0 || plan.firstFrame < plan.loopStart || plan.firstFrame >= plan.loopEnd)) ||
        (plan.punching() && plan.looping() &&
         (plan.punchStart < plan.loopStart || plan.punchEnd > plan.loopEnd)))
        return false;
    const auto owner = ownerId(project_.banks()[bank].lanes[track]);
    LooperProject stagedProject = project_;
    TrackEditController staged(stagedProject);
    const qint64 period = plan.looping() ? plan.loopEnd - plan.loopStart : recording.sourceFrames;
    const qint64 firstRemaining = plan.looping() ? plan.loopEnd - plan.firstFrame : recording.sourceFrames;
    const bool completeExists =
        plan.looping() &&
        recording.sourceFrames >= (plan.firstFrame == plan.loopStart ? period : firstRemaining + period);
    qint64 offset = 0;
    while (offset < recording.sourceFrames)
    {
        const qint64 start = plan.looping()
                                 ? plan.loopStart + (plan.firstFrame - plan.loopStart + offset) % period
                                 : plan.firstFrame;
        const qint64 count = qMin(recording.sourceFrames - offset,
                                  plan.looping() ? plan.loopEnd - start : recording.sourceFrames);
        const TrackFrameRange window{plan.punching() ? qMax(start, plan.punchStart) : start,
                                     plan.punching() ? qMin(start + count, plan.punchEnd) : start + count};
        if (window.valid())
        {
            auto pass = recording;
            pass.startFrame = window.start;
            pass.stopFrame = window.end;
            pass.loopStartFrame = offset + window.start - start;
            pass.loopEndFrame = pass.loopStartFrame + window.end - window.start;
            pass.loopEnabled = false;
            pass.fadeInFrames = pass.fadeOutFrames = 0;
            const bool complete = start == plan.loopStart && count == period;
            const bool promote = plan.mode != TrackRecordMode::NewTake || complete || !completeExists;
            if (!staged.attachPass(bank, owner, pass, plan.mode, plan.replaceTake, promote))
            {
                error_ = staged.error();
                return false;
            }
        }
        offset += count;
    }
    if (staged.undo_.isEmpty())
        return false;
    project_ = std::move(stagedProject);
    for (auto& edit : staged.undo_)
    {
        undo_.append(std::move(edit));
        if (undo_.size() > historyLimit())
            undo_.removeFirst();
    }
    redo_.clear();
    error_.clear();
    lastRecordedItemId_ = staged.lastRecordedItemId_;
    return true;
}

bool TrackEditController::attachRecording(int bank, int track, LooperLane recording,
                                          std::optional<TrackFrameRange> punch, bool includesPreroll)
{
    if (!validIndex(project_, bank, track))
        return false;
    const auto owner = ownerId(project_.banks()[bank].lanes[track]);
    QString recordedItemId = owner;
    const bool attached = change(bank, QStringLiteral("Record new take"),
                                 [&](auto& lanes)
                                 {
        const int anchor = findItem(lanes, owner);
        if (anchor < 0)
            return false;
        retainLayerPerformance(lanes, owner);
        int number = 0;
        bool hadAudio = false;
        for (const auto& l : lanes)
            if (ownerId(l) == owner)
            {
                if (l.itemKind != TrackItemKind::Layer) number = qMax(number, l.takeNumber);
                hadAudio = hadAudio || !l.assetHash.isEmpty();
            }
        const auto active = lanes;
        // Archive each active source once. These are regular assets, included
        // in project save/load and mesh transfer, but never in the audible mix.
        for (auto l : active)
            if (ownerId(l) == owner && l.itemKind != TrackItemKind::Take && l.itemKind != TrackItemKind::Layer && !l.assetHash.isEmpty())
            {
                const bool retained = std::any_of(lanes.cbegin(), lanes.cend(),
                                                  [&](const auto& t) {
                    return t.itemKind == TrackItemKind::Take && ownerId(t) == owner &&
                           t.assetHash == l.assetHash;
                });
                if (!retained)
                {
                    l.startFrame = qMax<qint64>(0, l.startFrame - sourceStart(l));
                    l.stopFrame = -1;
                    l.loopStartFrame = l.loopEndFrame = -1;
                    l.fadeInFrames = l.fadeOutFrames = 0;
                    l.loopEnabled = false;
                    l.id = freshId();
                    l.trackId = owner;
                    l.itemKind = TrackItemKind::Take;
                    l.takeNumber = l.takeNumber > 0 ? l.takeNumber : ++number;
                    lanes.append(l);
                }
            }
        recording.trackId = owner;
        recording.id = freshId();
        recording.itemKind = TrackItemKind::Take;
        recording.takeNumber = ++number;
        recording.startFrame = punch && punch->valid() && !includesPreroll ? punch->start : 0;
        recording.stopFrame = -1;
        recording.loopStartFrame = recording.loopEndFrame = -1;
        recording.fadeInFrames = recording.fadeOutFrames = 0;
        recording.loopEnabled = false;
        if (hadAudio || punch)
            lanes.append(recording);
        if (punch && punch->valid())
        {
            TrackFrameRange range{punch->start, qMin(punch->end, endFrame(recording))};
            if (!range.valid())
                return false;
            eraseRange(lanes, owner, range);
            auto clip = slice(recording, range);
            clip.id = freshId();
            recordedItemId = clip.id;
            clip.itemKind = TrackItemKind::Clip;
            clip.fadeInFrames = clip.fadeOutFrames =
                qMin<qint64>(recording.sampleRate / 200, (range.end - range.start) / 2);
            lanes.append(clip);
        }
        else
        {
            for (int i = lanes.size() - 1; i >= 0; --i)
                if (lanes[i].itemKind == TrackItemKind::Clip && ownerId(lanes[i]) == owner)
                    lanes.removeAt(i);
            const int index = findItem(lanes, owner);
            auto root = recording;
            root.id = owner;
            root.itemKind = TrackItemKind::Track;
            root.trackId.clear();
            root.name = lanes[index].name;
            root.gainDb = lanes[index].gainDb;
            root.muted = lanes[index].muted;
            root.solo = lanes[index].solo;
            lanes[index] = root;
        }
        return true;
    });
    if (attached)
        lastRecordedItemId_ = recordedItemId;
    return attached;
}

bool TrackEditController::addTrack(int bank, LooperLane track)
{
    auto staged = project_;
    track.itemKind = TrackItemKind::Track;
    track.trackId.clear();
    if (track.originKind == QStringLiteral("recorded"))
        track.takeNumber = 1;
    if (!staged.appendLane(bank, std::move(track)))
        return false;
    return change(bank, QStringLiteral("Add track"),
                  [&](auto& lanes)
                  {
        lanes = staged.banks()[bank].lanes;
        return true;
    });
}
bool TrackEditController::replaceAsset(int bank, int item, LooperLane asset)
{
    if (!validIndex(project_, bank, item))
        return false;
    return change(bank, QStringLiteral("Replace WAV"),
                  [&](auto& lanes)
                  {
        asset.id = lanes[item].id;
        asset.itemKind = lanes[item].itemKind;
        asset.trackId = lanes[item].trackId;
        asset.takeNumber = 0;
        asset.fadeInFrames = asset.fadeOutFrames = 0;
        lanes[item] = asset;
        return true;
    });
}
bool TrackEditController::rename(int bank, int item, const QString& name)
{
    if (!validIndex(project_, bank, item) || name.trimmed().isEmpty())
        return false;
    return change(bank, QStringLiteral("Rename track"),
                  [&](auto& lanes)
                  {
        lanes[item].name = name.trimmed();
        return true;
    });
}
