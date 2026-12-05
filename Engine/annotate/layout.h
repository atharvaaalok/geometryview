// Labels laid out on screen for a view (ADR 0020, decision 7). In this first part, the values of
// dimensions: each set level, beside its line's middle, on the side facing up the screen. Laid out
// again whenever the view moves, the same natively and in WebAssembly, and drawn by the renderers
// over the finished frame from the labels' atlas (render/labels.h).
#pragma once

#include "annotate/marks.h"
#include "base/types.h"
#include "nav/camera.h"
#include "render/style.h"
#include "shaders/shared/gpu_types.h"

#include <span>
#include <vector>

namespace geo::annotate {

/// Labels' text size, in points.
inline constexpr float kLabelPoints = 11.0f;

/// What labels are laid out for.
struct LabelView {
    nav::Camera camera;
    nav::Viewport viewport; // pixels
    float pixelsPerPoint = 2.0f;
    /// Where dot(xyz, p) + w > 0 is cut away; a value whose line's middle is cut is left out.
    std::span<const simd_float4> sectionPlanes;
    u32 markFocus = 0; // FrameUniforms.markFocus: while an item is focused, others step back
    render::StyleName style = render::StyleName::Illustration;
};

struct LabelLayout {
    std::vector<LabelGlyph> glyphs;
    u32 missing = 0; // characters the atlas lacks, drawn as question marks

    bool operator==(const LabelLayout& other) const;
};

/// The labels of `marks` for a view. Nothing for marks with no text.
LabelLayout layoutLabels(const Marks& marks, const LabelView& view);

} // namespace geo::annotate
