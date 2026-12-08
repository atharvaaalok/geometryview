#include "annotate/mesh_edges.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

namespace geo::annotate {
namespace {

Vec3 asVec(simd_float3 p) {
    return simd_make_double3(p.x, p.y, p.z);
}

// The welded points, and each given point's place among them.
std::vector<u32> weld(std::span<const Point> given, std::vector<simd_float3>& out) {
    std::vector<simd_float3> points(given.size());
    for (usize i = 0; i < given.size(); ++i) {
        points[i] = simd_make_float3(float(given[i][0]), float(given[i][1]), float(given[i][2]));
    }
    std::vector<u32> order(given.size());
    for (u32 i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    const auto less = [&](u32 a, u32 b) {
        const simd_float3 p = points[a], q = points[b];
        return p.x != q.x ? p.x < q.x : p.y != q.y ? p.y < q.y : p.z != q.z ? p.z < q.z : a < b;
    };
    std::sort(order.begin(), order.end(), less);
    std::vector<u32> place(given.size());
    out.clear();
    for (usize k = 0; k < order.size(); ++k) {
        const simd_float3 p = points[order[k]];
        if (out.empty() || out.back().x != p.x || out.back().y != p.y || out.back().z != p.z) {
            out.push_back(p);
        }
        place[order[k]] = u32(out.size() - 1);
    }
    return place;
}

} // namespace

std::vector<EdgeLine> joinEdges(std::span<const std::array<u32, 2>> edges) {
    std::vector<EdgeLine> lines;
    if (edges.empty()) {
        return lines;
    }
    // The edges' ends, numbered from 0 among themselves.
    std::vector<u32> ends;
    ends.reserve(edges.size() * 2);
    for (const std::array<u32, 2>& e : edges) {
        ends.push_back(e[0]);
        ends.push_back(e[1]);
    }
    std::vector<u32> points = ends;
    std::sort(points.begin(), points.end());
    points.erase(std::unique(points.begin(), points.end()), points.end());
    const auto local = [&](u32 p) {
        return u32(std::lower_bound(points.begin(), points.end(), p) - points.begin());
    };
    for (u32& end : ends) {
        end = local(end);
    }
    // Each point's edges, by place.
    std::vector<u32> first(points.size() + 1, 0);
    for (const u32 end : ends) {
        ++first[end + 1];
    }
    for (usize k = 1; k < first.size(); ++k) {
        first[k] += first[k - 1];
    }
    std::vector<u32> at(ends.size());
    std::vector<u32> fill(first.begin(), first.end() - 1);
    for (u32 k = 0; k < ends.size(); ++k) {
        at[fill[ends[k]]++] = k / 2;
    }
    const auto degree = [&](u32 p) { return first[p + 1] - first[p]; };
    std::vector<bool> used(edges.size(), false);
    const auto unusedAt = [&](u32 p) -> std::optional<u32> {
        for (u32 k = first[p]; k < first[p + 1]; ++k) {
            if (!used[at[k]]) {
                return at[k];
            }
        }
        return std::nullopt;
    };
    // From `start` along `edge`, through points that end just two edges.
    const auto walk = [&](u32 start, u32 edge) {
        EdgeLine line;
        line.points.push_back(points[start]);
        u32 here = start;
        while (true) {
            used[edge] = true;
            here = ends[edge * 2] == here ? ends[edge * 2 + 1] : ends[edge * 2];
            if (here == start && degree(here) == 2) {
                line.closed = true;
                break;
            }
            line.points.push_back(points[here]);
            if (degree(here) != 2) {
                break;
            }
            const std::optional<u32> next = unusedAt(here);
            if (!next) {
                break;
            }
            edge = *next;
        }
        lines.push_back(std::move(line));
    };
    for (u32 p = 0; p < points.size(); ++p) {
        if (degree(p) == 2) {
            continue;
        }
        while (const std::optional<u32> edge = unusedAt(p)) {
            walk(p, *edge);
        }
    }
    // What is left runs round in loops.
    for (u32 e = 0; e < edges.size(); ++e) {
        if (!used[e]) {
            walk(ends[e * 2], e);
        }
    }
    return lines;
}

MeshEdges findMeshEdges(std::span<const Point> given, std::span<const u32> triangles) {
    MeshEdges out;
    const std::vector<u32> place = weld(given, out.points);
    // Each triangle's sides, by their ends' places, the lesser first, and the triangle.
    struct Side {
        u32 lo, hi, triangle;
    };
    std::vector<Side> sides;
    sides.reserve(triangles.size());
    for (usize t = 0; t + 2 < triangles.size(); t += 3) {
        const u32 a = place[triangles[t]], b = place[triangles[t + 1]], c = place[triangles[t + 2]];
        if (a == b || b == c || c == a) {
            continue;
        }
        const Vec3 pa = asVec(out.points[a]);
        const Vec3 n = simd_cross(asVec(out.points[b]) - pa, asVec(out.points[c]) - pa);
        const double length = simd_length(n);
        if (!(length > 0.0)) {
            continue;
        }
        const Vec3 unit = n / length;
        const u32 triangle = u32(out.planes.size());
        out.planes.push_back(simd_make_float4(float(unit.x), float(unit.y), float(unit.z),
                                              float(-simd_dot(unit, pa))));
        for (const auto [p, q] : {std::pair{a, b}, std::pair{b, c}, std::pair{c, a}}) {
            sides.push_back({std::min(p, q), std::max(p, q), triangle});
        }
    }
    std::sort(sides.begin(), sides.end(), [](const Side& x, const Side& y) {
        return x.lo != y.lo ? x.lo < y.lo : x.hi != y.hi ? x.hi < y.hi : x.triangle < y.triangle;
    });
    const double crease = std::cos(kCreaseDegrees * std::numbers::pi / 180.0);
    std::vector<std::array<u32, 2>> drawn;
    for (usize k = 0; k < sides.size();) {
        usize end = k + 1;
        while (end < sides.size() && sides[end].lo == sides[k].lo && sides[end].hi == sides[k].hi) {
            ++end;
        }
        bool sharp = end - k != 2; // a border, or more than two meeting
        if (!sharp) {
            const simd_float4 m = out.planes[sides[k].triangle],
                              n = out.planes[sides[k + 1].triangle];
            sharp = double(m.x) * n.x + double(m.y) * n.y + double(m.z) * n.z <= crease;
        }
        if (sharp) {
            drawn.push_back({sides[k].lo, sides[k].hi});
        } else {
            out.smooth.push_back(
                {sides[k].lo, sides[k].hi, sides[k].triangle, sides[k + 1].triangle});
        }
        k = end;
    }
    out.creases = joinEdges(drawn);
    return out;
}

std::vector<EdgeLine> outlineFrom(const MeshEdges& edges, const std::array<float, 12>& t,
                                  const Eye& eye) {
    if (edges.smooth.empty()) {
        return {};
    }
    // The eye in the mesh's own frame: through the frame's inverse, by its rows.
    const Vec3 c0 = simd_make_double3(t[0], t[1], t[2]), c1 = simd_make_double3(t[3], t[4], t[5]),
               c2 = simd_make_double3(t[6], t[7], t[8]);
    const double det = simd_dot(c0, simd_cross(c1, c2));
    if (!std::isfinite(det) || std::abs(det) < 1e-18) {
        return {};
    }
    const Vec3 r0 = simd_cross(c1, c2) / det, r1 = simd_cross(c2, c0) / det,
               r2 = simd_cross(c0, c1) / det;
    const Vec3 v = eye.point ? eye.at - simd_make_double3(t[9], t[10], t[11]) : eye.at;
    const Vec3 at = simd_make_double3(simd_dot(r0, v), simd_dot(r1, v), simd_dot(r2, v));
    std::vector<u8> facing(edges.planes.size());
    for (usize k = 0; k < edges.planes.size(); ++k) {
        const simd_float4 p = edges.planes[k];
        const double side =
            double(p.x) * at.x + double(p.y) * at.y + double(p.z) * at.z + (eye.point ? p.w : 0.0);
        facing[k] = side > 0.0 ? 1 : 0;
    }
    std::vector<std::array<u32, 2>> turned;
    for (const MeshEdges::Smooth& s : edges.smooth) {
        if (facing[s.left] != facing[s.right]) {
            turned.push_back({s.a, s.b});
        }
    }
    return joinEdges(turned);
}

} // namespace geo::annotate
