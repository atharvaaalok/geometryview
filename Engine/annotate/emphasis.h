// What the shown layers tone, composed: a tone per occurrence and per face, in the scene's global
// order, the stronger winning where two meet (ADR 0020, decisions 5 and 9); and, while an item is
// focused, what it names, with the rest in a context. It is a presentation over the person's own
// state, never written into it.
#pragma once

#include "annotate/layer_set.h"
#include "base/types.h"
#include "model/face_state.h"
#include "scene/scene.h"

#include <span>
#include <vector>

namespace geo::annotate {

/// A tone as the GPU tables keep it: 0 for none, else the tone plus one.
inline u8 toneCode(Tone tone) {
    return u8(u8(tone) + 1);
}

struct Composed {
    struct FaceTone {
        u32 occurrence; // global
        u32 face;       // within its definition
        u8 tone;        // a tone code
        bool operator==(const FaceTone&) const = default;
    };

    /// A tone code per occurrence, in global order; empty when nothing at all is toned.
    std::vector<u8> tones;
    /// Faces toned, by occurrence then face, one entry each.
    std::vector<FaceTone> faceTones;

    bool empty() const { return tones.empty(); }
    bool operator==(const Composed&) const = default;
};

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

/// Gives `state`'s faces their tones: a copy for the renderer, never the person's own.
void toneFaces(model::FaceState& state, std::span<const Composed::FaceTone> faces);

/// How what a focused item doesn't name is shown.
enum class Context : u8 { Quiet, Glass, Hidden };

/// What the renderer is shown over the person's state.
struct Presentation {
    bool focused = false; // and then `composed` is what the item names
    Context context = Context::Quiet;
    bool reveal = true; // what the item names shows, even if the person hid it
};

/// Whether the renderer needs a copy of `own`: faces are toned, or a focus hides or ghosts the
/// rest, or reveals something hidden.
bool needsCopy(const model::FaceState& own, const Composed& composed, const Presentation& shown);

/// Writes the presentation into `state`, a copy of the person's own: the faces' tones, then what a
/// focus reveals, then its context.
void present(model::FaceState& state, const Composed& composed, const Presentation& shown);

} // namespace geo::annotate
