// Turns a camera into the uniforms the shaders use.
#pragma once

#include "base/types.h"
#include "math/geometry.h"
#include "nav/camera.h"
#include "shaders/shared/gpu_types.h"

#include <array>
#include <span>

namespace geo::render {

/// Converts depth attachment values back to distance along the camera's forward axis.
struct DepthDecoder {
    bool perspective = false;
    double nearPlane = 1.0;
    double farPlane = 2.0;

    double viewDepth(float depth) const;
};

struct ViewState {
    FrameUniforms uniforms;
    DepthDecoder depth;
    /// The live view's frames are numbered from 1 by the core; 0 for any other, as a picture's.
    /// A pick waits for the frame that draws what was asked before it (Backend::canRead).
    u64 serial = 0;
};

/// The cuts through the model: across its axes, each placed as a fraction of the bounds; or up to
/// six planes at any angle, in world units, which replace the axis cuts when there are any.
struct Section {
    std::array<bool, 3> enabled{};
    std::array<float, 3> position{0.5f, 0.5f, 0.5f};
    std::array<bool, 3> flip{};
    /// As the GPU takes them: where dot(xyz, plane) + w > 0 is cut away.
    std::array<simd_float4, kMaxSectionPlanes> planes{};
    u32 planeCount = 0;

    bool any() const { return planeCount > 0 || enabled[0] || enabled[1] || enabled[2]; }
    /// Adds a plane through `point` that removes the side `normal` points to. False, and nothing
    /// added, if there are six already or the normal is zero or not finite.
    bool addPlane(Vec3 point, Vec3 normal);
};

/// Writes the section's planes into the frame, in world space, and their depths on screen.
void applySection(const Section& section, const Aabb& bounds, FrameUniforms& uniforms);

/// Whether a section's caps can show: the view enters some plane, the eye on its cut side (in
/// orthographic, looking along it). Where the view only leaves planes, each cap lies behind the
/// near side of its own part, so the renderers count and cap nothing. The surface shaders'
/// sectionEnters decides each plane the same way.
bool sectionCapsShow(const FrameUniforms& uniforms);

/// Writes each section plane's stored depth across the screen from the frame's view projection,
/// which must be final: the WebGPU renderer calls it again after jittering a sample.
void placeSectionDepths(FrameUniforms& uniforms);

/// How far every edge moves toward the eye at least, in points of depth at its distance: enough
/// to beat depth precision and for the middle of a line to clear its own faces; the opaque pass
/// holds faces back for the rest of its width (surface.metal, ADR 0009). A definition's own chord
/// error adds to it (GpuDefinition.edgeLift). It was 2 points, which, zoomed out, let the edges of
/// everything just behind show through: on the 100k rack the whole column turned to ink. At 1
/// point, visible creases keep 97-99.7% of their ink.
inline constexpr float kEdgeFloorPoints = 1.0f;

/// Builds the uniforms for a frame. Depth is reversed, because float precision is highest near
/// zero: distant geometry then keeps its precision. Orthographic depth hugs the scene bounds.
ViewState makeView(const nav::Camera& camera, const nav::Viewport& viewport,
                   const Aabb& sceneBounds);

/// Gives `uniforms` the colours extensions light parts in, RGB each, as annotate::Applied lists
/// them: the first is kStateLitColorMask's 1. Past seven, the rest are the style's.
inline void setLitColors(FrameUniforms& uniforms, std::span<const u32> colors) {
    for (u32 k = 0; k < 8; ++k) {
        const u32 color = k >= 1 && k - 1 < colors.size() ? colors[k - 1] | 0xFF000000u : 0u;
        uniforms.litColors[k / 4][k % 4] = color;
    }
}

/// A second view drawn over a square of the first, a focused item's detail view (ADR 0022 #7):
/// its own frame, `side` pixels square, and where it goes, in whole pixels of the first. Picks
/// read the first view's ids, and labels keep out of the square.
struct DetailFrame {
    ViewState view;
    simd_float4 rect{}; // left, top, right, bottom
    u32 side() const { return u32(rect.z - rect.x); }
};

/// The detail view of `main` seen by `camera` in `rect`: the same hover, focus, section and
/// see-through, without the cast shadow.
DetailFrame detailFrame(const ViewState& main, const nav::Camera& camera, simd_float4 rect,
                        const Aabb& sceneBounds);

} // namespace geo::render
