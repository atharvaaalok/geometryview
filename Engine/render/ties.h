// Which body shows where two bodies' faces lie in one plane and face one way: copies of a part in
// one place, two revisions overlaid, a result mesh on a part's own surface. Their depths differ
// there by rounding alone, so drawn as they are, each triangle goes to one or the other, and an
// outline runs where they change over. Each body is given an order instead, and the surface shader
// draws it behind those before it by a little more than that rounding. See ADR 0009, "Ties".
//
// And which body a section shows where several hold one point of the cut: each has a place that no
// other it touches has, by which the surfaces behind the cut are counted. See ADR 0010.
#pragma once

#include "base/types.h"
#include "math/geometry.h"
#include "scene/scene.h"
#include "shaders/shared/gpu_types.h"

#include <span>
#include <vector>

namespace geo::render {

struct TieBody {
    Aabb box;           // in the world; empty for one with nothing to draw
    double step = 0.0;  // the coarsest step its positions are stored to, in world units
    bool closed = true; // encloses a solid, so a cut through it has a cap
};

/// What a body gives way by, and its place in a cut.
struct Tie {
    u32 rank = 0;      // steps of depth precision (FrameUniforms.tieStep), kMaxTieRank at most
    float give = 0.0f; // along its normals, in world units: only for bodies that nearly coincide
    u32 place = 0;     // of those holding a point of a cut, the one in the lowest place shows
};

/// Each body's tie. A body's rank is past that of every earlier one it shares space with, so parts
/// that only touch, and parts alone, keep rank 0 and are drawn where they are. Of two that nearly
/// coincide, as copies and revisions do, the later also gives way by the steps both are stored to,
/// since their vertices are rounded to different grids; and no body gives way by less than an
/// earlier one it shares space with, or the two would pull against each other.
///
/// In a cut the earlier body goes first too, unless the later lies inside it, by their boxes: then
/// the inner one does, as it would show nowhere otherwise. Closed bodies that share space, or
/// touch, differ in place, below `places`; past that many in one spot, some share the last.
///
/// Work is bounded: in a scene of very many bodies in one spot, those past the bound keep 0.
std::vector<Tie> breakTies(std::span<const TieBody> bodies, u32 places = kCapPlaces);

/// A tie as the bits of GpuOccurrence.flags from kOccurrencePlaceShift up.
u32 packTie(Tie tie);

/// The ties of a scene's occurrences, packed, in global order. An annotation's meshes are ordered
/// among themselves, and the open files' parts behind all of them, so a mesh lying on a part's
/// face shows. Kept from one call to the next while nothing placed changes, since a scene is
/// synced for every segment that arrives and every change to its drawings.
class SceneTies {
public:
    std::span<const u32> update(const scene::Scene& scene);
    /// How many places in a cut the scene's bodies take up: one more than the highest.
    u32 places() const { return places_; }

private:
    struct Group {
        u64 key = 0;
        std::vector<Tie> ties;
        double step = 0.0; // the coarsest of its bodies'
    };
    Group parts_, meshes_;
    std::vector<u32> packed_;
    u32 places_ = 1;
};

} // namespace geo::render
