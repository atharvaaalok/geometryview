#include "mesh/indexed_mesh.h"

#include <array>

#include <cmath>
#include <doctest/doctest.h>
#include <numbers>
#include <set>
#include <vector>

using namespace geo;
using namespace geo::import;

namespace {

void addQuad(std::vector<float>& corners, std::array<float, 3> a, std::array<float, 3> b,
             std::array<float, 3> c, std::array<float, 3> d) {
    for (const auto& p : {a, b, c, a, c, d}) {
        corners.insert(corners.end(), p.begin(), p.end());
    }
}

TriangleSoup cube() {
    TriangleSoup soup;
    auto& c = soup.corners;
    addQuad(c, {0, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 0}); // bottom
    addQuad(c, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}); // top
    addQuad(c, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}); // front
    addQuad(c, {0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}); // back
    addQuad(c, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0}); // left
    addQuad(c, {1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}); // right
    return soup;
}

// A closed cylinder side with `segments` facets, each split into two triangles.
TriangleSoup tube(int segments) {
    TriangleSoup soup;
    const float step = 6.2831853f / float(segments);
    for (int i = 0; i < segments; ++i) {
        const float a = step * float(i), b = step * float((i + 1) % segments);
        const std::array<float, 3> p0{std::cos(a), std::sin(a), 0}, p1{std::cos(b), std::sin(b), 0};
        const std::array<float, 3> p2{std::cos(b), std::sin(b), 1}, p3{std::cos(a), std::sin(a), 1};
        addQuad(soup.corners, p0, p1, p2, p3);
    }
    return soup;
}

} // namespace

TEST_CASE("a cube has six faces and keeps its creases sharp") {
    const IndexedMesh mesh = buildIndexedMesh(cube());
    CHECK(mesh.faceCount == 6);
    CHECK(mesh.triangleCount() == 12);
    CHECK(mesh.vertexCount() == 24);
    for (usize v = 0; v < mesh.vertexCount(); ++v) {
        const float* n = mesh.normals.data() + v * 3;
        CHECK(std::fabs(n[0]) + std::fabs(n[1]) + std::fabs(n[2]) == doctest::Approx(1.0f));
    }
}

TEST_CASE("a finely faceted cylinder is one smooth face") {
    const IndexedMesh mesh = buildIndexedMesh(tube(64));
    CHECK(mesh.faceCount == 1);
    CHECK(mesh.vertexCount() == 128);
    for (usize v = 0; v < mesh.vertexCount(); ++v) {
        const float* p = mesh.positions.data() + v * 3;
        const float* n = mesh.normals.data() + v * 3;
        CHECK(n[0] == doctest::Approx(p[0]).epsilon(0.01));
        CHECK(n[1] == doctest::Approx(p[1]).epsilon(0.01));
        CHECK(n[2] == doctest::Approx(0.0f).epsilon(0.01));
    }
}

TEST_CASE("a coarse cylinder stays faceted") {
    CHECK(buildIndexedMesh(tube(6)).faceCount == 6);
}

TEST_CASE("positive and negative zero weld together") {
    TriangleSoup soup;
    soup.corners = {0.0f, 0, 0, 1, 0, 0, 0, 1, 0, -0.0f, 0, 0, 0, 1, 0, -1, 0, 0};
    const IndexedMesh mesh = buildIndexedMesh(soup);
    CHECK(mesh.vertexCount() == 4);
    CHECK(mesh.faceCount == 1);
}

TEST_CASE("triangles that collapse to a line are removed") {
    TriangleSoup soup;
    soup.corners = {0, 0, 0, 1, 0, 0, 0, 1, 0, 5, 5, 5, 5, 5, 5, 6, 6, 6};
    const IndexedMesh mesh = buildIndexedMesh(soup);
    CHECK(mesh.triangleCount() == 1);
}

TEST_CASE("every vertex belongs to one face and all faces are used") {
    const IndexedMesh mesh = buildIndexedMesh(cube());
    std::set<u32> used(mesh.faceOfVertex.begin(), mesh.faceOfVertex.end());
    CHECK(used.size() == mesh.faceCount);
    for (usize t = 0; t < mesh.triangleCount(); ++t) {
        const u32 face = mesh.faceOfVertex[mesh.indices[t * 3]];
        CHECK(mesh.faceOfVertex[mesh.indices[t * 3 + 1]] == face);
        CHECK(mesh.faceOfVertex[mesh.indices[t * 3 + 2]] == face);
    }
}

TEST_CASE("small regions merge into neighbours but creases stay sharp") {
    // Cube plus a fine tube: with a low face limit the small cube faces merge.
    TriangleSoup soup = cube();
    RegionOptions options;
    options.maxLargeFaces = 1; // every region below the whole mesh counts as small
    const IndexedMesh mesh = buildIndexedMesh(soup, options);
    CHECK(mesh.faceCount == 1);
    CHECK(mesh.vertexCount() == 24); // normals are still split at the creases
}

TEST_CASE("separate pieces never merge") {
    TriangleSoup soup = cube();
    TriangleSoup other = cube();
    for (usize i = 0; i < other.corners.size(); i += 3) {
        other.corners[i] += 5.0f;
    }
    soup.corners.insert(soup.corners.end(), other.corners.begin(), other.corners.end());
    RegionOptions options;
    options.maxLargeFaces = 1;
    CHECK(buildIndexedMesh(soup, options).faceCount == 2);
}

TEST_CASE("a connected noisy surface breaks into many faces, not one") {
    // A ridged strip where each ridge is a sharp crease, so every triangle starts in its own small
    // group. Merging must stop once regions are big enough rather than chaining into a single face.
    TriangleSoup soup;
    constexpr int kRidges = 1000;
    for (int i = 0; i < kRidges; ++i) {
        const float x = float(i), height = i % 2 == 0 ? 0.0f : 1.0f;
        const float nextHeight = i % 2 == 0 ? 1.0f : 0.0f;
        addQuad(soup.corners, {x, 0, height}, {x + 1, 0, nextHeight}, {x + 1, 1, nextHeight},
                {x, 1, height});
    }
    RegionOptions options;
    options.maxLargeFaces = 50; // regions under 40 triangles count as small
    const IndexedMesh mesh = buildIndexedMesh(soup, options);
    CHECK(mesh.faceCount > 10);
    CHECK(mesh.faceCount <= 1000);
}

TEST_CASE("a cube is closed and a single triangle is open") {
    CHECK(buildIndexedMesh(cube()).closed);
    TriangleSoup soup;
    soup.corners = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    CHECK_FALSE(buildIndexedMesh(soup).closed);
}

namespace {

using Point = std::array<float, 3>;

void addTriangle(TriangleSoup& soup, Point a, Point b, Point c) {
    for (const Point& p : {a, b, c}) {
        soup.corners.insert(soup.corners.end(), p.begin(), p.end());
    }
}

// A sphere of `segments` around and `rings` from pole to pole, smooth enough to be one group, its
// points kept so a test can move one: noise on a scanned surface.
struct Sphere {
    int segments, rings;
    // The north pole, a row of `segments` for each ring between, the south.
    std::vector<Point> points;

    Sphere(int s, int r) : segments(s), rings(r) {
        points.push_back({0, 0, 1});
        for (int ring = 1; ring < rings; ++ring) {
            const float theta = std::numbers::pi_v<float> * float(ring) / float(rings);
            for (int i = 0; i < segments; ++i) {
                const float phi = 2.0f * std::numbers::pi_v<float> * float(i) / float(segments);
                points.push_back({std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi),
                                  std::cos(theta)});
            }
        }
        points.push_back({0, 0, -1});
    }
    Point& at(int ring, int i) { return points[usize(1 + (ring - 1) * segments + i % segments)]; }
    // Moves a point out from the centre, `times` as far.
    void push(int ring, int i, float times) {
        for (float& c : at(ring, i)) {
            c *= times;
        }
    }
    usize pointCount() const { return points.size(); }
    // Its triangles; the one numbered `flipped` turned inside out.
    TriangleSoup soup(int flipped = -1) {
        TriangleSoup soup;
        int n = 0;
        const auto add = [&](Point a, Point b, Point c) {
            if (n++ == flipped) {
                std::swap(b, c);
            }
            addTriangle(soup, a, b, c);
        };
        for (int i = 0; i < segments; ++i) {
            add(points.front(), at(1, i), at(1, i + 1));
            for (int ring = 1; ring + 1 < rings; ++ring) {
                add(at(ring, i), at(ring + 1, i), at(ring + 1, i + 1));
                add(at(ring, i), at(ring + 1, i + 1), at(ring, i + 1));
            }
            add(points.back(), at(rings - 1, i + 1), at(rings - 1, i));
        }
        return soup;
    }
};

// A flat square of `n` by `n` quads, open all round.
std::vector<Point> plateGrid(int n) {
    std::vector<Point> points;
    for (int y = 0; y <= n; ++y) {
        for (int x = 0; x <= n; ++x) {
            points.push_back({float(x), float(y), 0});
        }
    }
    return points;
}

TriangleSoup plate(const std::vector<Point>& points, int n) {
    TriangleSoup soup;
    const auto p = [&](int x, int y) { return points[usize(y * (n + 1) + x)]; };
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            addTriangle(soup, p(x, y), p(x + 1, y), p(x + 1, y + 1));
            addTriangle(soup, p(x, y), p(x + 1, y + 1), p(x, y + 1));
        }
    }
    return soup;
}

} // namespace

// The airway's dark strokes: each was the border of a few noisy triangles the crease angle cut off
// a smooth surface. Joined back, they are drawn as the surface around them, and no vertex is split.
TEST_CASE("a spike or a flipped triangle on a smooth surface joins it") {
    Sphere sphere(32, 16);
    const usize points = sphere.pointCount();
    REQUIRE(buildIndexedMesh(sphere.soup()).faceCount == 1);
    sphere.push(8, 5, 1.6f);
    const IndexedMesh spiked = buildIndexedMesh(sphere.soup());
    CHECK(spiked.faceCount == 1);
    CHECK(spiked.vertexCount() == points);

    Sphere plain(32, 16);
    const IndexedMesh flipped = buildIndexedMesh(plain.soup(300));
    CHECK(flipped.faceCount == 1);
    CHECK(flipped.vertexCount() == points);

    // As before with islands kept: the spike a face of its own, its border split.
    RegionOptions kept;
    kept.islandTriangles = 0;
    const IndexedMesh old = buildIndexedMesh(sphere.soup(), kept);
    CHECK(old.faceCount > 1);
    CHECK(old.vertexCount() > points);
}

TEST_CASE("noise stays its own where it may be a feature: at an edge, large, or on a small part") {
    // Reaching the open side of a sheet: kept.
    std::vector<Point> grid = plateGrid(24);
    grid[25 * 12 + 12][2] = 3.0f; // inside: joins
    CHECK(buildIndexedMesh(plate(grid, 24)).faceCount == 1);
    grid[25 * 12 + 12][2] = 0.0f;
    grid[25 * 0 + 12][2] = 3.0f; // on the edge: kept
    CHECK(buildIndexedMesh(plate(grid, 24)).faceCount > 1);

    // More triangles together than the limit: kept.
    Sphere sphere(32, 16);
    sphere.push(8, 5, 1.6f);
    RegionOptions tight;
    tight.islandTriangles = 4;
    CHECK(buildIndexedMesh(sphere.soup(), tight).faceCount > 1);

    // On a surface less than 16 times its size: kept.
    Sphere coarse(8, 4);
    coarse.push(2, 3, 1.6f);
    CHECK(buildIndexedMesh(coarse.soup()).faceCount > 1);
}

// A CAD program's tessellation: a flat cap, a fan of coplanar triangles, inside a finely divided
// wall many times its size. It is a face, not noise.
TEST_CASE("a flat cap inside a fine wall stays a face") {
    constexpr int kSides = 32, kRows = 20;
    TriangleSoup soup;
    const auto rim = [](int i, float z) {
        const float angle = 2.0f * std::numbers::pi_v<float> * float(i % kSides) / kSides;
        return Point{std::cos(angle), std::sin(angle), z};
    };
    for (int i = 0; i < kSides; ++i) {
        for (int r = 0; r < kRows; ++r) {
            const float z0 = float(r) * 0.1f, z1 = float(r + 1) * 0.1f;
            addTriangle(soup, rim(i, z0), rim(i + 1, z0), rim(i + 1, z1));
            addTriangle(soup, rim(i, z0), rim(i + 1, z1), rim(i, z1));
        }
        addTriangle(soup, {0, 0, 2}, rim(i, 2), rim(i + 1, 2));
    }
    const IndexedMesh mesh = buildIndexedMesh(soup);
    CHECK(mesh.faceCount == 2);
}
