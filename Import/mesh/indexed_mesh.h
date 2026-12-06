// Turns unconnected triangles into an indexed mesh with faces and smooth normals.
#pragma once

#include "base/types.h"
#include "mesh/triangle_soup.h"

#include <vector>

namespace geo::import {

/// A mesh ready for packing. Vertices are split per smoothing group, so a crease stays sharp, and a
/// vertex belongs to exactly one face.
struct IndexedMesh {
    std::vector<float> positions;  // xyz per vertex
    std::vector<float> normals;    // unit xyz per vertex
    std::vector<u32> faceOfVertex; // one per vertex
    std::vector<u32> indices;      // three per triangle
    /// Each triangle's number in its file, where it is not its place: see TriangleSoup::numbers.
    std::vector<u32> numbers;
    /// Each vertex's point, where the soup gave its corners' (TriangleSoup::cornerSources): the
    /// first corner welded into it. Empty otherwise.
    std::vector<u32> sources;
    u32 faceCount = 0;
    bool closed = false; // every edge is shared by exactly two triangles
    /// Face ids are already in spatial order and must not change, as with STEP faces, whose ids
    /// have to survive refinement.
    bool faceOrderIsFixed = false;
    /// The coarsest grid step that keeps the geometry's tolerance, or zero to judge from edges.
    float maxGridStep = 0.0f;

    usize vertexCount() const { return faceOfVertex.size(); }
    usize triangleCount() const { return indices.size() / 3; }
};

struct RegionOptions {
    /// Triangles meeting at less than this angle share a smoothing group.
    float creaseDegrees = 30.0f;
    /// Upper bound on large pick faces. Smaller regions merge into neighbours, so a noisy scan gets
    /// a usable number of hoverable faces, while its creases remain sharp.
    u32 maxLargeFaces = 20000;
    /// A scan's noise: a spike, a pit, a sliver or a flipped triangle on a smooth surface makes a
    /// smoothing group of its own, whose border would be drawn as a short dark stroke. Groups of
    /// fewer triangles than this, together no more than this, closed, and bordered all round by one
    /// group at least 16 times their size, join it, unless they are flat as a CAD part's faces are
    /// (a quarter, and at least 3, of their neighbouring triangles coplanar). 0 keeps every group.
    u32 islandTriangles = 128;
};

/// Takes the soup, whose corners it frees once they are welded: pass it with std::move where it is
/// large, and nothing else needs it.
IndexedMesh buildIndexedMesh(TriangleSoup soup, const RegionOptions& options = {});

} // namespace geo::import
