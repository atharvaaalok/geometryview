// The geometry queries' measures (ADR 0023, X10), over bodies read back from their cache records
// (model/body_mesh.h) and placed as drawn: a box from the points, each face's area, centre and
// normal, the surface's normal at a point, and the nearest points of two sets of triangles.
// Nothing here is kept between questions.
#pragma once

#include "base/types.h"
#include "math/geometry.h"
#include "model/body_mesh.h"

#include <array>
#include <optional>
#include <span>
#include <vector>

namespace geo::model {

/// A body as drawn: its triangles, and the occurrence's placement (three columns, then the move).
struct PlacedBody {
    const BodyMesh* mesh = nullptr;
    std::array<float, 12> transform{};
};

/// A point of a body, placed.
Vec3 place(const std::array<float, 12>& t, const std::array<float, 3>& p);
/// A normal of a body, placed: turned by the inverse transpose of the placement, made unit.
Vec3 turn(const std::array<float, 12>& t, const std::array<float, 3>& n);

/// The box of the bodies' points, placed; nothing if they have none.
std::optional<Aabb> pointsBox(std::span<const PlacedBody> bodies);

/// A face's measures, placed.
struct FaceMeasure {
    u32 face = 0; // within its definition
    double area = 0.0;
    Vec3 center{}; // its triangles' centres, weighted by area
    /// Where the face is flat: every point's normal within a thousandth of the rest's.
    std::optional<Vec3> normal;
};

/// Every face of a body that has triangles, in the order of its faces.
std::vector<FaceMeasure> measureFaces(const PlacedBody& body);

/// The surface's normal at `point`, on face `face` of a body: its points' normals, weighted where
/// `point` falls on the nearest of the face's triangles. Nothing if the face has no triangles.
std::optional<Vec3> normalAt(const PlacedBody& body, u32 face, Vec3 point);

/// Triangles placed, for the nearest points of two sets.
struct TriangleSet {
    std::vector<std::array<simd_float3, 3>> triangles;

    /// Adds a body's triangles, or only those on `faces` where it is given.
    void add(const PlacedBody& body, std::span<const u32> faces = {});
};

/// The nearest points of two sets of triangles, and how far apart they are: 0 where they touch or
/// cross, with a point they share.
struct Nearest {
    double distance = 0.0;
    Vec3 from{}; // on the first set
    Vec3 to{};   // on the second
};

/// Nothing if either set is empty.
std::optional<Nearest> nearest(const TriangleSet& a, const TriangleSet& b);

/// The nearest points of two triangles; exposed for its tests.
Nearest nearestOfTriangles(const std::array<Vec3, 3>& a, const std::array<Vec3, 3>& b);

} // namespace geo::model
