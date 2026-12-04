#pragma once

#include <array>

namespace jam2::practice {

// Original two-bar backbones, written in the meter's own units. The normal
// production drummer supplies phrase development, fills and expressive events.
// These definitions select existing profile kits; they contain no sound edits.
struct LibraryGrooveBar {
    const char* kick = "";
    const char* snare = "";
    const char* closedHat = "";
    const char* ride = "";
    const char* crossStick = "";
};

struct LibraryGrooveDefinition {
    const char* id;
    const char* name;
    const char* profileId;
    const char* meterId;
    int bpm;
    int division;
    int swingPercent;
    LibraryGrooveBar first;
    LibraryGrooveBar second;
    const char* intent;
};

inline constexpr std::array<LibraryGrooveDefinition, 12> kMeterLibraryGrooves{{
    {"library-pop-ballad-6-8", "Pop Ballad — 6/8", "pop_loop", "6-8", 72, 1, 50,
        {"a.....", "...a..", "xgxgxg"}, {"a....x", "...a..", "xgxgxx"},
        "Two broad dotted-quarter pulses; the second carries the backbeat, with a restrained pickup into the next bar."},
    {"library-rock-sway-6-8", "Rock Sway — 6/8", "rock_riff_modal", "6-8", 84, 1, 50,
        {"a.x...", "...a..", "xxxxxx"}, {"a.x..x", "...a..", "xxxxxx"},
        "An even eighth-note timekeeper supports the two-pulse rock sway and a kick answer before the return."},
    {"library-country-ballad-6-8", "Country Ballad — 6/8", "country_contemporary", "6-8", 66, 1, 50,
        {"a.....", "", "x.xx.x", "", "...x.."}, {"a....x", "", "x.xx.x", "", "...x.."},
        "A light side-stick on the second dotted-quarter pulse leaves space for a country vocal phrase."},
    {"library-country-waltz-3-4", "Country Waltz — 3/4", "country_honky_tonk", "3-4", 102, 2, 50,
        {"a.....", "", "x.x.x.", "", "..x.x."}, {"a....g", "", "x.x.x.", "", "..x.x."},
        "Bass drum on one and light side-stick on two and three; the offbeat pickup stays subordinate to the waltz."},
    {"library-jazz-waltz-3-4", "Jazz Waltz — 3/4", "jazz_swing_standards", "3-4", 132, 3, 67,
        {"x........", "....g....", "", "x..x.xx.."}, {"x........", "..g.....g", "", "x..x.xx.x"},
        "A three-beat ride phrase with a late skip, feathered bass drum and quiet snare replies; the ride returns to one."},
    {"library-slow-blues-12-8", "Slow Blues — 12/8", "blues_dominant", "12-8", 62, 1, 50,
        {"a.....x.....", "...a.....a..", "xgxxgxxgxxgx"}, {"a....xx.....", "...a.....a..", "xgxxgxxgxxgx"},
        "Four rolling triplet pulses, with kick on one and three and snare on two and four; no extra shuffle is applied."},
    {"library-soul-ballad-12-8", "Soul Ballad — 12/8", "soul_classic_motown", "12-8", 74, 1, 50,
        {"a.....x.....", "...a.....a..", "x.xx.xx.xx.x"}, {"a....xx.....", "...a.....a..", "x.xx.xx.xx.x"},
        "A firm two-and-four backbeat over four compound pulses, with an anticipatory kick into the third pulse."},
    {"library-rnb-pocket-12-8", "R&B Pocket — 12/8", "rnb_contemporary_neosoul", "12-8", 60, 1, 50,
        {"a........x..", "......a.....", "x..x..x..x.."}, {"a....x......", "......a...g.", "x..x..x..x.."},
        "Sparse pulse hats and a broad half-time backbeat leave room around the kick; the snare reply is a ghost."},
    {"library-modal-pocket-5-4", "Modal Pocket — 5/4 (3+2)", "modal_groove", "5-4", 100, 2, 50,
        {"a.....x...", "....x...x.", "x.x.x.x.x."}, {"a....gx...", "....x...x.", "x.x.x.x.x."},
        "A spacious three-plus-two cycle; kick marks the group starts and the final snare points back to one."},
    {"library-fusion-drive-5-4", "Fusion Drive — 5/4 (3+2)", "jazz_fusion", "5-4", 120, 2, 50,
        {"a..x..x...", "..a.....a.", "xgxgxgxgxg"}, {"a...x.x..x", "..a....ga.", "xgxgxgxgxg"},
        "Straight eighths connect a three-plus-two phrase, with syncopated kick answers and a stable fifth-beat backbeat."},
    {"library-rock-riff-7-8", "Rock Riff — 7/8 (3+2+2)", "rock_riff_modal", "7-8", 196, 2, 50,
        {"a.....x...x...", "......a.....a.", "x.x.x.x.x.x.x."}, {"a..x..x...x..x", "......a.....a.", "x.x.x.x.x.x.x."},
        "Kick outlines three-plus-two-plus-two eighths; two snare anchors and a short pickup make the shortened bar clear."},
    {"library-progressive-metal-7-8", "Progressive Metal — 7/8 (3+2+2)", "metal_modern_progressive", "7-8", 224, 2, 50,
        {"a..x..x...x.x.", "......a.......", "x.x.x.x.x.x.x."}, {"a.x...x..xx...", "......a.......", "x.x.x.x.x.x.x."},
        "A riff-led three-plus-two-plus-two cycle with bounded double-kick answers, a hard snare anchor and space after the final group."},
}};

} // namespace jam2::practice
