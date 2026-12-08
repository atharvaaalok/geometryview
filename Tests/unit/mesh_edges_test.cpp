// A drawn mesh's own edges (annotate/mesh_edges.h): its creases and border found once, welded as
// the importer welds it, joined into lines; and its outline from an eye, through its placement.
#include "annotate/mesh_edges.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

using namespace geo;
using namespace geo::annotate;

namespace {

struct Mesh {
    std::vector<Point> points;
    std::vector<u32> triangles;
};

// A box, each face its own four points, as a file's faces often are: welded, eight.
Mesh box() {
    const double c[8][3] = {{0, 0, 0}, {2, 0, 0}, {2, 2, 0}, {0, 2, 0},
                            {0, 0, 2}, {2, 0, 2}, {2, 2, 2}, {0, 2, 2}};
    const u32 faces[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4},
                             {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
    Mesh m;
    for (const auto& f : faces) {
        const u32 base = u32(m.points.size());
        for (const u32 k : f) {
            m.points.push_back({c[k][0], c[k][1], c[k][2]});
        }
        m.triangles.insert(m.triangles.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    return m;
}

// The side of a cylinder about z, `n` facets round, radius `r`, from z 0 to 10, open at both ends.
Mesh tube(u32 n, double r) {
    Mesh m;
    for (u32 k = 0; k < n; ++k) {
        const double a = 2.0 * std::numbers::pi * k / n;
        m.points.push_back({r * std::cos(a), r * std::sin(a), 0});
        m.points.push_back({r * std::cos(a), r * std::sin(a), 10});
    }
    for (u32 k = 0; k < n; ++k) {
        const u32 a = 2 * k, b = 2 * ((k + 1) % n);
        m.triangles.insert(m.triangles.end(), {a, b, b + 1, a, b + 1, a + 1});
    }
    return m;
}

usize edgeCount(const std::vector<EdgeLine>& lines) {
    usize count = 0;
    for (const EdgeLine& line : lines) {
        count += line.points.size() - (line.closed ? 0 : 1);
    }
    return count;
}

constexpr std::array<float, 12> kIdentity = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

} // namespace

TEST_CASE("a box's creases: its twelve edges, welded, and no outline across its faces' diagonals") {
    const Mesh m = box();
    const MeshEdges edges = findMeshEdges(m.points, m.triangles);
    CHECK(edges.points.size() == 8);
    CHECK(edges.planes.size() == 12);
    // Each corner ends three edges, so each edge is a line of its own.
    CHECK(edges.creases.size() == 12);
    CHECK(edgeCount(edges.creases) == 12);
    CHECK(std::none_of(edges.creases.begin(), edges.creases.end(),
                       [](const EdgeLine& l) { return l.closed; }));
    // A face's two triangles meet smoothly along its diagonal, which never turns away.
    CHECK(edges.smooth.size() == 6);
    for (const Eye eye :
         {Eye{simd_make_double3(5, -7, 3), true}, Eye{simd_make_double3(0.3, 0.2, 1), false}}) {
        CHECK(outlineFrom(edges, kIdentity, eye).empty());
    }
}

TEST_CASE("a tube's border is two loops, and its outline two lines where it turns from the eye") {
    const Mesh m = tube(32, 10.0);
    const MeshEdges edges = findMeshEdges(m.points, m.triangles);
    // Facets 11.25 degrees apart meet smoothly: only the ends are edges, each a loop of 32.
    REQUIRE(edges.creases.size() == 2);
    for (const EdgeLine& loop : edges.creases) {
        CHECK(loop.closed);
        CHECK(loop.points.size() == 32);
    }

    // Seen along x from afar: it turns away at y = ±10, along its whole height.
    const std::vector<EdgeLine> side =
        outlineFrom(edges, kIdentity, {simd_make_double3(1, 0, 0), false});
    REQUIRE(side.size() == 2);
    for (const EdgeLine& line : side) {
        CHECK_FALSE(line.closed);
        REQUIRE(line.points.size() == 2);
        const simd_float3 a = edges.points[line.points[0]], b = edges.points[line.points[1]];
        CHECK(std::abs(a.x) < 1e-5f);
        CHECK(std::abs(std::abs(a.y) - 10.0f) < 1e-5f);
        CHECK(a.x == b.x);
        CHECK(a.y == b.y);
        CHECK(std::abs(a.z - b.z) == 10.0f);
    }
    // From above, every facet is seen edge on: none faces the eye, so none turns away.
    CHECK(outlineFrom(edges, kIdentity, {simd_make_double3(0, 0, 1), false}).empty());

    // From a point 100 away, the tangents touch nearer the eye than ±y, at 84.3 degrees round.
    // The facet from 78.75 to 90 degrees leans toward the eye but is seen from behind its plane,
    // so the outline is at its corner nearer the eye.
    const std::vector<EdgeLine> near =
        outlineFrom(edges, kIdentity, {simd_make_double3(100, 0, 5), true});
    REQUIRE(near.size() == 2);
    const float x = float(10.0 * std::cos(78.75 * std::numbers::pi / 180.0));
    for (const EdgeLine& line : near) {
        CHECK(std::abs(edges.points[line.points[0]].x - x) < 1e-4f);
    }
}

TEST_CASE("an outline through a placement: the eye taken into the mesh's own frame") {
    const MeshEdges edges = findMeshEdges(tube(32, 10.0).points, tube(32, 10.0).triangles);
    // Turned a quarter about z and raised: its own x is the world's y.
    const std::array<float, 12> turned = {0, 1, 0, -1, 0, 0, 0, 0, 1, 0, 0, 100};
    const std::vector<EdgeLine> lines =
        outlineFrom(edges, turned, {simd_make_double3(1, 0, 0), false});
    REQUIRE(lines.size() == 2);
    for (const EdgeLine& line : lines) {
        const simd_float3 a = edges.points[line.points[0]];
        CHECK(std::abs(std::abs(a.x) - 10.0f) < 1e-5f); // its own x: the world's ±y
        CHECK(std::abs(a.y) < 1e-5f);
    }
    // Mirrored, the same; flattened, none.
    const std::array<float, 12> mirrored = {0, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0};
    CHECK(outlineFrom(edges, mirrored, {simd_make_double3(1, 0, 0), false}).size() == 2);
    const std::array<float, 12> flat = {1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    CHECK(outlineFrom(edges, flat, {simd_make_double3(1, 0, 0), false}).empty());
}

TEST_CASE("edges join into lines where a point ends two; loops close; a fork ends them") {
    // 0-1-2 open; 3-4-5-3 a loop; 6 a fork of three.
    const std::vector<std::array<u32, 2>> edges = {{1, 0}, {1, 2}, {3, 4}, {5, 4},
                                                   {5, 3}, {6, 7}, {6, 8}, {9, 6}};
    const std::vector<EdgeLine> lines = joinEdges(edges);
    REQUIRE(lines.size() == 5);
    usize open = 0, loops = 0;
    for (const EdgeLine& line : lines) {
        if (line.closed) {
            ++loops;
            CHECK(line.points.size() == 3);
        } else {
            ++open;
        }
    }
    CHECK(loops == 1);
    CHECK(open == 4); // 0-1-2, and the fork's three
    const auto path = std::find_if(lines.begin(), lines.end(), [](const EdgeLine& l) {
        return l.points.size() == 3 && !l.closed;
    });
    REQUIRE(path != lines.end());
    CHECK(path->points[1] == 1);
    CHECK(joinEdges({}).empty());
}

TEST_CASE("a mesh's edges: where three triangles meet, a crease; a triangle of no area, none") {
    // Three fins on one edge, nearly flat to each other, and a sliver whose two corners coincide.
    const std::vector<Point> points = {{0, 0, 0},      {0, 0, 1}, {1, 0, 0}, {-1, 0.01, 0},
                                       {-1, -0.01, 0}, {5, 5, 5}, {5, 5, 5}, {6, 5, 5}};
    const std::vector<u32> triangles = {0, 1, 2, 1, 0, 3, 1, 0, 4, 5, 6, 7};
    const MeshEdges edges = findMeshEdges(points, triangles);
    CHECK(edges.planes.size() == 3); // the sliver has none
    // The shared edge is drawn, as is each fin's border.
    const usize drawn = edgeCount(edges.creases);
    CHECK(drawn == 7);
    CHECK(edges.smooth.empty());
}
