// Labels laid out on screen for a view (ADR 0020, decision 7): items' pins and their labels, counts
// where pins crowd, and dimensions' values, none over another and all in the part of the view the
// cards leave clear. Laid out again whenever the view moves, the same natively and in WebAssembly,
// and drawn by the renderers over the finished frame (render/labels.h).
#pragma once

#include "annotate/marks.h"
#include "base/types.h"
#include "math/geometry.h"
#include "nav/camera.h"
#include "render/style.h"
#include "shaders/shared/gpu_types.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace geo::annotate {

/// Labels' text size, in points.
inline constexpr float kLabelPoints = 11.0f;
/// A pin's radius, in points.
inline constexpr float kPinPoints = 4.5f;
/// The halo round a shape, in points.
inline constexpr float kHaloPoints = 1.0f;
/// Pins closer than this, edge to edge, in points, crowd into a count; while one is focused, those
/// this close to it are left out.
inline constexpr float kCrowdPoints = 2.0f;

/// A detail view's square, as a share of the clear view's shorter side, and its least and most
/// across, in points.
inline constexpr float kDetailShare = 0.3f;
inline constexpr float kDetailLeast = 96.0f;
inline constexpr float kDetailMost = 360.0f;

/// Where a focused item's detail view stands this frame (ADR 0022 #7): a square in the corner of
/// the clear view farthest from the spot it shows, clear of the cube and the scale bar, seen along
/// the view and larger than the view shows the spot.
struct DetailPlacement {
    nav::Camera camera;         // orthographic, at the spot, turned as the view is
    simd_float4 rect{};         // left, top, right, bottom, whole pixels of the view
    float magnification = 0.0f; // how many times larger than the view shows the spot
    simd_float2 spot{};         // the spot on the view, pixels
    float ring = 0.0f;          // the ring's radius round it, pixels; 0 where it is off the view
    std::string letter;
};

/// Where each pin's label went the frames before, so a label stays where it is while it fits and
/// doesn't swing back and forth as the view turns. The live view keeps one; a picture lays out
/// without, the same each time.
struct LabelHistory {
    struct Place {
        u8 side = 0xFF;   // where its label was last shown; 0xFF for never
        u8 before = 0xFF; // where it was shown before that
        u32 changed = 0;  // the frame it last moved
        u32 head = 0;     // the mark plus one of the pin whose count it was in; 0 for none
    };
    std::vector<Place> places; // by mark
    u32 frame = 0;
};

/// What labels are laid out for.
struct LabelView {
    nav::Camera camera;
    nav::Viewport viewport; // pixels
    float pixelsPerPoint = 2.0f;
    /// Where dot(xyz, p) + w > 0 is cut away; a pin or value there is left out.
    std::span<const simd_float4> sectionPlanes;
    u32 markFocus = 0; // FrameUniforms.markFocus: while an item is focused, others step back
    u32 markHover = 0; // the mark plus one of the pin or label under the pointer, laid out next
    /// The mark plus one of a count's first item, the count under the pointer or the one whose
    /// list a line under the pointer is in: its items' labels are listed beside it.
    u32 countHover = 0;
    u32 countLit = 0; // the mark plus one of the item whose line of that list is under the pointer
    // The item focused is a drawing's (draw.focus): the drawings' other items step back too.
    bool focusDrawn = false;
    render::StyleName style = render::StyleName::Illustration;
    const render::Style* styleData = nullptr; // an extension's style, in place of `style`'s own
    nav::Insets insets; // pixels the cards cover at each edge
    /// Where else nothing goes, as the overlay's cube and scale bar: left, top, right, bottom,
    /// pixels; empty ones are none.
    std::array<simd_float4, 2> keepOut{};
    /// A detail view shown: nothing goes under its square, and its frame, caption, and the ring
    /// and letter at its spot are laid out with the labels.
    const DetailPlacement* detail = nullptr;
};

/// Where `detail` stands in `view`: none where the spot is behind the eye, the clear view has no
/// corner for it, or the view shows the spot at least as large as the square would. Laid out with
/// the labels' own projection, so the same natively and in WebAssembly.
std::optional<DetailPlacement> placeDetail(const DetailView& detail, const LabelView& view);

/// Something laid out that a click can land on: a pin, its label, or a count.
struct LabelHit {
    simd_float4 rect;   // left, top, right, bottom, pixels
    u32 mark = 0;       // the item's place among the marks' items; a count's: its first item's
    u32 count = 1;      // more than one for a count
    Aabb anchors;       // a count's: the box of its items' anchors
    bool label = false; // a label, not its pin
    /// A count's: how many times nearer the view must come for its pins to stand apart, at most
    /// kCountZoom; 0 where they lie on one spot, which no nearer view parts.
    float zoom = 0.0f;
    /// The pins it stands for: more than `count` where an item with a pin at each placement has
    /// some close together, which stand as one.
    u32 pins = 1;
    /// A drawing's fixed text, put where it was given: pins under it are left out, as by the cube.
    bool fixed = false;
    /// A line of the list a count under the pointer shows, naming one of its items (`mark`): the
    /// count's first item's mark plus one, so the list stays while the pointer is on it.
    u32 listOf = 0;
};

/// The most lines a count's list shows: its items' labels, then how many more there are.
inline constexpr u32 kCountListLines = 6;

/// The most a click on a count brings the view nearer.
inline constexpr float kCountZoom = 8.0f;

struct LabelLayout {
    std::vector<LabelGlyph> glyphs;
    u32 missing = 0;            // characters the atlas lacks, drawn as question marks
    u32 values = 0;             // dimensions' values drawn
    /// Dimensions' values whose line's middle is on the view, left out for want of room; and of
    /// those, the focused item's.
    u32 crowded = 0, crowdedFocus = 0;
    /// Drawings' text fixed on the view, put wholly off it, so not drawn.
    u32 offView = 0;
    /// The pins of counts left out because their disc would touch a drawing's fixed text.
    u32 underText = 0;
    std::vector<LabelHit> hits; // from the bottom: a later one is drawn over an earlier one
    /// The glyphs at the start that draw a detail view's frame, caption, ring and letter.
    u32 detailGlyphs = 0;
    /// The boxes of the dimensions' values drawn, left, top, right, bottom, pixels.
    std::vector<simd_float4> valueBoxes;
    /// For each of valueBoxes: its dimension's place among the marks' texts, and the box its
    /// characters' ink takes, without halo or descenders: their advance across, the digits'
    /// height.
    std::vector<u32> valueTexts;
    std::vector<simd_float4> valueInks;
    /// The ink of each label laid out beside its pin, as valueInks.
    std::vector<simd_float4> labelInks;

    /// The same glyphs: what the renderer would draw.
    bool operator==(const LabelLayout& other) const;
    /// What is under a pixel, the top one; none if nothing is.
    const LabelHit* hitAt(float x, float y) const;
};

/// A dimension's line on the view, as the shaders draw it (protocol-2.md, "A dimension"), in
/// pixels from the view's top left.
struct DimensionOnView {
    simd_float2 from, to; // its points
    simd_float2 middle;   // their middle
    /// Square to the line, a unit: the side a positive offset stands it off toward, the one facing
    /// up the screen; straight up where it is seen end on.
    simd_float2 across;
    simd_float2 line;     // its line's middle, standing off by its offset
    float span = 0.0f;    // its line's length
    bool outside = false; // its arrows outside its line, which runs on past them (MarkText)
};

/// Where `text`'s dimension stands in `view`; none where its middle or its points are behind the
/// eye.
std::optional<DimensionOnView> dimensionOnView(const MarkText& text, const LabelView& view);

/// The labels of `marks` for a view. Nothing for marks with no pins or text. With `history`, each
/// label keeps its place while it can, and the history moves on a frame.
LabelLayout layoutLabels(const Marks& marks, const LabelView& view,
                         LabelHistory* history = nullptr);

} // namespace geo::annotate
