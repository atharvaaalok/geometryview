// Strokes for the GPU (MarkSegment, gpu_types.h) and meshes for an importer to pack
// (format/mesh_request.h), as whoever draws on the model writes them: the kit's layers and
// extensions' drawings (ADR 0023, decision 1).
#pragma once

#include "annotate/drawing.h"
#include "annotate/marks.h"
#include "base/types.h"
#include "format/mesh_request.h"
#include "math/geometry.h"
#include "shaders/shared/gpu_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace geo::annotate {

/// A placement: three columns, then the translation, as the cache keeps it.
using Frame = std::array<float, 12>;
inline constexpr Frame kIdentityFrame = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

/// `p` placed by `frame`.
Vec3 placed(const Frame& frame, Vec3 p);

/// A stroke's flags for standing off its points (MarkStand) by `points`, toward the side facing
/// up the screen.
inline u32 standing(MarkStand stand, float points) {
    const i32 quarters = i32(std::lround(std::clamp(points, -2047.0f, 2047.0f) * 4.0f));
    return (u32(stand) << kMarkStandShift) | ((u32(quarters) & 0x3FFFu) << kMarkOffsetShift);
}

/// What an extension's stroke gives beyond its flags: MarkSegment's width in points (in b.w),
/// colour and look word. All 0 for the kit's, which look as their tone and role say.
struct StrokeLook {
    float width = 0.0f;
    u32 color = 0;
    u32 look = 0;
    bool operator==(const StrokeLook&) const = default;
};

/// Writes strokes into `out`, each of the item `mark` with `flags` and `look`, and keeps the box
/// round those in the model (not those anchored on the view, kMarkView).
class StrokeWriter {
public:
    StrokeWriter(Marks& out, u32 mark, u32 flags, StrokeLook look = {});

    void stroke(Vec3 a, Vec3 b, double along, u32 stroke, u32 more = 0);
    /// Straight strokes through `points`, the length along them running on from one to the next,
    /// each end that turns less than 12 degrees into its neighbour marked smooth. A drawing turns
    /// the same seen from anywhere, near enough, so this is known here, once. `more` goes into
    /// each stroke's flags.
    void line(std::span<const Vec3> points, bool closed, u32 more = 0);

    /// The box of the strokes written in the model, if any were.
    std::optional<Aabb> bounds() const {
        return any_ ? std::optional<Aabb>(bounds_) : std::nullopt;
    }

private:
    void include(Vec3 p);

    Marks& out_;
    u32 mark_;
    u32 flags_;
    StrokeLook look_;
    Aabb bounds_{};
    bool any_ = false;
};

/// The meshes of a request, gathered array by array, and written once all are in.
class MeshRequestWriter {
public:
    /// Adds a mesh at its placements, unless that would take the request past a limit.
    bool add(std::span<const Point> points, std::span<const u32> triangles,
             std::span<const Frame> placements);
    bool empty() const { return meshes_.empty(); }
    /// The request, or nothing with no meshes.
    std::vector<u8> write() const;

private:
    std::vector<format::MeshRequestMesh> meshes_;
    std::vector<Frame> placements_;
    std::vector<float> points_;
    std::vector<u32> indices_;
};

} // namespace geo::annotate
