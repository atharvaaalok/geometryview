// The lines the shown layers' shapes draw (ADR 0020, decision 6), as strokes for the GPU: in world
// units, at every placement their `in` names, each with its tone, its role and the item it is
// of. Laid out when the layers change, not per frame: the shaders make each stroke a quad on
// screen, in its role's pattern where it is seen, and its hidden pattern where the model covers
// it. A layer with no shapes costs nothing here.
#pragma once

#include "annotate/layer_set.h"
#include "base/types.h"
#include "format/blob.h"
#include "math/geometry.h"
#include "scene/scene.h"
#include "shaders/shared/gpu_types.h"

#include <array>
#include <optional>
#include <vector>

namespace geo::annotate {

/// Circles are drawn as this many straight strokes.
inline constexpr u32 kCircleStrokes = 96;

/// An item with marks: its layer's place among those shown, its own in the layer, and the box of
/// its marks, in world units.
struct MarkItem {
    u32 layer = 0;
    u32 item = 0;
    Aabb bounds;
};

struct Marks {
    std::vector<MarkSegment> segments;
    std::vector<MarkItem> items; // in the order of the layers and their items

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
/// nothing, as the report says; meshes are drawn as parts are, not here.
Marks buildMarks(const LayerSet& layers, const scene::Scene& scene);

} // namespace geo::annotate
