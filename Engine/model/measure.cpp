#include "model/measure.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <queue>

namespace geo::model {
namespace {

constexpr double kInfinity = std::numeric_limits<double>::infinity();

Vec3 vec(const std::array<float, 3>& p) {
    return simd_make_double3(p[0], p[1], p[2]);
}

Vec3 vec(simd_float3 p) {
    return simd_make_double3(p.x, p.y, p.z);
}

// The point of triangle abc nearest p, and its weights on a, b and c (Ericson, Real-Time Collision
// Detection, 5.1.5). A triangle with no area falls back on its longest side.
struct OnTriangle {
    Vec3 point;
    Vec3 weights;
};

OnTriangle onSegment(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 ab = b - a;
    const double length = simd_dot(ab, ab);
    const double t = length > 0.0 ? std::clamp(simd_dot(p - a, ab) / length, 0.0, 1.0) : 0.0;
    return {a + ab * t, simd_make_double3(1.0 - t, t, 0.0)};
}

OnTriangle nearestOnTriangle(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 ab = b - a, ac = c - a, ap = p - a;
    const double d1 = simd_dot(ab, ap), d2 = simd_dot(ac, ap);
    if (d1 <= 0.0 && d2 <= 0.0) {
        return {a, simd_make_double3(1, 0, 0)};
    }
    const Vec3 bp = p - b;
    const double d3 = simd_dot(ab, bp), d4 = simd_dot(ac, bp);
    if (d3 >= 0.0 && d4 <= d3) {
        return {b, simd_make_double3(0, 1, 0)};
    }
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 && d1 - d3 > 0.0) {
        const double v = d1 / (d1 - d3);
        return {a + ab * v, simd_make_double3(1.0 - v, v, 0.0)};
    }
    const Vec3 cp = p - c;
    const double d5 = simd_dot(ab, cp), d6 = simd_dot(ac, cp);
    if (d6 >= 0.0 && d5 <= d6) {
        return {c, simd_make_double3(0, 0, 1)};
    }
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 && d2 - d6 > 0.0) {
        const double w = d2 / (d2 - d6);
        return {a + ac * w, simd_make_double3(1.0 - w, 0.0, w)};
    }
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0.0 && d4 - d3 >= 0.0 && d5 - d6 >= 0.0 && (d4 - d3) + (d5 - d6) > 0.0) {
        const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return {b + (c - b) * w, simd_make_double3(0.0, 1.0 - w, w)};
    }
    const double sum = va + vb + vc;
    if (!(std::abs(sum) > 0.0) || !std::isfinite(sum)) {
        // No area: the nearest of its sides.
        OnTriangle best = onSegment(p, a, b);
        const OnTriangle bc = onSegment(p, b, c);
        const OnTriangle ca = onSegment(p, c, a);
        double nearest = simd_length_squared(p - best.point);
        if (simd_length_squared(p - bc.point) < nearest) {
            nearest = simd_length_squared(p - bc.point);
            best = {bc.point, simd_make_double3(0.0, bc.weights.x, bc.weights.y)};
        }
        if (simd_length_squared(p - ca.point) < nearest) {
            best = {ca.point, simd_make_double3(ca.weights.y, 0.0, ca.weights.x)};
        }
        return best;
    }
    const double v = vb / sum, w = vc / sum;
    return {a + ab * v + ac * w, simd_make_double3(1.0 - v - w, v, w)};
}

// The nearest points of segments p1q1 and p2q2 (Ericson, 5.1.9).
std::pair<Vec3, Vec3> nearestOfSegments(Vec3 p1, Vec3 q1, Vec3 p2, Vec3 q2) {
    const Vec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
    const double a = simd_dot(d1, d1), e = simd_dot(d2, d2), f = simd_dot(d2, r);
    constexpr double kTiny = 1e-30;
    double s = 0.0, t = 0.0;
    if (a <= kTiny && e <= kTiny) {
        return {p1, p2};
    }
    if (a <= kTiny) {
        t = std::clamp(f / e, 0.0, 1.0);
    } else {
        const double c = simd_dot(d1, r);
        if (e <= kTiny) {
            s = std::clamp(-c / a, 0.0, 1.0);
        } else {
            const double b = simd_dot(d1, d2);
            const double denom = a * e - b * b;
            s = denom > 0.0 ? std::clamp((b * f - c * e) / denom, 0.0, 1.0) : 0.0;
            t = (b * s + f) / e;
            if (t < 0.0) {
                t = 0.0;
                s = std::clamp(-c / a, 0.0, 1.0);
            } else if (t > 1.0) {
                t = 1.0;
                s = std::clamp((b - c) / a, 0.0, 1.0);
            }
        }
    }
    return {p1 + d1 * s, p2 + d2 * t};
}

// Where segment pq crosses triangle abc, if it does (Möller and Trumbore, both sides).
std::optional<Vec3> segmentCrosses(Vec3 p, Vec3 q, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 direction = q - p;
    const Vec3 e1 = b - a, e2 = c - a;
    const Vec3 h = simd_cross(direction, e2);
    const double det = simd_dot(e1, h);
    const double scale = simd_length(e1) * simd_length(e2) * simd_length(direction);
    if (!(std::abs(det) > 1e-12 * scale)) {
        return std::nullopt; // parallel: the sides' nearest points find any touch
    }
    const double inverse = 1.0 / det;
    const Vec3 s = p - a;
    const double u = inverse * simd_dot(s, h);
    if (u < 0.0 || u > 1.0) {
        return std::nullopt;
    }
    const Vec3 qv = simd_cross(s, e1);
    const double v = inverse * simd_dot(direction, qv);
    if (v < 0.0 || u + v > 1.0) {
        return std::nullopt;
    }
    const double t = inverse * simd_dot(e2, qv);
    if (t < 0.0 || t > 1.0) {
        return std::nullopt;
    }
    return p + direction * t;
}

// A bounding volume hierarchy over a set's triangles: boxes split at the median of their
// centres along the longest side, four triangles a leaf at most. Built for one question.
struct Bvh {
    struct Node {
        simd_float3 lo, hi;
        u32 first = 0, count = 0; // a leaf's triangles in `order`; 0 for an inner node
        u32 left = 0;             // an inner node's children: left, and left + 1
        u32 depth = 0;
    };
    std::vector<Node> nodes;
    std::vector<u32> order;

    explicit Bvh(const TriangleSet& set) {
        const auto& triangles = set.triangles;
        const usize n = triangles.size();
        order.resize(n);
        std::iota(order.begin(), order.end(), 0u);
        std::vector<simd_float3> centres(n);
        for (usize i = 0; i < n; ++i) {
            centres[i] = (triangles[i][0] + triangles[i][1] + triangles[i][2]) / 3.0f;
        }
        nodes.reserve(n / 2 + 1);
        nodes.push_back({});
        struct Pending {
            u32 node, first, count;
        };
        std::vector<Pending> pending{{0, 0, u32(n)}};
        while (!pending.empty()) {
            const Pending at = pending.back();
            pending.pop_back();
            simd_float3 lo = simd_make_float3(INFINITY, INFINITY, INFINITY), hi = -lo;
            simd_float3 clo = lo, chi = hi;
            for (u32 i = at.first; i < at.first + at.count; ++i) {
                for (const simd_float3& corner : triangles[order[i]]) {
                    lo = simd_min(lo, corner);
                    hi = simd_max(hi, corner);
                }
                clo = simd_min(clo, centres[order[i]]);
                chi = simd_max(chi, centres[order[i]]);
            }
            nodes[at.node].lo = lo;
            nodes[at.node].hi = hi;
            if (at.count <= 4) {
                nodes[at.node].first = at.first;
                nodes[at.node].count = at.count;
                continue;
            }
            const simd_float3 extent = chi - clo;
            const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0
                             : extent.y >= extent.z                       ? 1
                                                                          : 2;
            const u32 half = at.count / 2;
            std::nth_element(order.begin() + at.first, order.begin() + at.first + half,
                             order.begin() + at.first + at.count,
                             [&](u32 x, u32 y) { return centres[x][axis] < centres[y][axis]; });
            const u32 left = u32(nodes.size());
            const u32 depth = nodes[at.node].depth + 1;
            nodes[at.node].left = left;
            Node child;
            child.depth = depth;
            nodes.push_back(child);
            nodes.push_back(child);
            pending.push_back({left, at.first, half});
            pending.push_back({left + 1, at.first + half, at.count - half});
        }
    }
};

double boxGap2(const Bvh::Node& a, const Bvh::Node& b) {
    double sum = 0.0;
    for (int axis = 0; axis < 3; ++axis) {
        const double gap =
            std::max({0.0, double(b.lo[axis]) - a.hi[axis], double(a.lo[axis]) - b.hi[axis]});
        sum += gap * gap;
    }
    return sum;
}

double size2(const Bvh::Node& node) {
    return simd_length_squared(vec(node.hi) - vec(node.lo));
}

std::array<Vec3, 3> corners(const std::array<simd_float3, 3>& t) {
    return {vec(t[0]), vec(t[1]), vec(t[2])};
}

} // namespace

Vec3 place(const std::array<float, 12>& t, const std::array<float, 3>& p) {
    const double x = p[0], y = p[1], z = p[2];
    return simd_make_double3(t[0] * x + t[3] * y + t[6] * z + t[9],
                             t[1] * x + t[4] * y + t[7] * z + t[10],
                             t[2] * x + t[5] * y + t[8] * z + t[11]);
}

Vec3 turn(const std::array<float, 12>& t, const std::array<float, 3>& n) {
    const Vec3 a = simd_make_double3(t[0], t[1], t[2]);
    const Vec3 b = simd_make_double3(t[3], t[4], t[5]);
    const Vec3 c = simd_make_double3(t[6], t[7], t[8]);
    // The inverse transpose, up to its determinant's size: what keeps a normal square to its
    // surface under any placement, a mirror's included.
    const double det = simd_dot(a, simd_cross(b, c));
    const Vec3 turned =
        (simd_cross(b, c) * n[0] + simd_cross(c, a) * n[1] + simd_cross(a, b) * n[2]) *
        (det < 0.0 ? -1.0 : 1.0);
    const double length = simd_length(turned);
    return length > 0.0 ? turned / length : turned;
}

std::optional<Aabb> pointsBox(std::span<const PlacedBody> bodies) {
    Aabb box{simd_make_double3(kInfinity, kInfinity, kInfinity),
             simd_make_double3(-kInfinity, -kInfinity, -kInfinity)};
    bool any = false;
    for (const PlacedBody& body : bodies) {
        for (const std::array<float, 3>& p : body.mesh->points) {
            const Vec3 placed = place(body.transform, p);
            box.min = simd_min(box.min, placed);
            box.max = simd_max(box.max, placed);
            any = true;
        }
    }
    return any ? std::optional(box) : std::nullopt;
}

std::vector<FaceMeasure> measureFaces(const PlacedBody& body) {
    const BodyMesh& mesh = *body.mesh;
    struct Sum {
        double area = 0.0;
        Vec3 weighted{};
        bool any = false;
    };
    std::vector<Sum> sums(mesh.faceCount);
    for (const std::array<u32, 3>& t : mesh.triangles) {
        const u32 face = mesh.pointFaces[t[0]];
        const Vec3 a = place(body.transform, mesh.points[t[0]]);
        const Vec3 b = place(body.transform, mesh.points[t[1]]);
        const Vec3 c = place(body.transform, mesh.points[t[2]]);
        const double area = 0.5 * simd_length(simd_cross(b - a, c - a));
        sums[face].area += area;
        sums[face].weighted += (a + b + c) * (area / 3.0);
        sums[face].any = true;
    }
    // A face is flat where every point's normal is its first's, within the octahedral code's
    // grain (some 0.0001 radians) and a margin: a thousandth of a radian.
    std::vector<std::optional<std::array<float, 3>>> first(mesh.faceCount);
    std::vector<bool> flat(mesh.faceCount, true);
    std::vector<Vec3> normalSum(mesh.faceCount, Vec3{});
    constexpr double kFlat = 0.9999995; // the cosine of a thousandth of a radian
    for (usize p = 0; p < mesh.points.size(); ++p) {
        const u32 face = mesh.pointFaces[p];
        if (face >= mesh.faceCount) {
            continue;
        }
        if (!first[face]) {
            first[face] = mesh.normals[p];
        } else if (simd_dot(vec(*first[face]), vec(mesh.normals[p])) < kFlat) {
            flat[face] = false;
        }
        normalSum[face] += vec(mesh.normals[p]);
    }
    std::vector<FaceMeasure> faces;
    for (u32 f = 0; f < mesh.faceCount; ++f) {
        if (!sums[f].any) {
            continue;
        }
        FaceMeasure measure;
        measure.face = f;
        measure.area = sums[f].area;
        measure.center = sums[f].area > 0.0 ? sums[f].weighted / sums[f].area : Vec3{};
        if (flat[f] && simd_length(normalSum[f]) > 0.0) {
            const Vec3 n = simd_normalize(normalSum[f]);
            measure.normal = turn(body.transform, {float(n.x), float(n.y), float(n.z)});
        }
        faces.push_back(measure);
    }
    return faces;
}

std::optional<Vec3> normalAt(const PlacedBody& body, u32 face, Vec3 point) {
    const BodyMesh& mesh = *body.mesh;
    double best = kInfinity;
    std::optional<Vec3> normal;
    for (const std::array<u32, 3>& t : mesh.triangles) {
        if (mesh.pointFaces[t[0]] != face) {
            continue;
        }
        const Vec3 a = place(body.transform, mesh.points[t[0]]);
        const Vec3 b = place(body.transform, mesh.points[t[1]]);
        const Vec3 c = place(body.transform, mesh.points[t[2]]);
        const OnTriangle on = nearestOnTriangle(point, a, b, c);
        const double gap = simd_length_squared(point - on.point);
        if (gap < best) {
            best = gap;
            const Vec3 blended = vec(mesh.normals[t[0]]) * on.weights.x +
                                 vec(mesh.normals[t[1]]) * on.weights.y +
                                 vec(mesh.normals[t[2]]) * on.weights.z;
            normal = turn(body.transform, {float(blended.x), float(blended.y), float(blended.z)});
        }
    }
    return normal;
}

void TriangleSet::add(const PlacedBody& body, std::span<const u32> faces) {
    const BodyMesh& mesh = *body.mesh;
    std::vector<bool> wanted;
    if (!faces.empty()) {
        wanted.assign(mesh.faceCount, false);
        for (const u32 f : faces) {
            if (f < mesh.faceCount) {
                wanted[f] = true;
            }
        }
    }
    for (const std::array<u32, 3>& t : mesh.triangles) {
        if (!wanted.empty() && !wanted[mesh.pointFaces[t[0]]]) {
            continue;
        }
        std::array<simd_float3, 3> placed{};
        for (int corner = 0; corner < 3; ++corner) {
            const Vec3 p = place(body.transform, mesh.points[t[corner]]);
            placed[corner] = simd_make_float3(float(p.x), float(p.y), float(p.z));
        }
        triangles.push_back(placed);
    }
}

Nearest nearestOfTriangles(const std::array<Vec3, 3>& a, const std::array<Vec3, 3>& b) {
    Nearest best{kInfinity, {}, {}};
    const auto consider = [&](Vec3 from, Vec3 to) {
        const double gap = simd_distance(from, to);
        if (gap < best.distance) {
            best = {gap, from, to};
        }
    };
    for (int i = 0; i < 3; ++i) {
        consider(a[i], nearestOnTriangle(a[i], b[0], b[1], b[2]).point);
        consider(nearestOnTriangle(b[i], a[0], a[1], a[2]).point, b[i]);
    }
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const auto [from, to] = nearestOfSegments(a[i], a[(i + 1) % 3], b[j], b[(j + 1) % 3]);
            consider(from, to);
        }
    }
    if (best.distance > 0.0) {
        // Crossing triangles: a side of one passes through the other.
        for (int i = 0; i < 3; ++i) {
            if (const auto at = segmentCrosses(a[i], a[(i + 1) % 3], b[0], b[1], b[2])) {
                return {0.0, *at, *at};
            }
            if (const auto at = segmentCrosses(b[i], b[(i + 1) % 3], a[0], a[1], a[2])) {
                return {0.0, *at, *at};
            }
        }
    }
    return best;
}

std::optional<Nearest> nearest(const TriangleSet& a, const TriangleSet& b) {
    if (a.triangles.empty() || b.triangles.empty()) {
        return std::nullopt;
    }
    const Bvh ta(a), tb(b);
    // Pairs of nodes, nearest boxes first; among boxes as near, the deepest, so that sets that
    // touch reach a touching pair of triangles before spreading across every touching box.
    struct Pair {
        double gap2;
        u32 depth;
        u32 a, b;
        bool operator>(const Pair& other) const {
            return gap2 != other.gap2 ? gap2 > other.gap2 : depth < other.depth;
        }
    };
    std::priority_queue<Pair, std::vector<Pair>, std::greater<>> pairs;
    pairs.push({boxGap2(ta.nodes[0], tb.nodes[0]), 0, 0, 0});
    Nearest best{kInfinity, {}, {}};
    while (!pairs.empty()) {
        const Pair pair = pairs.top();
        pairs.pop();
        if (pair.gap2 >= best.distance * best.distance) {
            break;
        }
        const Bvh::Node& na = ta.nodes[pair.a];
        const Bvh::Node& nb = tb.nodes[pair.b];
        if (na.count > 0 && nb.count > 0) {
            for (u32 i = na.first; i < na.first + na.count; ++i) {
                const std::array<Vec3, 3> x = corners(a.triangles[ta.order[i]]);
                for (u32 j = nb.first; j < nb.first + nb.count; ++j) {
                    const Nearest found = nearestOfTriangles(x, corners(b.triangles[tb.order[j]]));
                    if (found.distance < best.distance) {
                        best = found;
                        if (best.distance == 0.0) {
                            return best;
                        }
                    }
                }
            }
            continue;
        }
        const bool splitA = nb.count > 0 || (na.count == 0 && size2(na) >= size2(nb));
        for (u32 child = 0; child < 2; ++child) {
            const u32 ca = splitA ? na.left + child : pair.a;
            const u32 cb = splitA ? pair.b : nb.left + child;
            const double gap2 = boxGap2(ta.nodes[ca], tb.nodes[cb]);
            if (gap2 < best.distance * best.distance) {
                pairs.push({gap2, ta.nodes[ca].depth + tb.nodes[cb].depth, ca, cb});
            }
        }
    }
    return best;
}

} // namespace geo::model
