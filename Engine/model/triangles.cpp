#include "model/triangles.h"

#include <algorithm>
#include <cmath>

namespace geo::model {

static_assert(sizeof(TriangleMark) == 64);
static_assert(sizeof(TriangleQuery) == 64);
static_assert(sizeof(TriangleAnswer) == 80);

bool TriangleSelection::click(const PickedTriangle& triangle, bool extend) {
    const auto at = std::find_if(triangles_.begin(), triangles_.end(),
                                 [&](const PickedTriangle& t) { return t.ref == triangle.ref; });
    if (!extend) {
        if (triangles_.size() == 1 && at != triangles_.end()) {
            return false;
        }
        triangles_.assign(1, triangle);
    } else if (at != triangles_.end()) {
        triangles_.erase(at);
    } else if (triangles_.size() < kMax) {
        triangles_.push_back(triangle);
    } else {
        return false;
    }
    ++version_;
    return true;
}

PickedTriangle* TriangleSelection::find(const TriangleRef& ref) {
    const auto at = std::find_if(triangles_.begin(), triangles_.end(),
                                 [&](const PickedTriangle& t) { return t.ref == ref; });
    return at != triangles_.end() ? &*at : nullptr;
}

bool TriangleSelection::clear() {
    if (triangles_.empty()) {
        return false;
    }
    triangles_.clear();
    ++version_;
    return true;
}

void TriangleSelection::retain(const std::vector<bool>& keep, const std::vector<u32>& globalBase) {
    const usize before = triangles_.size();
    std::erase_if(triangles_, [&](const PickedTriangle& t) {
        return t.ref.document >= keep.size() || !keep[t.ref.document];
    });
    bool moved = triangles_.size() != before;
    for (PickedTriangle& t : triangles_) {
        const u32 global = globalBase[t.ref.document] + t.ref.occurrence;
        moved = moved || global != t.globalOccurrence;
        t.globalOccurrence = global;
    }
    version_ += moved ? 1 : 0;
}

TriangleMark markOf(const PickedTriangle& triangle, u32 flags) {
    TriangleMark mark{};
    const auto corner = [](simd_float3 p) { return simd_make_float4(p.x, p.y, p.z, 0.0f); };
    mark.a = corner(triangle.corners[0]);
    mark.b = corner(triangle.corners[1]);
    mark.c = corner(triangle.corners[2]);
    mark.occurrence = triangle.globalOccurrence;
    mark.flags = flags;
    return mark;
}

std::vector<TriangleMark> TriangleSelection::marks() const {
    std::vector<TriangleMark> out;
    out.reserve(triangles_.size());
    for (const PickedTriangle& t : triangles_) {
        out.push_back(markOf(t, kTriangleMarkSelected));
    }
    return out;
}

// Möller and Trumbore's test, for the whole line rather than a ray.
std::optional<double> lineMeets(const std::array<Vec3, 3>& corners, Vec3 origin, Vec3 direction) {
    const Vec3 e1 = corners[1] - corners[0], e2 = corners[2] - corners[0];
    const Vec3 p = simd_cross(direction, e2);
    const double det = simd_dot(e1, p);
    const double scale = simd_length(e1) * simd_length(e2) * simd_length(direction);
    if (scale == 0.0 || std::abs(det) <= 1e-12 * scale) {
        return std::nullopt; // seen edge on, or no triangle at all
    }
    const double inverse = 1.0 / det;
    const Vec3 s = origin - corners[0];
    const double u = simd_dot(s, p) * inverse;
    const Vec3 q = simd_cross(s, e1);
    const double v = simd_dot(direction, q) * inverse;
    constexpr double kSlack = 1e-9;
    if (u < -kSlack || v < -kSlack || u + v > 1.0 + kSlack) {
        return std::nullopt;
    }
    return simd_dot(e2, q) * inverse;
}

} // namespace geo::model
