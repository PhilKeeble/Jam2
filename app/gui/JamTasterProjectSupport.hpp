#pragma once

#include <QJsonObject>
#include <QVector>
#include <QString>

class BeatGridModel;

namespace jam2::gui {

struct FoundChord {
    double start, end;
    QString label;
};

struct FoundChords {
    QVector<FoundChord> events;
    QString sourceHash;
    QString convertedSong;
};

// Apply to the original exported section IDs when present. Otherwise
// place the WAV from zero on the active section's existing clock.
bool applyFoundChords(BeatGridModel& model, const FoundChords& found,
    int active, const QVector<double>& activeBeatTimes, QString& error);

bool appendJamTasterReferenceSection(
    QJsonObject& song,
    QJsonObject lane,
    QString& error);

} // namespace jam2::gui
