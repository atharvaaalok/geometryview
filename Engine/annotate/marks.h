// What the shown layers' shapes draw (ADR 0020, decision 6). Lines become strokes for the GPU: in
// world units, at every placement their `in` names, each with its tone, its role and the item it is
// of. Laid out when the layers change, not per frame: the shaders make each stroke a quad on
// screen, in its role's pattern where it is seen, and its hidden pattern where the model covers
// it. Meshes become a request for an importer to pack into a scene document of their own, drawn as
// parts are. A layer with no shapes costs nothing here.
#pragma once

#include "annotate/layer_set.h"
#include "base/types.h"
#include "format/blob.h"
#include "math/geometry.h"
#include "scene/scene.h"
#include "shaders/shared/gpu_types.h"

#include <algorithm>
#include <array>
#include <optional>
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

/// How much of an item shows now, most first: all of it, its pin and label, its pin, or nothing.
/// All of it while it is focused, `markFocus` being the focused item's place among the marks' items
/// plus one, or 0 for none; with none, as its overview says; beside another's focus, as its aside
/// says, never more than its overview, at a third of its ink.
enum class Shown : u8 { All, Label, Pin, Nothing };
inline Shown shownNow(const MarkItem& item, u32 mark, u32 markFocus) {
    if (markFocus == mark + 1) {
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
};

/// A dimension's value, set by the labels at its line's middle: one a placement of its dimension.
struct MarkText {
    Vec3 from, to;         // the dimension line, in world units
    std::vector<u32> text; // its code points
    u32 mark = 0;          // its item's place among the items
    Tone tone = Tone::Note;
};

/// A mesh shape, packed as a part of its own: the importer places it at each of `placements`
/// placements, in the order of `meshes`, so the packed document's occurrences are theirs in turn.
struct MarkMesh {
    u32 mark = 0; // its item's place among the items
    Tone tone = Tone::Note;
    u32 placements = 0;
};

struct Marks {
    std::vector<MarkSegment> segments;
    std::vector<MarkItem> items; // in the order of the layers and their items
    std::vector<MarkMesh> meshes;
    std::vector<MarkText> texts; // dimensions' values, in the order of their lines
    std::vector<MarkPin> pins;   // in the order of the items
    /// The meshes for an importer to pack (format/mesh_request.h); empty if there are none.
    std::vector<u8> meshRequest;

    /// No lines to draw. Meshes are drawn with the model, not with the lines.
    bool empty() const { return segments.empty(); }
    /// The place among `items` of the item `item` of the layer `layer`, if it has marks.
    std::optional<u32> find(u32 layer, u32 item) const;
    /// `bounds` grown to take in the marks, so a view's depth range drawn from it cuts none off,
    /// as far as a hundred times its radius from its middle; `bounds` as it is when there are none.
    Aabb reach(const Aabb& bounds) const;

private:
    friend Marks buildMarks(const LayerSet& layers, const scene::Scene& scene);
    std::optional<Aabb> extent_; // of all the marks
};

/// The marks of the shown layers that have resolved. Shapes whose `in` did not resolve draw
/// nothing, as the report says, nor do meshes it gives `unsupported`. Meshes past the limits of a
/// request (format/mesh_request.h) are left out.
Marks buildMarks(const LayerSet& layers, const scene::Scene& scene);

} // namespace geo::annotate
