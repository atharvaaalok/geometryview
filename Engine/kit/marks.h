// The kit's drawing: what the shown layers' shapes draw (ADR 0020, decision 6), as marks
// (annotate/marks.h) the core draws for whoever gives them.
#pragma once

#include "annotate/marks.h"
#include "kit/layer_set.h"
#include "kit/names.h"
#include "scene/scene.h"

namespace geo::kit {

/// The marks of the shown layers that have resolved. Shapes whose `in` did not resolve draw
/// nothing, as the report says, nor do meshes it gives `unsupported`. Meshes past the limits of a
/// request (format/mesh_request.h) are left out.
Marks buildMarks(const LayerSet& layers, const scene::Scene& scene);

} // namespace geo::kit
