// The detail card of a focused annotation item (ADR 0020, decision 7): what the item says and what
// it tones, laid out by the core as the gallery's display list, for the Mac's and the browser's
// painters to draw alike inside a card of their own.
#pragma once

#include "gallery/display.h"
#include "kit/layer.h"
#include "kit/names.h"
#include "render/style.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace geo::kit {

/// The width of the detail card's content, as wide as the selection card's: 286 less its border and
/// padding.
inline constexpr float kDetailWidth = 258.0f;
/// How many of what an item tones the card lists; the rest are counted.
inline constexpr u32 kDetailNames = 8;

/// One emphasis of the item: its tone, and what it names, or why it names nothing.
struct DetailName {
    Tone tone = Tone::Note;
    std::string text;
    bool problem = false; // `text` says what was asked for and why it was not found
};

struct Detail {
    Tone tone = Tone::Note;
    std::string_view layer;   // its layer's title
    u32 index = 0, count = 0; // its place among the shown layers' items, from 1
    std::string_view title, body;
    std::span<const Fact> facts;       // as rows under its body, with Copy
    u32 placement = 0, placements = 0; // the place framed, from 1, once stepped through
    bool given = false;                // the places are the item's own, not its parts' placements
    std::string_view placeTitle;       // the place's title, if it gives one
    std::vector<DetailName> names;     // kDetailNames at most
    u32 moreNames = 0;
    bool folded = false; // its head alone: tone, layer, place, title and placement
};

/// Lays the card's content out `width` points wide onto `out`, in its own points from its top
/// left; returns its height. Tones take their colours from `style`. Its facts' Copy is a target of
/// kind GeoTargetDetail, 0; its fold control, on the first line, and its head are
/// kPanelFoldTarget. Folded, the head is all it lays out.
float layoutDetail(const Detail& detail, render::StyleName style, float width,
                   gallery::Display& out);

/// An item's facts as Copy puts them on the clipboard: a line each, its key, a tab and its value;
/// tabs and line breaks within them are spaces. Empty for none.
std::string factsText(std::span<const Fact> facts);

} // namespace geo::kit
