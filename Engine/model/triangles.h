// Triangle mode (ADR 0021): single triangles of a mesh file, hovered and selected. The GPU finds
// the triangle under the pointer, since a streamed scene keeps none in memory; what it answers is
// kept here, corners and all, so a selection can be drawn, described and fitted without asking
// again.
#pragma once

#include "base/types.h"
#include "math/geometry.h"
#include "shaders/shared/gpu_types.h"

#include <array>
#include <optional>
#include <vector>

namespace geo::model {

/// A triangle of an open file: which document and occurrence place it, and its number among its
/// definition's triangles as drawn.
struct TriangleRef {
    u32 document;
    u32 occurrence; // within the document
    u32 triangle;
    bool operator==(const TriangleRef&) const = default;
};

/// A triangle whose number in its file is not known.
inline constexpr u32 kUnknownTriangle = 0xFFFFFFFF;

/// A triangle the GPU found: where, which face, and its corners in its definition's space, as
/// drawn. Its number and its file's own corners come later, read from its cache file and its file.
struct PickedTriangle {
    TriangleRef ref;
    u32 globalOccurrence;
    u32 face;
    std::array<simd_float3, 3> corners;
    u32 number = kUnknownTriangle; // in its file, from 0
    /// Its corners as its file has them, in the file's order, once read and found to be these.
    std::optional<std::array<simd_float3, 3>> exact{};
    bool numberAsked = false, cornersAsked = false; // each is read once
};

/// The selected triangles, in the order they were clicked.
class TriangleSelection {
public:
    /// The most kept: past it, a click adds nothing. Drawing them all costs at most 0.3 ms.
    static constexpr usize kMax = 65536;

    const std::vector<PickedTriangle>& all() const { return triangles_; }
    bool empty() const { return triangles_.empty(); }
    usize size() const { return triangles_.size(); }
    /// Changes with every change, for drawing them again.
    u64 version() const { return version_; }

    /// Selects `triangle` alone, or with `extend` adds it, or takes it away if it is selected.
    /// Returns true if anything changed.
    bool click(const PickedTriangle& triangle, bool extend);
    /// Returns true if anything was selected.
    bool clear();
    /// The selected triangle `ref`, to describe further, or null.
    PickedTriangle* find(const TriangleRef& ref);
    /// Keeps only triangles whose document still places them as before: `keep` says, by document,
    /// whether its occurrences are unchanged, and `globalBase` where its occurrences start now.
    void retain(const std::vector<bool>& keep, const std::vector<u32>& globalBase);

    /// Marks for the renderer, each selected one's.
    std::vector<TriangleMark> marks() const;

private:
    std::vector<PickedTriangle> triangles_;
    u64 version_ = 0;
};

/// The mark a triangle is drawn with.
TriangleMark markOf(const PickedTriangle& triangle, u32 flags);

/// Where the line through `origin` along `direction` meets the triangle, as a distance along it,
/// or nothing if it misses; both sides count. Double precision, for the CPU's own checks.
std::optional<double> lineMeets(const std::array<Vec3, 3>& corners, Vec3 origin, Vec3 direction);

} // namespace geo::model
