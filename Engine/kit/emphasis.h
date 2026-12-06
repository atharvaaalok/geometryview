// What the shown layers tone, composed (annotate/appearance.h): a tone per occurrence and per face,
// the stronger winning where two meet (ADR 0020, decisions 5 and 9); and, while an item is focused,
// only what it names.
#pragma once

#include "annotate/appearance.h"
#include "base/types.h"
#include "kit/layer_set.h"
#include "kit/names.h"
#include "model/face_state.h"
#include "scene/scene.h"

#include <span>
#include <vector>

namespace geo::kit {

/// An item focused: its layer's place in LayerSet::layers(), and its own in the layer.
struct Focus {
    usize layer;
    u32 item;
    i32 place = -1; // the item's place shown, among its places; -1 for none
};

/// Whether `emphasis` of `item` tones now, `place` being the item's place shown, from 0, or -1:
/// at a place that gives tones of its own, only that place's; elsewhere all the item tones, its
/// places' included, so it shows as a whole before it is stepped through.
bool tonesNow(const Item& item, const Emphasis& emphasis, i32 place);

/// Composes what the shown, resolved layers tone in `scene`; with a focus, only what its item
/// names, so all it names, and nothing else, is toned. A focused item that names nothing but has
/// shapes tones nothing, and all the rest takes the context. With none, items whose overview is
/// less than everything tone nothing.
Composed compose(const LayerSet& layers, const scene::Scene& scene, const Focus* focus = nullptr);

} // namespace geo::kit
