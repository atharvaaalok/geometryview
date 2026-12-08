// What the shown layers' shapes draw (ADR 0020, decision 6). Lines become strokes for the GPU: in
// world units, at every placement their `in` names, each with its tone, its role and the item it is
// of. Laid out when the layers change, not per frame: the shaders make each stroke a quad on
// screen, in its role's pattern where it is seen, and its hidden pattern where the model covers
// it. Meshes become a request for an importer to pack into a scene document of their own, drawn as
// parts are. A layer with no shapes costs nothing here.
#pragma once

#include "annotate/drawing.h"
#include "annotate/mesh_edges.h"
#include "base/types.h"
#include "format/blob.h"
#include "math/geometry.h"
#include "render/colour_maps.h"
#include "scene/scene.h"
#include "shaders/shared/gpu_types.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace geo::annotate {

/// Circles are drawn as this many straight strokes.
inline constexpr u32 kCircleStrokes = 96;

/// An item with marks or a pin: its layer's place among those shown, its own in the layer, and the
/// box of its marks, in world units, if it has any.
struct MarkItem {
    u32 layer = 0;
    u32 item = 0;
    std::optional<Aabb> bounds;
    Show show; // how much it shows while it isn't focused
};

/// MarkItem.layer for an item of an extension's drawing (ADR 0023): no layer's, and none of the
/// kit's focus, so it neither steps back nor is left out while an item is focused.
inline constexpr u32 kDrawnLayer = 0xFFFFFFFFu;

/// How much of an item shows now, most first: all of it, its pin and label, its pin, or nothing.
/// All of it while it is focused, `markFocus` being the focused item's place among the marks' items
/// plus one, or 0 for none; with none, as its overview says; beside another's focus, as its aside
/// says, never more than its overview, at a third of its ink.
enum class Shown : u8 { All, Label, Pin, Nothing };
inline Shown shownNow(const MarkItem& item, u32 mark, u32 markFocus) {
    if (markFocus == mark + 1 || item.layer == kDrawnLayer) {
        return Shown::All;
    }
    const Shown overview = item.show.overview == Overview::Everything ? Shown::All
                           : item.show.overview == Overview::Label    ? Shown::Label
                                                                      : Shown::Pin;
    if (markFocus == 0) {
        return overview;
    }
    const Shown aside = item.show.aside == Aside::Faded ? Shown::All
                        : item.show.aside == Aside::Pin ? Shown::Pin
                                                        : Shown::Nothing;
    return std::max(overview, aside);
}

/// Labels longer than this many characters are cut short, ending in an ellipsis.
inline constexpr u32 kPinLabelLength = 40;

/// The code points of an item's label as its pin shows it: cut short where it is too long.
std::vector<u32> shownLabel(std::string_view label);

/// Where an item with a label or an anchor stands on the model, for the labels to draw its pin; or
/// any item whose overview is less than everything, so it can be found and chosen.
struct MarkPin {
    Vec3 anchor;            // its anchor, else the centre of its marks, else of what it tones
    std::vector<u32> label; // its label's code points, cut short; none for a pin alone
    u32 mark = 0;           // its item's place among the items
    Tone tone = Tone::Note;
    /// A drawing's (ADR 0023): its pin's and label's colour, RGBA8, in place of its tone's and the
    /// style's ink, at `opacity` more.
    std::optional<u32> color;
    float opacity = 1.0f;
    /// A drawing's: its pin's LabelShape, and its label in its pin's colour; 0 for its tone's.
    u32 shape = 0;
};

/// A dimension's value, set by the labels at its line's middle: one a placement of its dimension.
struct MarkText {
    Vec3 from, to;         // the dimension line, in world units
    std::vector<u32> text; // its code points
    u32 mark = 0;          // its item's place among the items
    Tone tone = Tone::Note;
    // A drawing's dimension's (protocol-2.md, "A dimension"): its own colour, opacity and height,
    // and how far its line stands off its points, in points toward the side facing up the screen.
    std::optional<u32> color{}; // RGBA8; its tone's without
    float opacity = 1.0f;
    float size = 0.0f; // points; 0 for the labels'
    float offset = 0.0f;
    /// A drawing's: its arrows go outside its line where it is too short on screen for them
    /// inside, and its line runs on past them, as the shaders draw it (kMarkDimension).
    bool outside = false;
    /// A drawing's: a unit direction in the world, which it stands off toward on screen in place of
    /// up; 0 for none.
    Vec3 side{};
};

/// Text an extension places itself (api/2 drawings' fixed text): at a point in the model or on the
/// view, moved by `offset`, drawn there whatever is near, and kept clear of by the labels laid out.
/// Left out where its point is behind the eye or cut away.
struct MarkLabel {
    Vec3 at;               // world units; with `onView`, points from the view's top left
    std::vector<u32> text; // its code points
    u32 mark = 0;          // its item's place among the items
    Tone tone = Tone::Note;
    std::optional<u32> color; // RGBA8; its tone's without
    float opacity = 1.0f;
    float size = 0.0f;    // points; 0 for the labels'
    simd_float2 offset{}; // points, right and down
    u8 align = 1;         // 0: its start at the point, 1: its middle, 2: its end
    bool onView = false;
};

/// A mesh shape, packed as a part of its own: the importer places it at each of `placements`
/// placements, in the order of `meshes`, so the packed document's occurrences are theirs in turn.
struct MarkMesh {
    u32 mark = 0; // its item's place among the items
    Tone tone = Tone::Note;
    u32 placements = 0;
    std::optional<u32> color; // a drawing's own, RGB in the low 24 bits; its tone's without
    float opacity = 1.0f;     // a drawing's own
    u32 field = kNoField;     // its place among Marks::fields, if values colour it
    /// How a drawing's mesh is drawn beside its look: kStateOpen, kStateNoEdges, kStateNoOutline.
    u32 drawn = 0;
    static constexpr u32 kNoField = 0xFFFFFFFF;
};

/// A drawing's mesh whose outline is drawn in its edges' look: found again for each view, from
/// where the mesh turns away from the eye, and drawn as its edges' strokes are.
struct MarkOutline {
    u32 mark = 0;  // its item's place among the items
    u32 flags = 0; // its strokes' MarkFlags
    float width = 0.0f;
    u32 color = 0;
    u32 look = 0; // MarkLookBits; a pattern's place among Marks::patterns
    std::shared_ptr<const MeshEdges> edges;
    std::vector<std::array<float, 12>> placements;
};

/// A drawing's mesh's values, one a point as its mesh was asked for, drawn through a colour map:
/// `low` at the map's start, `high` at its end.
struct MarkField {
    std::vector<float> values;
    render::ColourMap map{};
    float low = 0.0f;
    float high = 1.0f;
};

struct Marks {
    std::vector<MarkSegment> segments;
    /// Drawings' dash patterns, uploaded before the segments, which name them by place plus one.
    std::vector<MarkPattern> patterns;
    std::vector<MarkItem> items; // in the order of the layers and their items
    std::vector<MarkMesh> meshes;
    std::vector<MarkField> fields; // drawings' meshes' values
    std::vector<MarkText> texts; // dimensions' values, in the order of their lines
    std::vector<MarkPin> pins;   // in the order of the items
    std::vector<MarkLabel> labels; // drawings' fixed text
    std::vector<MarkOutline> outlines; // drawings' meshes outlined in their own look
    /// The meshes for an importer to pack (format/mesh_request.h); empty if there are none.
    std::vector<u8> meshRequest;

    /// No lines to draw. Meshes are drawn with the model, not with the lines.
    bool empty() const { return segments.empty(); }
    /// The place among `items` of the item `item` of the layer `layer`, if it has marks.
    std::optional<u32> find(u32 layer, u32 item) const;
    /// `bounds` grown to take in the marks, so a view's depth range drawn from it cuts none off,
    /// as far as a hundred times its radius from its middle; `bounds` as it is when there are none.
    Aabb reach(const Aabb& bounds) const;

    /// Takes `bounds`, an item's marks' box, into the extent `reach` keeps the marks in.
    void takeIn(const Aabb& bounds);
    /// The segments as the renderer takes them: the patterns first, where their strokes find
    /// them, in `scratch`; without patterns, the segments themselves.
    std::span<const MarkSegment> uploaded(std::vector<MarkSegment>& scratch) const;
    /// The outlines seen from `eye`, as the renderer takes them: the patterns first, as in
    /// `uploaded`, then the strokes, in `out`; none without strokes.
    std::span<const MarkSegment> outlined(const Eye& eye, std::vector<MarkSegment>& out) const;

private:
    std::optional<Aabb> extent_; // of all the marks
};

} // namespace geo::annotate
