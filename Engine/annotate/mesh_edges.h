// A drawn mesh's own edges (Docs/api/protocol-2.md, "A mesh"): its creases and its border, found
// once as it is set, and its outline, found again for each view. Each is lines through its points,
// so a dash pattern runs on along them, as along a drawn line.
#pragma once

#include "annotate/drawing.h"
#include "base/types.h"
#include "math/geometry.h"

#include <array>
#include <span>
#include <vector>

namespace geo::annotate {

/// Points in order, each joined to the next, and the last to the first if closed.
struct EdgeLine {
    std::vector<u32> points; // places among MeshEdges::points
    bool closed = false;
};

/// Where a face meets another at this angle or more, its edge is a crease: as the importer groups
/// a mesh's triangles into smooth faces (IndexedMeshOptions::creaseDegrees).
inline constexpr double kCreaseDegrees = 30.0;

struct MeshEdges {
    /// The mesh's points, welded: one a place, as the importer welds them.
    std::vector<simd_float3> points;
    /// Its creases, its border (an edge of one triangle), and where more than two triangles meet.
    std::vector<EdgeLine> creases;
    /// For the outline: each edge two triangles share smoothly, by its ends and its triangles; and
    /// each triangle's plane, its unit normal and the plane's offset (dot(normal, p) + w = 0).
    struct Smooth {
        u32 a, b;
        u32 left, right;
    };
    std::vector<Smooth> smooth;
    std::vector<simd_float4> planes;
};

/// The edges of the mesh `points` and `triangles` give, as a drawing gives them. A triangle with
/// two corners at one place has no edges of its own.
MeshEdges findMeshEdges(std::span<const Point> points, std::span<const u32> triangles);

/// Where the eye is: a point in world units, or, in an orthographic view, the way toward it.
struct Eye {
    Vec3 at{};
    bool point = true;
};

/// The outline of `edges`' mesh placed by `frame` (three columns, then the translation), seen from
/// `eye`: where, across a smooth edge, the mesh turns from facing the eye to facing away. As lines
/// through `edges.points`, in the mesh's own frame. None for a frame that flattens it.
std::vector<EdgeLine> outlineFrom(const MeshEdges& edges, const std::array<float, 12>& frame,
                                  const Eye& eye);

/// Edges, each two points' places, joined into lines where a point ends just two of them.
std::vector<EdgeLine> joinEdges(std::span<const std::array<u32, 2>> edges);

} // namespace geo::annotate
