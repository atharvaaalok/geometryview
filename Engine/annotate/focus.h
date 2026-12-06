// What focusing an item shows, the same wherever it is shown: in the live view and in pictures.
#pragma once

#include "annotate/emphasis.h"
#include "annotate/layer.h"
#include "annotate/layer_set.h"
#include "math/geometry.h"
#include "nav/camera.h"
#include "render/view.h"

#include <optional>

namespace geo::annotate {

/// What `composed` names: its toned parts, and the parts of its toned faces.
std::optional<Aabb> namedBounds(const scene::Scene& scene, const Composed& composed);

/// The least a focus frames, across, of the file's largest side.
inline constexpr double kFocusLeast = 0.1;

/// The box a focus on `item` fits in view: its view's frame, else what it names (`composed`, as
/// composed for it) and its marks (`marks`, their box, if it has any), each side at least
/// kFocusLeast of the file's largest. None if it has no frame and neither names nor marks anything.
/// At one of its places (`place`), that place's frame, else what the place names.
std::optional<Aabb> focusBox(const Item& item, const scene::Scene& scene, const Composed& composed,
                             const std::optional<Aabb>& marks = std::nullopt,
                             const Place* place = nullptr);

/// Turns `camera` to look at `box` from the item's direction, if it gives one; else leaves it.
/// At one of its places, the place's direction, else the item's.
void lookFrom(const Item& item, const Aabb& box, nav::Camera& camera, const Place* place = nullptr);

/// The item's section, as planes; empty if it has none.
/// At one of its places, the place's own section if it gives one, else the item's.
render::Section focusSection(const Item& item, const Place* place = nullptr);
/// The item's place `index`, among its places; none for -1 or one it doesn't have.
const Place* placeOf(const Item& item, i32 index);

/// The nodes item `item` of `shown` names, in tree order, as a focus steps through them when it
/// gives no places of its own: a part's placements, or the nodes paths name. None for fewer than
/// two, as there is nothing to step through.
std::vector<u32> placementNodes(const LayerSet::Shown& shown, u32 item, const scene::Scene& scene);

/// The box of node `node` of the scene's document `document`: what its occurrences cover.
std::optional<Aabb> nodeBox(const scene::Scene& scene, u32 document, u32 node);

} // namespace geo::annotate
