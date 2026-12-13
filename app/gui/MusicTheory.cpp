#include "MusicTheory.hpp"
#include "../ChordVocabulary.hpp"

#include <QHash>

#include <array>
#include <cmath>

namespace jam2::practice {
namespace {

int pitchClass(const QString& root)
{
    static const QHash<QString, int> values{
        {QStringLiteral("C"), 0}, {QStringLiteral("B#"), 0},
        {QStringLiteral("C#"), 1}, {QStringLiteral("Db"), 1},
        {QStringLiteral("D"), 2}, {QStringLiteral("D#"), 3},
        {QStringLiteral("Eb"), 3}, {QStringLiteral("E"), 4},
        {QStringLiteral("Fb"), 4}, {QStringLiteral("E#"), 5},
        {QStringLiteral("F"), 5}, {QStringLiteral("F#"), 6},
        {QStringLiteral("Gb"), 6}, {QStringLiteral("G"), 7},
        {QStringLiteral("G#"), 8}, {QStringLiteral("Ab"), 8},
        {QStringLiteral("A"), 9}, {QStringLiteral("A#"), 10},
        {QStringLiteral("Bb"), 10}, {QStringLiteral("B"), 11},
        {QStringLiteral("Cb"), 11},
    };
    return values.value(root, -1);
}

QString diatonicNoteName(int pitchClassValue, QChar letter)
{
    static const QString letters = QStringLiteral("CDEFGAB");
    static constexpr std::array<int, 7> naturalPitchClasses{
        0, 2, 4, 5, 7, 9, 11};
    const int letterIndex = letters.indexOf(letter);
    if (letterIndex < 0) return {};
    const int normalized = ((pitchClassValue % 12) + 12) % 12;
    int accidental = normalized - naturalPitchClasses.at(letterIndex);
    if (accidental > 6) accidental -= 12;
    if (accidental < -6) accidental += 12;
    if (std::abs(accidental) > 2) return {};
    QString result(letter);
    if (accidental < 0)
        result += QString(-accidental, QLatin1Char('b'));
    else if (accidental > 0)
        result += QString(accidental, QLatin1Char('#'));
    return result;
}

} // namespace

ParsedChord parseChord(const QString& symbol)
{
    const QString text = symbol.trimmed();
    if (text == QStringLiteral("-")) {
        ParsedChord chord;
        chord.rest = true;
        chord.valid = true;
        return chord;
    }
    if (text.isEmpty() || text.size() > 20 ||
        text.at(0) < QLatin1Char('A') || text.at(0) > QLatin1Char('G')) {
        return {};
    }
    const auto symbolBytes = text.toStdString();
    const auto separator = harmony::bassSeparator(symbolBytes);
    const int slash = separator == std::string::npos ? -1 : static_cast<int>(separator);
    const QString chordText = slash >= 0 ? text.left(slash) : text;
    const QString bassText = slash >= 0 ? text.mid(slash + 1) : QString();
    if (slash >= 0 &&
        (bassText.isEmpty() || bassText.size() > 2 ||
         bassText.at(0) < QLatin1Char('A') || bassText.at(0) > QLatin1Char('G'))) {
        return {};
    }
    const int rootLength = static_cast<int>(harmony::rootLength(symbolBytes));
    ParsedChord chord;
    chord.root = pitchClass(chordText.left(rootLength));
    chord.bass = slash >= 0 ? pitchClass(bassText) : -1;
    chord.rootName = chordText.left(rootLength);
    chord.bassName = bassText;
    chord.suffix = chordText.mid(rootLength);
    if (const auto* quality = harmony::quality(chord.suffix.trimmed().toLower().toStdString()))
        chord.intervals = QVector<int>(quality->semitones.begin(), quality->semitones.end());
    chord.valid = chord.root >= 0 && (slash < 0 || chord.bass >= 0) &&
        !chord.intervals.isEmpty();
    return chord;
}

QString noteName(int pitchClassValue, bool preferFlats)
{
    static const QStringList sharps{
        QStringLiteral("C"), QStringLiteral("C#"), QStringLiteral("D"), QStringLiteral("D#"),
        QStringLiteral("E"), QStringLiteral("F"), QStringLiteral("F#"), QStringLiteral("G"),
        QStringLiteral("G#"), QStringLiteral("A"), QStringLiteral("A#"), QStringLiteral("B")};
    static const QStringList flats{
        QStringLiteral("C"), QStringLiteral("Db"), QStringLiteral("D"), QStringLiteral("Eb"),
        QStringLiteral("E"), QStringLiteral("F"), QStringLiteral("Gb"), QStringLiteral("G"),
        QStringLiteral("Ab"), QStringLiteral("A"), QStringLiteral("Bb"), QStringLiteral("B")};
    const int normalized = ((pitchClassValue % 12) + 12) % 12;
    return (preferFlats ? flats : sharps).at(normalized);
}

QString chordSymbol(int root, const QString& suffix, bool preferFlats)
{
    return noteName(root, preferFlats) + suffix;
}

QString chordToneNames(const QString& symbol)
{
    const ParsedChord chord = parseChord(symbol);
    if (!chord.valid || chord.rest) {
        return {};
    }
    QStringList names;
    if (chord.bass >= 0) {
        names.push_back(chord.bassName);
    }
    const auto* quality = harmony::quality(chord.suffix.trimmed().toLower().toStdString());
    if (!quality) return {};
    static const QString letters = QStringLiteral("CDEFGAB");
    const int rootLetter = letters.indexOf(chord.rootName.front());
    for (int index = 0; index < chord.intervals.size(); ++index) {
        const int degree = quality->degrees.begin()[index];
        const QChar letter = letters.at(
            (rootLetter + degree - 1) % letters.size());
        QString name = diatonicNoteName(
            chord.root + chord.intervals.at(index), letter);
        if (name.isEmpty()) {
            name = noteName(
                chord.root + chord.intervals.at(index),
                chord.rootName.contains(QLatin1Char('b')));
        }
        if (!names.contains(name)) names.push_back(name);
    }
    return names.join(QStringLiteral(" "));
}

std::optional<int> parseMidiNote(const QString& note)
{
    const QString text = note.trimmed();
    if (text.size() < 2 || text.size() > 5 ||
        text.at(0) < QLatin1Char('A') || text.at(0) > QLatin1Char('G')) {
        return std::nullopt;
    }
    int rootLength = 1;
    if (text.size() > 1 &&
        (text.at(1) == QLatin1Char('#') || text.at(1) == QLatin1Char('b'))) {
        rootLength = 2;
    }
    const int root = pitchClass(text.left(rootLength));
    bool octaveOk = false;
    const int octave = text.mid(rootLength).toInt(&octaveOk);
    if (root < 0 || !octaveOk) return std::nullopt;
    const int midi = (octave + 1) * 12 + root;
    if (midi < 0 || midi > 127) return std::nullopt;
    return midi;
}

double midiFrequency(int midiNote)
{
    return 440.0 * std::pow(2.0, (static_cast<double>(midiNote) - 69.0) / 12.0);
}

} // namespace jam2::practice
