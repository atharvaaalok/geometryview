// Which body shows where two bodies' faces lie in one plane and face one way: copies of a part in
// one place, two revisions overlaid, a result mesh on a part's own surface. Their depths differ
// there by rounding alone, so drawn as they are, each triangle goes to one or the other, and an
// outline runs where they change over. Each body is given an order instead, and the surface shader
// draws it behind those before it by a little more than that rounding. See ADR 0009, "Ties".
#pragma once

#include "base/types.h"
#include "math/geometry.h"
#include "scene/scene.h"

#include <span>
#include <vector>

namespace geo::render {

struct TieBody {
    Aabb box;          // in the world; empty for one with nothing to draw
    double step = 0.0; // the coarsest step its positions are stored to, in world units
};

/// What a body gives way by.
struct Tie {
    u32 rank = 0;      // steps of depth precision (FrameUniforms.tieStep), kMaxTieRank at most
    float give = 0.0f; // along its normals, in world units: only for bodies that nearly coincide
};

/// Each body's tie. A body differs in rank from every earlier one it shares space with, by the
/// smallest rank free, so parts that only touch, and parts alone, keep rank 0 and are drawn where
/// they are. Of two that nearly coincide, as copies and revisions do, the later also gives way by
/// the steps both are stored to, since their vertices are rounded to different grids.
///
/// Work is bounded: in a scene of very many bodies in one place, those past the bound keep 0.
std::vector<Tie> breakTies(std::span<const TieBody> bodies);

/// A tie as the high bits of GpuOccurrence.flags, above kOccurrenceTieShift.
u32 packTie(Tie tie);

/// The ties of a scene's occurrences, packed, in global order. An annotation's meshes are ordered
/// among themselves, and the open files' parts behind all of them, so a mesh lying on a part's
/// face shows. Kept from one call to the next while nothing placed changes, since a scene is
/// synced for every segment that arrives and every change to its drawings.
class SceneTies {
public:
    std::span<const u32> update(const scene::Scene& scene);

private:
    struct Group {
        u64 key = 0;
        std::vector<Tie> ties;
        double step = 0.0; // the coarsest of its bodies'
    };
    Group parts_, meshes_;
    std::vector<u32> packed_;
};

} // namespace geo::render
