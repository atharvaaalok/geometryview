// What an annotation layer's labels should never do, measured: lie over one another, leave the part
// of the view the cards leave clear, cross their leaders, leave a pin out, or swing back and forth
// as the view turns (ADR 0020, decision 7). The tests hold the layout to these, and extension
// authors hold their layers to them with `gcli annotate-check`.
#pragma once

#include "annotate/layout.h"
#include "annotate/marks.h"
#include "base/types.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace geo::annotate {

/// What is wrong with one layout. Clean when every count of what is wrong is 0.
struct LayoutProblems {
    u32 overlaps = 0;  // pairs of pins, labels or counts laid over each other
    /// Labels, pins or counts outside the clear area, or over the cube or bar; and drawings' text
    /// put on the view wholly off it.
    u32 outside = 0;
    u32 crossings = 0; // leaders crossing another leader, or something not their own
    u32 missing = 0;   // pins well inside the clear area neither drawn nor counted
    u32 stray = 0;     // pins drawn or counted that lie outside it
    /// Dimensions' values whose line's middle is on the view but which found no room. Not a fault
    /// of the layout's own (a crowded view leaves some out, ADR 0020 decision 7), so not in
    /// clean(); `annotate-check` reports them.
    u32 crowded = 0;
    /// Drawings' dimensions on the view whose line is too short for its two arrows, drawn inside
    /// it, which then cross; and their values set between their line and their points, over what
    /// they measure. Reported, as `crowded` is, and not in clean().
    u32 crossedArrows = 0;
    u32 valuesInside = 0;
    u32 labels = 0, pins = 0, counts = 0, values = 0; // what was laid out
    /// FNV-1a over what is drawn, glyph by glyph: the same layout, natively and in WebAssembly, has
    /// the same hash, and any label moved, changed or added changes it.
    u64 hash = 0;

    bool clean() const { return overlaps + outside + crossings + missing + stray == 0; }
};

LayoutProblems checkLayout(const Marks& marks, const LabelView& view, const LabelLayout& layout);

/// How the labels hold still while the view turns a whole way round its target, about the
/// vertical, a degree a frame, as the live view lays them out.
struct Steadiness {
    u32 frames = 0;
    u32 mostMoves = 0;    // the most any label changed side, the focused one aside
    u32 focusMoves = 0;   // how often the focused label did: it never hides, so moves instead
    u32 backAndForth = 0; // labels that went back where they were within kSteadyFrames frames
    u32 unclean = 0;      // frames whose layout wasn't clean

    /// As the labels are held to: back and forth never, the focused one's included, and at most
    /// four moves in a turn.
    bool steady() const { return backAndForth == 0 && mostMoves <= 4; }
};

inline constexpr u32 kSteadyFrames = 10;

/// Turns `view`'s camera round its target, 360 frames, checking each frame's layout too.
Steadiness checkSteadiness(const Marks& marks, LabelView view);

/// Whether a focused item can be seen: its pin drawn alone, with its label if it has one, and what
/// it names on the view.
struct FocusSeen {
    bool pinned = false; // it has a pin
    bool shown = false;  // its pin is drawn alone, not in a count, with its label if it has one
    float onView = 0.0f; // the share of its box, as it appears, inside the clear area
    u32 valuesLeftOut = 0; // its dimensions' values on the view that found no room
    bool seen() const { return (!pinned || shown) && onView >= kFocusOnView && valuesLeftOut == 0; }

    static constexpr float kFocusOnView = 0.75f;
};

/// The focus of the item at `mark` among the marks' items (~0u for one with no marks), which the
/// view framed `box`; with none, its pin's anchor, if it has one, must be on the view.
FocusSeen checkFocus(const Marks& marks, const LabelView& view, const LabelLayout& layout, u32 mark,
                     std::optional<Aabb> box);

/// What was measured, as JSON: `{labels, pins, counts, values, hash, overlaps, outside, crossings,
/// missing, stray, crowded, crossedArrows, valuesInside}`, the hash as 16 hex digits; with
/// `steadiness: {frames, mostMoves, focusMoves, backAndForth, unclean}` and `focus: {pinned,
/// shown, onView, valuesLeftOut, seen}` if they were measured.
std::string layoutProblemsJson(const LayoutProblems& problems, const Steadiness* steadiness,
                               const FocusSeen* focus = nullptr);

/// What only the picture drawn shows, from each pixel's pick id: dimensions' values and labels
/// whose ink lies over a stroke, and values over the model's outline, where it meets the sheet or
/// one part meets another.
struct InkProblems {
    u32 valuesOverStrokes = 0;
    u32 labelsOverStrokes = 0;
    u32 valuesOverOutline = 0;
};

/// The ink of what the layout placed, to hold against the picture's pixels (LabelLayout's
/// valueInks and labelInks).
struct InkBoxes {
    std::vector<simd_float4> values, labels;
};

/// What of `layout` is held against the pixels: every label, and drawings' dimensions' values. A
/// layer's dimension can't stand off what it measures (annotations-1.md), so its value is often
/// on the model's lines, and isn't held to them.
InkBoxes inkBoxes(const Marks& marks, const LabelLayout& layout);

/// Holds `boxes` against the pick ids drawn, `width` by `height`, a row at a time. `partOf` says
/// which part of the model an id below kMarkIdBase is of, 0 for none.
InkProblems checkInk(const InkBoxes& boxes, std::span<const u32> ids, u32 width, u32 height,
                     const std::function<u32(u32)>& partOf);

/// `json`, layoutProblemsJson's, with `{valuesOverStrokes, labelsOverStrokes,
/// valuesOverOutline}` added.
std::string withInkProblems(std::string json, const InkProblems& problems);

} // namespace geo::annotate
