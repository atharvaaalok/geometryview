// What the renderer is shown over the person's own state: a tone per occurrence and per face, in
// the scene's global order, and while something is focused, how the rest shows. A presentation,
// never written into the person's state; the kit composes it from its layers (Engine/kit), and
// extensions will set it through api/2's Appearance (ADR 0023, decision 2).
#pragma once

#include "annotate/drawing.h"
#include "base/types.h"
#include "model/face_state.h"

#include <span>
#include <vector>

namespace geo::annotate {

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

/// Gives `state`'s faces their tones: a copy for the renderer, never the person's own.
void toneFaces(model::FaceState& state, std::span<const Composed::FaceTone> faces);

/// How what a focused item doesn't name is shown.
enum class Context : u8 { Quiet, Glass, Hidden };

/// What the renderer is shown over the person's state.
struct Presentation {
    bool focused = false; // and then `composed` is what the item names
    Context context = Context::Quiet;
    bool reveal = true; // what the item names shows, even if the person hid it
    bool operator==(const Presentation&) const = default;
};

/// Whether the renderer needs a copy of `own`: faces are toned, or a focus hides or ghosts the
/// rest, or reveals something hidden.
bool needsCopy(const model::FaceState& own, const Composed& composed, const Presentation& shown);

/// Writes the presentation into `state`, a copy of the person's own: the faces' tones, then what a
/// focus reveals, then its context.
void present(model::FaceState& state, const Composed& composed, const Presentation& shown);

} // namespace geo::annotate
