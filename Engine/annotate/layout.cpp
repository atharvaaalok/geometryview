#include "annotate/layout.h"

#include "render/labels.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace geo::annotate {
namespace {

constexpr float kGapPoints = 3.0f;   // between a value and its line
constexpr float kCapHeight = 0.698f; // Plex Mono's, in ems: digits stand this high
constexpr float kSteppedBack = 0.3f; // the alpha of other items' values while one is focused
constexpr float kEdgeRoom = 0.15f;   // ems kept clear of the view's edges, for the halo
constexpr float kDescent = 0.4f;     // ems below the digits' middle to the descenders' foot
// The side a value takes: the one facing this way, up the screen and a little to the left, so a
// line standing upright has its value on its left.
constexpr double kPreferX = -0.2, kPreferY = -0.98;

// tan(x) for |x| below a right angle, from the series of sine and cosine: only additions,
// multiplications and divisions, which give the same bits everywhere, where a library's tangent
// may differ in its last.
double tangent(double x) {
    const double x2 = x * x;
    double sine = x, cosine = 1.0, s = x, c = 1.0;
    for (int k = 1; k <= 14; ++k) {
        s *= -x2 / double((2 * k) * (2 * k + 1));
        c *= -x2 / double((2 * k - 1) * (2 * k));
        sine += s;
        cosine += c;
    }
    return sine / cosine;
}

double dot(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

// The camera's projection, worked out here from its pose rather than by nav::Camera, whose code is
// built with fused operations natively and not in WebAssembly: so a layout is the same bits in
// either, for the same camera.
class Projection {
public:
    Projection(const nav::Camera& camera, const nav::Viewport& viewport)
        : position_(camera.position), viewport_(viewport), perspective_(camera.perspective),
          halfHeight_(camera.perspective ? tangent(camera.fovY * 0.5) : camera.orthoHalfHeight) {
        const simd_double4 q = camera.orientation.vector;
        const double x = q.x, y = q.y, z = q.z, w = q.w;
        right_ = simd_make_double3(1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y + w * z),
                                   2.0 * (x * z - w * y));
        up_ = simd_make_double3(2.0 * (x * y - w * z), 1.0 - 2.0 * (x * x + z * z),
                                2.0 * (y * z + w * x));
        forward_ = simd_make_double3(-2.0 * (x * z + w * y), -2.0 * (y * z - w * x),
                                     -(1.0 - 2.0 * (x * x + y * y)));
    }

    struct Point {
        simd_float2 pixel; // from the view's top left
        double depth;      // along the view
    };

    Point operator()(Vec3 p) const {
        const Vec3 offset = p - position_;
        const double depth = dot(offset, forward_);
        const double halfHeight = perspective_ ? depth * halfHeight_ : halfHeight_;
        const double ndcX = dot(offset, right_) / (halfHeight * viewport_.aspect());
        const double ndcY = dot(offset, up_) / halfHeight;
        return {{float((ndcX * 0.5 + 0.5) * viewport_.width),
                 float((0.5 - ndcY * 0.5) * viewport_.height)},
                depth};
    }

private:
    Vec3 position_, right_, up_, forward_;
    nav::Viewport viewport_;
    bool perspective_;
    double halfHeight_; // in perspective, at unit depth
};

bool cut(Vec3 p, std::span<const simd_float4> planes) {
    for (const simd_float4& plane : planes) {
        if (p.x * plane.x + p.y * plane.y + p.z * plane.z + plane.w > 0.0) {
            return true;
        }
    }
    return false;
}

u32 withAlpha(u32 color, float alpha) {
    const u32 a = u32(std::lround(float(color >> 24) * alpha));
    return (color & 0x00FFFFFFu) | (a << 24);
}

} // namespace

bool LabelLayout::operator==(const LabelLayout& other) const {
    return missing == other.missing && glyphs.size() == other.glyphs.size() &&
           (glyphs.empty() || std::memcmp(glyphs.data(), other.glyphs.data(),
                                          glyphs.size() * sizeof(LabelGlyph)) == 0);
}

LabelLayout layoutLabels(const Marks& marks, const LabelView& view) {
    LabelLayout out;
    if (marks.texts.empty()) {
        return out;
    }
    const render::Style& style = render::styleNamed(view.style);
    const render::ToneTable& tones = render::toneTable(view.style);
    const float em = kLabelPoints * view.pixelsPerPoint;
    const float gap = kGapPoints * view.pixelsPerPoint;
    const float halfHeight = 0.5f * kCapHeight * em;
    const Projection project(view.camera, view.viewport);
    for (const MarkText& text : marks.texts) {
        const Vec3 middle = (text.from + text.to) * 0.5;
        if (cut(middle, view.sectionPlanes)) {
            continue;
        }
        const Projection::Point a = project(text.from), b = project(text.to), m = project(middle);
        if (view.camera.perspective && (m.depth <= 0.0 || a.depth <= 0.0 || b.depth <= 0.0)) {
            continue; // behind the eye
        }
        // Across the line on screen, toward the side preferred; straight up if seen end on.
        const simd_float2 pa = a.pixel, pb = b.pixel;
        double nx = -(double(pb.y) - pa.y), ny = double(pb.x) - pa.x;
        const double length = std::sqrt(nx * nx + ny * ny);
        if (length < 1e-3) {
            nx = 0.0;
            ny = -1.0;
        } else {
            nx /= length;
            ny /= length;
            if (nx * kPreferX + ny * kPreferY < 0.0) {
                nx = -nx;
                ny = -ny;
            }
        }
        const float width = float(view.viewport.width), height = float(view.viewport.height);
        if (!(m.pixel.x >= 0.0f && m.pixel.x <= width && m.pixel.y >= 0.0f &&
              m.pixel.y <= height)) {
            continue; // its line's middle is off the view, or nowhere (a degenerate camera)
        }
        const float halfWidth = 0.5f * float(text.text.size()) * render::kLabelAdvance * em;
        const float reach = float(std::abs(nx)) * halfWidth + float(std::abs(ny)) * halfHeight;
        const simd_float2 across = simd_make_float2(float(nx), float(ny)) * (reach + gap);
        // Whole on the view, halo and descenders too: on the side preferred, else the other;
        // else slid in from the edge, where it fits.
        const float side = halfWidth + kEdgeRoom * em, above = halfHeight + kEdgeRoom * em,
                    below = halfHeight + kDescent * em;
        const auto whole = [&](simd_float2 c) {
            return c.x >= side && c.x <= width - side && c.y >= above && c.y <= height - below;
        };
        simd_float2 centre = m.pixel + across;
        if (!whole(centre) && whole(m.pixel - across)) {
            centre = m.pixel - across;
        }
        if (2.0f * side <= width) {
            centre.x = std::clamp(centre.x, side, width - side);
        }
        if (above + below <= height) {
            centre.y = std::clamp(centre.y, above, height - below);
        }
        const float alpha =
            view.markFocus != 0 && view.markFocus != text.mark + 1 ? kSteppedBack : 1.0f;
        const u32 ink = withAlpha(tones.swatches[usize(text.tone)], alpha);
        const float down = std::clamp(centre.y / float(view.viewport.height), 0.0f, 1.0f);
        const render::Rgb sheet = style.sheet.top + (style.sheet.bottom - style.sheet.top) * down;
        const u32 halo = render::packColor(sheet.x, sheet.y, sheet.z, alpha);
        out.missing += render::setLabelText(
            text.text, {centre.x - halfWidth, centre.y + halfHeight}, em, ink, halo, out.glyphs);
        if (out.glyphs.size() > kMaxLabelGlyphs) {
            out.glyphs.resize(kMaxLabelGlyphs);
            break;
        }
    }
    return out;
}

} // namespace geo::annotate
