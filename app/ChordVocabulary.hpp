#pragma once

#include <array>
#include <initializer_list>
#include <string_view>

namespace jam2::harmony {

inline constexpr int kRecognitionRevision = 4;

// Semitones drive rendering and pitch-class evidence. Degrees keep the
// spelling of, for example, a raised ninth distinct from a minor third.
struct Tones {
    std::array<int,7> notes{};
    std::size_t count = 0;

    constexpr Tones(std::initializer_list<int> values) {
        for (int value : values) notes[count++] = value;
    }
    constexpr const int* begin() const { return notes.data(); }
    constexpr const int* end() const { return begin()+count; }
    constexpr std::size_t size() const { return count; }
};

struct Quality {
    std::string_view suffix;
    Tones semitones;
    Tones degrees;
};

inline constexpr Quality qualities[] = {
    {"", {0,4,7}, {1,3,5}},
    {"m", {0,3,7}, {1,3,5}},
    {"5", {0,7}, {1,5}},
    {"sus2", {0,2,7}, {1,2,5}},
    {"sus4", {0,5,7}, {1,4,5}},
    {"7sus4", {0,5,7,10}, {1,4,5,7}},
    {"9sus4", {0,5,7,10,14}, {1,4,5,7,9}},
    {"13sus4", {0,5,7,10,14,21}, {1,4,5,7,9,13}},
    {"dim", {0,3,6}, {1,3,5}},
    {"aug", {0,4,8}, {1,3,5}},
    {"6", {0,4,7,9}, {1,3,5,6}},
    {"m6", {0,3,7,9}, {1,3,5,6}},
    {"6/9", {0,4,7,9,14}, {1,3,5,6,9}},
    {"m6/9", {0,3,7,9,14}, {1,3,5,6,9}},
    {"7", {0,4,7,10}, {1,3,5,7}},
    {"maj7", {0,4,7,11}, {1,3,5,7}},
    {"m7", {0,3,7,10}, {1,3,5,7}},
    {"mMaj7", {0,3,7,11}, {1,3,5,7}},
    {"m7b5", {0,3,6,10}, {1,3,5,7}},
    {"dim7", {0,3,6,9}, {1,3,5,7}},
    {"add9", {0,4,7,14}, {1,3,5,9}},
    {"madd9", {0,3,7,14}, {1,3,5,9}},
    {"add11", {0,4,7,17}, {1,3,5,11}},
    {"madd11", {0,3,7,17}, {1,3,5,11}},
    {"9", {0,4,7,10,14}, {1,3,5,7,9}},
    {"maj9", {0,4,7,11,14}, {1,3,5,7,9}},
    {"m9", {0,3,7,10,14}, {1,3,5,7,9}},
    {"mMaj9", {0,3,7,11,14}, {1,3,5,7,9}},
    {"11", {0,4,7,10,14,17}, {1,3,5,7,9,11}},
    {"m11", {0,3,7,10,14,17}, {1,3,5,7,9,11}},
    {"13", {0,4,7,10,14,21}, {1,3,5,7,9,13}},
    {"maj13", {0,4,7,11,14,21}, {1,3,5,7,9,13}},
    {"m13", {0,3,7,10,14,17,21}, {1,3,5,7,9,11,13}},
    {"7b5", {0,4,6,10}, {1,3,5,7}},
    {"7#5", {0,4,8,10}, {1,3,5,7}},
    {"7b9", {0,4,7,10,13}, {1,3,5,7,9}},
    {"7#9", {0,4,7,10,15}, {1,3,5,7,9}},
    {"7#11", {0,4,7,10,18}, {1,3,5,7,11}},
    {"7b13", {0,4,7,10,20}, {1,3,5,7,13}},
    {"7(b9,#11)", {0,4,7,10,13,18}, {1,3,5,7,9,11}},
    {"alt", {0,4,10,13,18,20}, {1,3,7,9,11,13}},
    {"#11", {0,4,7,18}, {1,3,5,11}},
    {"maj7#11", {0,4,7,11,18}, {1,3,5,7,11}},
    {"maj9#11", {0,4,7,11,14,18}, {1,3,5,7,9,11}},
    {"maj7(no5)", {0,4,11}, {1,3,7}},
    {"7(no5)", {0,4,10}, {1,3,7}},
    {"m7(no5)", {0,3,10}, {1,3,7}},
};

inline constexpr const Quality* quality(std::string_view lower)
{
    struct Alias { std::string_view from, to; };
    constexpr Alias aliases[] = {
        {"maj",""}, {"major",""}, {"min","m"}, {"minor","m"}, {"-","m"},
        {"+","aug"}, {"power","5"}, {"(no3)","5"}, {"(1,5)","5"}, {"sus","sus4"},
        {"dom7","7"}, {"ma7","maj7"}, {"min7","m7"}, {"hdim7","m7b5"},
        {"min7b5","m7b5"}, {"min6","m6"}, {"maj6","6"}, {"min9","m9"},
        {"min11","m11"}, {"min13","m13"}, {"minadd9","madd9"}, {"add#11","#11"},
        {"maj(9)","add9"}, {"min(9)","madd9"}, {"7(#9)","7#9"}, {"7(b9)","7b9"},
        {"7(#11)","7#11"}, {"7(b13)","7b13"}, {"69","6/9"}, {"m69","m6/9"},
        {"mmaj7","mMaj7"}, {"minmaj7","mMaj7"}, {"mmaj9","mMaj9"}, {"minmaj9","mMaj9"},
        {"(1,b3,5,b7)","m7"}, {"(1,3,5,b7)","7"}, {"(1,b3,b5,b7)","m7b5"}
    };
    for (const auto& [from, to] : aliases)
        if (lower == from) { lower = to; break; }
    for (const auto& q : qualities)
        if (lower == q.suffix) return &q;
    return nullptr;
}

// A slash in 6/9 belongs to the quality. A following slash names the bass.
inline constexpr std::size_t bassSeparator(std::string_view symbol)
{
    const auto pos = symbol.find('/');
    if (pos != std::string_view::npos && pos > 0 && symbol.substr(pos-1,3) == "6/9" &&
        (pos+2 == symbol.size() || symbol[pos+2] == '/'))
        return symbol.find('/',pos+2);
    return pos;
}

inline constexpr std::size_t rootLength(std::string_view chord)
{
    // Preserve Jam2's existing C#11 (C with a raised 11th). Jiang spells
    // the dominant eleventh on the next semitone Db11.
    return chord.size() > 1 && (chord[1] == '#' || chord[1] == 'b') &&
        chord.substr(1, bassSeparator(chord)-1) != "#11" ? 2 : 1;
}

} // namespace jam2::harmony
