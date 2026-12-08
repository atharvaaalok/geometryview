#include "annotate/strokes.h"

#include "format/mesh_request.h"

#include <cmath>
#include <numbers>

namespace geo::annotate {
namespace {

const double kSmoothTurn = std::cos(12.0 * std::numbers::pi / 180.0);

} // namespace

Vec3 placed(const Frame& t, Vec3 p) {
    Vec3 q;
    for (int k = 0; k < 3; ++k) {
        q[k] =
            double(t[k]) * p.x + double(t[3 + k]) * p.y + double(t[6 + k]) * p.z + double(t[9 + k]);
    }
    return q;
}

StrokeWriter::StrokeWriter(Marks& out, u32 mark, u32 flags, StrokeLook look)
    : out_(out), mark_(mark), flags_(flags), look_(look) {}

void StrokeWriter::stroke(Vec3 a, Vec3 b, double along, u32 stroke, u32 more) {
    MarkSegment s{};
    s.a = simd_make_float4(float(a.x), float(a.y), float(a.z), float(along));
    s.b = simd_make_float4(float(b.x), float(b.y), float(b.z), look_.width);
    s.flags = flags_ | (stroke << kMarkStrokeShift) | more;
    s.mark = mark_;
    s.color = look_.color;
    s.look = look_.look;
    out_.segments.push_back(s);
    if ((flags_ & kMarkView) == 0) {
        include(a);
        include(b);
    }
}

void StrokeWriter::line(std::span<const Vec3> points, bool closed, u32 more) {
    double along = 0.0;
    const usize count = points.size();
    const usize strokes = count < 2 ? 0 : count - 1 + (closed ? 1 : 0);
    const auto at = [&](usize k) { return points[k % count]; };
    // Whether the stroke k runs smoothly into the stroke k + 1.
    const auto smooth = [&](usize k) {
        if (!closed && k + 1 >= strokes) {
            return false;
        }
        const Vec3 d0 = at(k + 1) - at(k), d1 = at(k + 2) - at(k + 1);
        const double l0 = simd_length(d0), l1 = simd_length(d1);
        return l0 > 0.0 && l1 > 0.0 && simd_dot(d0, d1) > kSmoothTurn * l0 * l1;
    };
    bool smoothBefore = closed && strokes > 1 && smooth(strokes - 1);
    for (usize k = 0; k < strokes; ++k) {
        const bool smoothAfter = strokes > 1 && smooth(k);
        stroke(at(k), at(k + 1), along, kStrokeLine,
               more | (smoothBefore ? u32(kMarkSmoothA) : 0u) |
                   (smoothAfter ? u32(kMarkSmoothB) : 0u));
        along += simd_length(at(k + 1) - at(k));
        smoothBefore = smoothAfter;
    }
}

void StrokeWriter::include(Vec3 p) {
    if (!any_) {
        bounds_ = Aabb{p, p};
        any_ = true;
    } else {
        bounds_.min = simd_min(bounds_.min, p);
        bounds_.max = simd_max(bounds_.max, p);
    }
}

bool MeshRequestWriter::add(std::span<const Point> points, std::span<const u32> triangles,
                            std::span<const Frame> placements) {
    if (meshes_.size() + 1 > format::kMaxRequestMeshes ||
        points_.size() / 3 + points.size() > format::kMaxRequestPoints ||
        indices_.size() + triangles.size() > format::kMaxRequestIndices ||
        placements_.size() + placements.size() > format::kMaxRequestPlacements) {
        return false;
    }
    meshes_.push_back({u32(points_.size() / 3), u32(points.size()), u32(indices_.size()),
                       u32(triangles.size()), u32(placements_.size()), u32(placements.size())});
    for (const Point& p : points) {
        points_.insert(points_.end(), {float(p[0]), float(p[1]), float(p[2])});
    }
    indices_.insert(indices_.end(), triangles.begin(), triangles.end());
    placements_.insert(placements_.end(), placements.begin(), placements.end());
    return true;
}

std::vector<u8> MeshRequestWriter::write() const {
    if (meshes_.empty()) {
        return {};
    }
    const format::MeshRequestHeader header{format::kMeshRequestMagic,
                                           format::kMeshRequestVersion,
                                           u32(meshes_.size()),
                                           u32(placements_.size()),
                                           u32(points_.size() / 3),
                                           u32(indices_.size()),
                                           0};
    std::vector<u8> out;
    const auto append = [&](const void* data, usize size) {
        const auto* bytes = static_cast<const u8*>(data);
        out.insert(out.end(), bytes, bytes + size);
    };
    out.reserve(sizeof(header) + meshes_.size() * sizeof(format::MeshRequestMesh) +
                placements_.size() * sizeof(Frame) + points_.size() * sizeof(float) +
                indices_.size() * sizeof(u32));
    append(&header, sizeof(header));
    append(meshes_.data(), meshes_.size() * sizeof(format::MeshRequestMesh));
    append(placements_.data(), placements_.size() * sizeof(Frame));
    append(points_.data(), points_.size() * sizeof(float));
    append(indices_.data(), indices_.size() * sizeof(u32));
    return out;
}

} // namespace geo::annotate
