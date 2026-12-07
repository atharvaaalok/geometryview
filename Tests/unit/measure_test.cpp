// The geometry queries' measures (ADR 0023, X10): bodies decoded from their cache records, read in
// memory or from ranges of the file, and the measures made of them.

#include "import.h"
#include "model/body_mesh.h"
#include "model/measure.h"
#include "scene/segment.h"

#include <doctest/doctest.h>
#include <unistd.h>

#include <cmath>
#include <random>
#include <string>
#include <vector>

using namespace geo;

namespace {

// A cache file of an STL, open: its segments, and the file, kept for reading ranges of.
struct MeshFile {
    std::vector<std::shared_ptr<scene::Segment>> segments;
    int fd = -1;

    explicit MeshFile(std::string_view stl) {
        char path[] = "/tmp/geomeasureXXXXXX";
        fd = mkstemp(path);
        REQUIRE(fd >= 0);
        unlink(path);
        import::ImportResult result;
        std::string error;
        REQUIRE(import::importMesh({reinterpret_cast<const u8*>(stl.data()), stl.size()}, fd,
                                   nullptr, result, error));
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
    }
    ~MeshFile() { close(fd); }

    // The finest record of definition 0, and its segment.
    std::pair<const scene::Segment*, const format::DefinitionRecord*> body() const {
        const scene::Segment* at = nullptr;
        const format::DefinitionRecord* found = nullptr;
        for (const auto& segment : segments) {
            for (const format::DefinitionRecord& record : segment->view().definitions) {
                if (record.definition == 0 && (found == nullptr || record.level > found->level)) {
                    at = segment.get();
                    found = &record;
                }
            }
        }
        return {at, found};
    }

    std::vector<u8> read(model::FileRange range) const {
        std::vector<u8> bytes(usize(range.length));
        if (range.length > 0) {
            REQUIRE(pread(fd, bytes.data(), bytes.size(), off_t(range.offset)) ==
                    ssize_t(range.length));
        }
        return bytes;
    }
};

std::string facet(std::array<double, 3> a, std::array<double, 3> b, std::array<double, 3> c) {
    std::string out = "facet normal 0 0 0\nouter loop\n";
    for (const auto& p : {a, b, c}) {
        out += "vertex " + std::to_string(p[0]) + " " + std::to_string(p[1]) + " " +
               std::to_string(p[2]) + "\n";
    }
    return out + "endloop\nendfacet\n";
}

// A box from `lo` to `hi`, its faces wound counter-clockwise from outside.
std::string boxStl(std::array<double, 3> lo, std::array<double, 3> hi) {
    const auto p = [&](int i) {
        return std::array{i & 1 ? hi[0] : lo[0], i & 2 ? hi[1] : lo[1], i & 4 ? hi[2] : lo[2]};
    };
    const int quads[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4},
                             {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    std::string out = "solid box\n";
    for (const auto& q : quads) {
        out += facet(p(q[0]), p(q[1]), p(q[2]));
        out += facet(p(q[0]), p(q[2]), p(q[3]));
    }
    return out + "endsolid box\n";
}

constexpr std::array<float, 12> kIdentity = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

model::BodyMesh decoded(const MeshFile& file) {
    const auto [segment, record] = file.body();
    REQUIRE(record != nullptr);
    const std::optional<model::BodyBytes> bytes = model::bodyInMemory(*segment, *record);
    REQUIRE(bytes.has_value());
    model::BodyMesh mesh;
    std::string error;
    REQUIRE_MESSAGE(model::decode(*bytes, mesh, error), error);
    return mesh;
}

double area(const model::BodyMesh& mesh) {
    double sum = 0.0;
    for (const auto& t : mesh.triangles) {
        const auto v = [&](u32 i) {
            return simd_make_double3(mesh.points[i][0], mesh.points[i][1], mesh.points[i][2]);
        };
        sum += 0.5 * simd_length(simd_cross(v(t[1]) - v(t[0]), v(t[2]) - v(t[0])));
    }
    return sum;
}

} // namespace

TEST_CASE("a body decodes from its records as the GPU draws it") {
    const MeshFile file(boxStl({0, 0, 0}, {2, 3, 4}));
    const model::BodyMesh mesh = decoded(file);
    CHECK(mesh.triangles.size() == 12);
    CHECK(area(mesh) == doctest::Approx(2.0 * (2 * 3 + 3 * 4 + 2 * 4)));
    CHECK(mesh.points.size() == mesh.normals.size());
    CHECK(mesh.points.size() == mesh.pointFaces.size());
    for (usize i = 0; i < mesh.points.size(); ++i) {
        const auto& n = mesh.normals[i];
        CHECK(std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) == doctest::Approx(1.0));
        CHECK(mesh.pointFaces[i] < mesh.faceCount);
    }
    // Wound from outside: each triangle's normal points away from the middle.
    for (const auto& t : mesh.triangles) {
        const auto v = [&](u32 i) {
            return simd_make_double3(mesh.points[i][0], mesh.points[i][1], mesh.points[i][2]);
        };
        const Vec3 n = simd_cross(v(t[1]) - v(t[0]), v(t[2]) - v(t[0]));
        const Vec3 out = (v(t[0]) + v(t[1]) + v(t[2])) / 3.0 - simd_make_double3(1, 1.5, 2);
        CHECK(simd_dot(n, out) > 0.0);
    }
}

TEST_CASE("a body read from ranges of its cache file decodes as the one in memory") {
    const MeshFile file(boxStl({-1, 0, 5}, {1, 2, 6}));
    const auto [segment, record] = file.body();
    REQUIRE(record != nullptr);
    const std::optional<model::BodyRanges> ranges = model::bodyInFile(*segment, *record);
    REQUIRE(ranges.has_value());
    const std::vector<u8> vertices = file.read(ranges->vertices);
    const std::vector<u8> highBits = file.read(ranges->highBits);
    const std::vector<u8> triangles = file.read(ranges->triangles);
    const std::vector<u8> faces = file.read(ranges->faces);
    const std::optional<model::BodyBytes> bytes =
        model::bodyFromRead(*segment, *record, vertices, highBits, triangles, faces);
    REQUIRE(bytes.has_value());
    model::BodyMesh read;
    std::string error;
    REQUIRE_MESSAGE(model::decode(*bytes, read, error), error);
    const model::BodyMesh held = decoded(file);
    CHECK(read.points == held.points);
    CHECK(read.normals == held.normals);
    CHECK(read.triangles == held.triangles);
    CHECK(read.pointFaces == held.pointFaces);
    CHECK(read.faceCount == held.faceCount);

    // Bytes too few for the record are refused, not read past.
    const std::vector<u8> short_(triangles.begin(), triangles.end() - 4);
    CHECK_FALSE(model::bodyFromRead(*segment, *record, vertices, highBits, short_, faces));
}

TEST_CASE("a body's faces measured: area, centre and, where flat, the normal") {
    const MeshFile file(boxStl({0, 0, 0}, {2, 3, 4}));
    const model::BodyMesh mesh = decoded(file);
    // Placed one along x and turned a quarter about z: x to y, y to -x.
    const std::array<float, 12> turned = {0, 1, 0, -1, 0, 0, 0, 0, 1, 10, 0, 0};
    const model::PlacedBody body{&mesh, turned};
    const std::vector<model::FaceMeasure> faces = model::measureFaces(body);
    double total = 0.0;
    for (const model::FaceMeasure& face : faces) {
        total += face.area;
        REQUIRE(face.normal.has_value());
        CHECK(simd_length(*face.normal) == doctest::Approx(1.0));
    }
    CHECK(total == doctest::Approx(2.0 * (2 * 3 + 3 * 4 + 2 * 4)));
    // The top, at z = 4, wherever its triangles fall among the faces.
    bool top = false;
    for (const model::FaceMeasure& face : faces) {
        if (face.normal->z > 0.999) {
            top = true;
            CHECK(face.center.z == doctest::Approx(4.0));
            CHECK(face.center.x == doctest::Approx(10.0 - 1.5));
            CHECK(face.center.y == doctest::Approx(1.0));
        }
    }
    CHECK(top);
    // The box of its points, placed.
    const std::optional<Aabb> box = model::pointsBox(std::span(&body, 1));
    REQUIRE(box.has_value());
    CHECK(box->min.x == doctest::Approx(7.0));
    CHECK(box->max.x == doctest::Approx(10.0));
    CHECK(box->min.y == doctest::Approx(0.0));
    CHECK(box->max.y == doctest::Approx(2.0));
    CHECK(box->max.z == doctest::Approx(4.0));
}

TEST_CASE("normals stay square to their surface under any placement, a mirror's included") {
    const std::array<float, 3> up = {0, 0, 1};
    // Stretched along x: a slanted normal leans the other way.
    const std::array<float, 12> stretch = {4, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    const std::array<float, 3> slant = {float(M_SQRT1_2), 0, float(M_SQRT1_2)};
    const Vec3 n = model::turn(stretch, slant);
    // The plane x + z = 0 becomes x/4 + z = 0, whose normal is (1/4, 0, 1), made unit.
    const Vec3 expected = simd_normalize(simd_make_double3(0.25, 0, 1));
    CHECK(n.x == doctest::Approx(expected.x));
    CHECK(n.z == doctest::Approx(expected.z));
    // Mirrored in z: the top's normal points down, as the mirrored surface faces.
    const std::array<float, 12> mirror = {1, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0};
    CHECK(model::turn(mirror, up).z == doctest::Approx(-1.0));
    CHECK(model::turn(kIdentity, up).z == doctest::Approx(1.0));
}

TEST_CASE("the surface's normal under a point blends its triangle's") {
    const MeshFile file(boxStl({0, 0, 0}, {1, 1, 1}));
    const model::BodyMesh mesh = decoded(file);
    const model::PlacedBody body{&mesh, kIdentity};
    // The face whose points face +x, found from the mesh.
    std::optional<u32> side;
    for (usize i = 0; i < mesh.points.size(); ++i) {
        if (mesh.normals[i][0] > 0.999f) {
            side = mesh.pointFaces[i];
        }
    }
    REQUIRE(side.has_value());
    const std::optional<Vec3> n = model::normalAt(body, *side, simd_make_double3(1.0, 0.3, 0.6));
    REQUIRE(n.has_value());
    CHECK(n->x == doctest::Approx(1.0));
    CHECK_FALSE(model::normalAt(body, mesh.faceCount + 3, simd_make_double3(0, 0, 0)));
}

TEST_CASE("two triangles' nearest points: apart, edge to edge, crossing and touching") {
    const auto v = [](double x, double y, double z) { return simd_make_double3(x, y, z); };
    // Parallel, one above the other.
    const std::array<Vec3, 3> floor = {v(0, 0, 0), v(2, 0, 0), v(0, 2, 0)};
    model::Nearest n = model::nearestOfTriangles(floor, {v(0, 0, 3), v(1, 0, 3), v(0, 1, 3)});
    CHECK(n.distance == doctest::Approx(3.0));
    CHECK(n.to.z == doctest::Approx(3.0));
    CHECK(n.from.z == doctest::Approx(0.0));
    // A corner above the middle of the other.
    n = model::nearestOfTriangles(floor, {v(0.5, 0.5, 1), v(3, 3, 5), v(3, -3, 5)});
    CHECK(n.distance == doctest::Approx(1.0));
    CHECK(n.from.x == doctest::Approx(0.5));
    CHECK(n.from.y == doctest::Approx(0.5));
    // Edge to edge: the floor's hypotenuse, and an upright side beyond it, square to it.
    n = model::nearestOfTriangles(floor, {v(1.5, 1.5, -1), v(1.5, 1.5, 1), v(5, 5, 0)});
    CHECK(n.distance == doctest::Approx(std::sqrt(0.5)));
    CHECK(n.from.x == doctest::Approx(1.0));
    CHECK(n.from.y == doctest::Approx(1.0));
    CHECK(n.to.z == doctest::Approx(0.0));
    // Through the floor.
    n = model::nearestOfTriangles(floor, {v(0.5, 0.5, -1), v(0.5, 0.5, 1), v(0.6, 0.4, 1)});
    CHECK(n.distance == 0.0);
    CHECK(n.from.z == doctest::Approx(0.0));
    // Sharing a side.
    n = model::nearestOfTriangles(floor, {v(2, 0, 0), v(0, 2, 0), v(2, 2, 0)});
    CHECK(n.distance == doctest::Approx(0.0));
    // A triangle with no area: its longest side.
    n = model::nearestOfTriangles(floor, {v(-1, 1, 1), v(-1, 1, 1), v(-1, 1, 1)});
    CHECK(n.distance == doctest::Approx(std::sqrt(2.0)));
}

TEST_CASE("the nearest points of two sets, by boxes, are those of every pair") {
    std::mt19937 random(12);
    std::uniform_real_distribution<float> at(-10.0f, 10.0f), near(-1.0f, 1.0f);
    const auto cloud = [&](simd_float3 centre, usize count) {
        model::TriangleSet set;
        for (usize i = 0; i < count; ++i) {
            const simd_float3 c = centre + simd_make_float3(at(random), at(random), at(random));
            set.triangles.push_back(
                {c + simd_make_float3(near(random), near(random), near(random)),
                 c + simd_make_float3(near(random), near(random), near(random)),
                 c + simd_make_float3(near(random), near(random), near(random))});
        }
        return set;
    };
    const auto everyPair = [](const model::TriangleSet& a, const model::TriangleSet& b) {
        double best = INFINITY;
        const auto corners = [](const std::array<simd_float3, 3>& t) {
            return std::array{simd_make_double3(t[0].x, t[0].y, t[0].z),
                              simd_make_double3(t[1].x, t[1].y, t[1].z),
                              simd_make_double3(t[2].x, t[2].y, t[2].z)};
        };
        for (const auto& x : a.triangles) {
            for (const auto& y : b.triangles) {
                best = std::min(best, model::nearestOfTriangles(corners(x), corners(y)).distance);
            }
        }
        return best;
    };
    for (const float gap : {30.0f, 18.0f, 0.0f}) {
        const model::TriangleSet a = cloud(simd_make_float3(0, 0, 0), 300);
        const model::TriangleSet b = cloud(simd_make_float3(gap, gap * 0.5f, 0), 200);
        const std::optional<model::Nearest> found = model::nearest(a, b);
        REQUIRE(found.has_value());
        CHECK(found->distance == doctest::Approx(everyPair(a, b)).epsilon(1e-9));
        CHECK(simd_distance(found->from, found->to) == doctest::Approx(found->distance));
    }
    CHECK_FALSE(model::nearest(model::TriangleSet{}, cloud(simd_make_float3(0, 0, 0), 3)));
}

TEST_CASE("two placed boxes: their distance, and their faces' alone") {
    const MeshFile file(boxStl({0, 0, 0}, {1, 1, 1}));
    const model::BodyMesh mesh = decoded(file);
    const std::array<float, 12> moved = {1, 0, 0, 0, 1, 0, 0, 0, 1, 3, 0.5f, 0};
    model::TriangleSet a, b;
    a.add({&mesh, kIdentity});
    b.add({&mesh, moved});
    const std::optional<model::Nearest> found = model::nearest(a, b);
    REQUIRE(found.has_value());
    CHECK(found->distance == doctest::Approx(2.0));
    CHECK(found->from.x == doctest::Approx(1.0));
    CHECK(found->to.x == doctest::Approx(3.0));

    // Only the far box's far side: x = 4.
    std::vector<u32> far;
    for (usize i = 0; i < mesh.points.size(); ++i) {
        if (mesh.normals[i][0] > 0.999f) {
            far.push_back(mesh.pointFaces[i]);
        }
    }
    REQUIRE_FALSE(far.empty());
    model::TriangleSet side;
    side.add({&mesh, moved}, far);
    CHECK_FALSE(side.triangles.empty());
    CHECK(side.triangles.size() < b.triangles.size());
    const std::optional<model::Nearest> toSide = model::nearest(a, side);
    REQUIRE(toSide.has_value());
    CHECK(toSide->distance == doctest::Approx(3.0));
}
