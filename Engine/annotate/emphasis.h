// What the shown layers tone, composed: a tone per occurrence and per face, in the scene's global
// order, the stronger winning where two meet (ADR 0020, decisions 5 and 9). It is a presentation
// over the person's own state, never written into it.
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

/// Composes what the shown, resolved layers tone in `scene`.
Composed compose(const LayerSet& layers, const scene::Scene& scene);

/// Gives `state`'s faces their tones: a copy for the renderer, never the person's own.
void toneFaces(model::FaceState& state, std::span<const Composed::FaceTone> faces);

} // namespace geo::annotate
