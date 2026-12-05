// What focusing an item shows, the same wherever it is shown: in the live view and in pictures.
#pragma once

#include "annotate/emphasis.h"
#include "annotate/layer.h"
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
std::optional<Aabb> focusBox(const Item& item, const scene::Scene& scene, const Composed& composed,
                             const std::optional<Aabb>& marks = std::nullopt);

/// Turns `camera` to look at `box` from the item's direction, if it gives one; else leaves it.
void lookFrom(const Item& item, const Aabb& box, nav::Camera& camera);

/// The item's section, as planes; empty if it has none.
render::Section focusSection(const Item& item);

} // namespace geo::annotate
