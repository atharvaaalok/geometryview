#include "annotate/layout.h"

#include "base/fmt.h"
#include "render/labels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <tuple>

namespace geo::annotate {
namespace {

// Sizes, in points unless they say ems.
constexpr float kGapPoints = 3.0f;    // between a value and its line, a label and its pin
constexpr float kCrowdLeave = 1.3f;   // a pin in a count leaves it only this much farther apart
constexpr float kLeaderEms = 1.6f;    // a leader's length, beyond the label's gap
constexpr float kLeaderPoints = 0.4f; // half a leader's width
constexpr float kCountEms = 0.82f;    // a count's digits, to the labels' text
constexpr u32 kTimesSign = 0x00D7;    // before a count's digits
constexpr float kCapHeight = 0.698f;  // Plex Mono's, in ems: digits stand this high
constexpr float kSteppedBack = 0.3f;  // the alpha of other items' labels while one is focused
constexpr float kEdgeRoom = 0.15f;    // ems kept clear round text, for the halo
constexpr float kDescent = 0.4f;      // ems below the digits' middle to the descenders' foot
constexpr float kLeaderInk = 0.7f;    // a leader's alpha, to its label's
// The side a value takes: the one facing this way, up the screen and a little to the left, so a
// line standing upright has its value on its left.
constexpr double kPreferX = -0.2, kPreferY = -0.98;
// A drawing's dimension's side says which way only while it lies more than about a degree off its
// line on the view, and off the line of sight, as the shaders take it.
constexpr double kSideAlong = 0.9998, kSideSeen = 0.02;

// Where a label may go round its pin, in the order tried: beside it to the right, the left, the
// four diagonals, above, below; then the same again farther off, on a leader.
constexpr u32 kDirections = 8, kCandidates = 2 * kDirections;
constexpr float kRoot = 0.70710678f;
constexpr simd_float2 kDirection[kDirections] = {
    {1, 0},           {-1, 0},         {kRoot, -kRoot}, {kRoot, kRoot},
    {-kRoot, -kRoot}, {-kRoot, kRoot}, {0, -1},         {0, 1}};
// A label stays where it was while it fits there. Once moved, it rests this many frames: where its
// place is taken meanwhile, it hides rather than move again. One out on a leader comes in beside
// its pin, where it can, once it has rested; and none goes back where it was before within
// kSettleFrames.
constexpr u32 kRestFrames = 90, kSettleFrames = 10;
constexpr u8 kNowhere = 0xFF;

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

    bool behind(const Point& p) const { return perspective_ && p.depth <= 0.0; }

    // How the pixel at p moves on the view as p moves along d in the world, pixels a unit. In
    // perspective, p before the eye.
    simd_double2 toward(Vec3 p, Vec3 d) const {
        const Vec3 offset = p - position_;
        const double x = dot(offset, right_), y = dot(offset, up_), dx = dot(d, right_),
                     dy = dot(d, up_);
        const double scale = 0.5 * viewport_.height / halfHeight_;
        if (!perspective_) {
            return simd_double2{dx, -dy} * scale;
        }
        const double depth = dot(offset, forward_), dd = dot(d, forward_);
        return simd_double2{dx * depth - x * dd, -(dy * depth - y * dd)} *
               (scale / (depth * depth));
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

// A rectangle in pixels: left, top, right, bottom.
struct Rect {
    float x0, y0, x1, y1;

    bool overlaps(const Rect& b) const { return x0 < b.x1 && b.x0 < x1 && y0 < b.y1 && b.y0 < y1; }
    bool inside(const Rect& b) const {
        return x0 >= b.x0 && y0 >= b.y0 && x1 <= b.x1 && y1 <= b.y1;
    }
    bool holds(simd_float2 p) const { return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1; }
    simd_float4 rect() const { return {x0, y0, x1, y1}; }
};

Rect around(simd_float2 centre, float reach) {
    return {centre.x - reach, centre.y - reach, centre.x + reach, centre.y + reach};
}

// In scalars, the same natively and in WebAssembly, which has no simd_length for two lanes.
float dot(simd_float2 a, simd_float2 b) {
    return a.x * b.x + a.y * b.y;
}
float length(simd_float2 v) {
    return std::sqrt(dot(v, v));
}

// A detail view's ring on the view: a circle's line, `half` either side of it counted as its own,
// which labels, values and leaders keep clear of (ADR 0022 #7).
struct Ring {
    simd_float2 centre{};
    float radius = 0.0f, half = 0.0f;

    bool active() const { return radius > 0.0f; }
    // Whether a point is within the circle, its line aside.
    bool encloses(simd_float2 p) const { return length(p - centre) < radius - half; }
    // Whether the box touches the line: its nearest point within the line's outer edge, and its
    // farthest beyond the inner one.
    bool touches(const Rect& box) const {
        const float nx = std::clamp(centre.x, box.x0, box.x1) - centre.x,
                    ny = std::clamp(centre.y, box.y0, box.y1) - centre.y;
        const float fx = std::max(std::abs(box.x0 - centre.x), std::abs(box.x1 - centre.x)),
                    fy = std::max(std::abs(box.y0 - centre.y), std::abs(box.y1 - centre.y));
        return std::sqrt(nx * nx + ny * ny) <= radius + half &&
               std::sqrt(fx * fx + fy * fy) >= radius - half;
    }
    // Whether the segment from a to b meets the line.
    bool crossed(simd_float2 a, simd_float2 b) const {
        const simd_float2 ab = b - a;
        const float along = dot(ab, ab);
        const float t = along > 0.0f ? std::clamp(dot(centre - a, ab) / along, 0.0f, 1.0f) : 0.0f;
        const float nearest = length(a + ab * t - centre);
        return nearest <= radius + half &&
               std::max(length(a - centre), length(b - centre)) >= radius - half;
    }
    // How far from p, along the unit direction d, the line's outer edge is; 0 from outside it.
    float exit(simd_float2 p, simd_float2 d) const {
        const simd_float2 o = p - centre;
        const float outer = radius + half, b = dot(o, d), c = dot(o, o) - outer * outer;
        return c < 0.0f ? -b + std::sqrt(b * b - c) : 0.0f;
    }
};

// Whether the segment from a to b passes through the box, by clipping it to the box's slabs.
bool crosses(simd_float2 a, simd_float2 b, const Rect& box) {
    float t0 = 0.0f, t1 = 1.0f;
    const float d[2] = {b.x - a.x, b.y - a.y}, p[2] = {a.x, a.y}, lo[2] = {box.x0, box.y0},
                hi[2] = {box.x1, box.y1};
    for (int k = 0; k < 2; ++k) {
        if (d[k] == 0.0f) {
            if (p[k] <= lo[k] || p[k] >= hi[k]) {
                return false;
            }
            continue;
        }
        float enter = (lo[k] - p[k]) / d[k], leave = (hi[k] - p[k]) / d[k];
        if (enter > leave) {
            std::swap(enter, leave);
        }
        t0 = std::max(t0, enter);
        t1 = std::min(t1, leave);
        if (t0 >= t1) {
            return false;
        }
    }
    return true;
}

// Whether the segments ab and cd cross, strictly.
bool crosses(simd_float2 a, simd_float2 b, simd_float2 c, simd_float2 d) {
    const auto side = [](simd_float2 p, simd_float2 q, simd_float2 r) {
        return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x);
    };
    const float d1 = side(c, d, a), d2 = side(c, d, b), d3 = side(a, b, c), d4 = side(a, b, d);
    return ((d1 > 0.0f && d2 < 0.0f) || (d1 < 0.0f && d2 > 0.0f)) &&
           ((d3 > 0.0f && d4 < 0.0f) || (d3 < 0.0f && d4 > 0.0f));
}

// Things kept by the cells of a grid over the view, each cell a list through `entries`.
class Grid {
public:
    Grid(const Rect& area, float cell)
        : x0_(area.x0), y0_(area.y0), cell_(cell),
          columns_(std::max(1, int(std::ceil((area.x1 - area.x0) / cell)))),
          rows_(std::max(1, int(std::ceil((area.y1 - area.y0) / cell)))),
          first_(usize(columns_) * usize(rows_), -1) {}

    // Files `value` under every cell the box touches.
    void add(const Rect& box, u32 value) {
        visit(box, [&](usize cell) {
            entries_.push_back({value, first_[cell]});
            first_[cell] = int(entries_.size() - 1);
            return false;
        });
    }

    // Calls `f` with each value filed under a cell the box touches, until it returns true; a value
    // under several cells comes once a cell.
    template <typename F>
    bool any(const Rect& box, F&& f) const {
        return visit(box, [&](usize cell) {
            for (int e = first_[cell]; e >= 0; e = entries_[usize(e)].next) {
                if (f(entries_[usize(e)].value)) {
                    return true;
                }
            }
            return false;
        });
    }

private:
    struct Entry {
        u32 value;
        int next;
    };

    template <typename F>
    bool visit(const Rect& box, F&& f) const {
        const int c0 = std::clamp(int(std::floor((box.x0 - x0_) / cell_)), 0, columns_ - 1),
                  c1 = std::clamp(int(std::floor((box.x1 - x0_) / cell_)), 0, columns_ - 1),
                  r0 = std::clamp(int(std::floor((box.y0 - y0_) / cell_)), 0, rows_ - 1),
                  r1 = std::clamp(int(std::floor((box.y1 - y0_) / cell_)), 0, rows_ - 1);
        for (int r = r0; r <= r1; ++r) {
            for (int c = c0; c <= c1; ++c) {
                if (f(usize(r) * usize(columns_) + usize(c))) {
                    return true;
                }
            }
        }
        return false;
    }

    float x0_, y0_, cell_;
    int columns_, rows_;
    std::vector<int> first_;
    std::vector<Entry> entries_;
};

// What is laid out so far: boxes nothing may overlap, leaders nothing may cross, and drawings'
// strokes no box may cross.
class Taken {
public:
    Taken(const Rect& area, float cell) : grid_(area, cell) {}

    // Returns its number, for a leader to pass out of its own pin.
    u32 add(const Rect& box) {
        const u32 index = u32(boxes_.size());
        boxes_.push_back(box);
        grid_.add(box, index << 2 | kBox);
        return index;
    }

    void addLeader(simd_float2 a, simd_float2 b) {
        grid_.add(span(a, b), u32(leaders_.size()) << 2 | kLeader);
        leaders_.push_back({a, b, 0});
    }

    // A drawing's stroke on the view, `owner` its dimension's value's, which may touch it.
    void addStroke(simd_float2 a, simd_float2 b, u32 owner) {
        grid_.add(span(a, b), u32(strokes_.size()) << 2 | kStroke);
        strokes_.push_back({a, b, owner});
    }

    void setRing(const Ring& ring) { ring_ = ring; }
    const Ring& ring() const { return ring_; }

    // Whether the box overlaps anything, or a leader, a stroke or the ring crosses it. A stroke of
    // `owner`'s, a dimension's whose value `ink` is, may cross the box, its halo, but not the ink.
    bool blocks(const Rect& box, u32 owner = UINT32_MAX, const Rect& ink = {}) const {
        if (ring_.active() && ring_.touches(box)) {
            return true;
        }
        return grid_.any(box, [&](u32 value) {
            const u32 index = value >> 2;
            switch (value & 3) {
            case kBox:
                return boxes_[index].overlaps(box);
            case kLeader:
                return crosses(leaders_[index].a, leaders_[index].b, box);
            default: {
                const Leader& stroke = strokes_[index];
                return crosses(stroke.a, stroke.b, stroke.owner == owner ? ink : box);
            }
            }
        });
    }

    // Whether a leader from a to b would pass through anything but box `own`, or cross a leader,
    // or the ring, unless its pin, at `pin`, is within it: then it must cross the ring to leave.
    // It may cross a drawing's stroke, as a line on the model.
    bool blocks(simd_float2 a, simd_float2 b, u32 own, simd_float2 pin) const {
        if (ring_.active() && !ring_.encloses(pin) && ring_.crossed(a, b)) {
            return true;
        }
        return grid_.any(span(a, b), [&](u32 value) {
            const u32 index = value >> 2;
            switch (value & 3) {
            case kBox:
                return index != own && crosses(a, b, boxes_[index]);
            case kLeader:
                return crosses(a, b, leaders_[index].a, leaders_[index].b);
            default:
                return false;
            }
        });
    }

private:
    enum Kind : u32 { kBox = 0, kLeader = 1, kStroke = 2 };
    struct Leader {
        simd_float2 a, b;
        u32 owner;
    };

    static Rect span(simd_float2 a, simd_float2 b) {
        return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)};
    }

    Grid grid_;
    std::vector<Rect> boxes_;
    std::vector<Leader> leaders_, strokes_;
    Ring ring_;
};

// A pin on the view, and the count it heads or is in.
struct Spot {
    simd_float2 at;
    u32 pin;  // in Marks::pins
    u32 head; // the spot, in rank order, heading its count: itself if it heads one
    u32 members; // the items in its count; 1 for a pin
    bool focused;
    Aabb anchors;
    simd_float2 low, high; // a count's: the pixels its pins span
    u32 pins = 1;          // the pins it stands for: its own, its item's merged in, its count's
};

// The sizes, in pixels, of what is laid out, at the view's scale.
struct Sizes {
    float em, gap, pin, crowd, leader, line, halo;
    float capHalf; // half the digits' height

    explicit Sizes(float pixelsPerPoint)
        : em(kLabelPoints * pixelsPerPoint), gap(kGapPoints * pixelsPerPoint),
          pin(kPinPoints * pixelsPerPoint), crowd(kCrowdPoints * pixelsPerPoint),
          leader(kLeaderEms * kLabelPoints * pixelsPerPoint), line(kLeaderPoints * pixelsPerPoint),
          halo(kHaloPoints * pixelsPerPoint),
          capHalf(0.5f * kCapHeight * kLabelPoints * pixelsPerPoint) {}

    // The width of text of `count` characters, halo and all.
    float width(usize count) const {
        return float(count) * render::kLabelAdvance * em + 2.0f * kEdgeRoom * em;
    }
    float height() const { return 2.0f * capHalf + (kEdgeRoom + kDescent) * em; }

    // The box text of `count` characters takes, centred at `centre` (the middle of its digits),
    // halo and descenders too.
    Rect text(simd_float2 centre, usize count) const {
        const float half = 0.5f * width(count);
        return {centre.x - half, centre.y - capHalf - kEdgeRoom * em, centre.x + half,
                centre.y + capHalf + kDescent * em};
    }
};

// The middle of the digits of text `count` characters long set against the point `at`, toward
// `direction`: its box's near edge on the point across each axis the direction leans along, and
// centred on it across the other.
simd_float2 against(simd_float2 at, simd_float2 direction, usize count, const Sizes& s) {
    const float width = s.width(count), height = s.height();
    const float above = s.capHalf + kEdgeRoom * s.em; // from the box's top to the digits' middle
    const float left = direction.x > 0.3f    ? at.x
                       : direction.x < -0.3f ? at.x - width
                                             : at.x - 0.5f * width;
    const float top = direction.y > 0.3f    ? at.y
                      : direction.y < -0.3f ? at.y - height
                                            : at.y - above;
    return {left + 0.5f * width, top + above};
}

// The ink of text `count` characters long, `em` high, whose digits' middle is `centre`: their
// advance across and the digits' height, as render::setLabelText sets them.
simd_float4 textInk(simd_float2 centre, usize count, float em) {
    const float half = 0.5f * float(count) * render::kLabelAdvance * em;
    const float capHalf = 0.5f * kCapHeight * em;
    return {centre.x - half, centre.y - capHalf, centre.x + half, centre.y + capHalf};
}

// Colours: a tone's swatch, and the sheet's colour where a halo lies.
struct Inks {
    const render::Style& style;
    const render::ToneTable& tones;
    float height;

    u32 tone(Tone tone, float alpha) const { return withAlpha(tones.swatches[usize(tone)], alpha); }
    // The style's own ink: pins' and counts' outlines, labels and leaders.
    u32 outline(float alpha) const {
        const render::Rgb c = style.ink.color;
        return render::packColor(c.x, c.y, c.z, alpha);
    }
    u32 sheet(float y, float alpha) const {
        const float down = std::clamp(y / height, 0.0f, 1.0f);
        const render::Rgb c = style.sheet.top + (style.sheet.bottom - style.sheet.top) * down;
        return render::packColor(c.x, c.y, c.z, alpha);
    }
};

} // namespace

bool LabelLayout::operator==(const LabelLayout& other) const {
    return missing == other.missing && values == other.values && crowded == other.crowded &&
           crowdedFocus == other.crowdedFocus && offView == other.offView &&
           underText == other.underText && glyphs.size() == other.glyphs.size() &&
           (glyphs.empty() || std::memcmp(glyphs.data(), other.glyphs.data(),
                                          glyphs.size() * sizeof(LabelGlyph)) == 0);
}

const LabelHit* LabelLayout::hitAt(float x, float y) const {
    for (usize k = hits.size(); k-- > 0;) {
        const simd_float4 r = hits[k].rect;
        if (x >= r.x && x <= r.z && y >= r.y && y <= r.w) {
            return &hits[k];
        }
    }
    return nullptr;
}

namespace {

// The magnification as the caption writes it: whole from ten, else to a tenth, without ".0".
std::string timesText(float magnification) {
    std::string text = magnification >= 9.95f ? fmt("{:.0f}", double(magnification))
                                              : fmt("{:.1f}", double(magnification));
    if (text.ends_with(".0")) {
        text.resize(text.size() - 2);
    }
    return text;
}

// A detail view's frame and caption, and the ring and letter at its spot, from the bottom.
// Returns the box of the ring's letter, empty with no ring.
Rect detailGlyphs(const DetailPlacement& d, const Sizes& s, const Inks& inks, float scale,
                  LabelLayout& out) {
    const u32 ink = inks.outline(1.0f);
    const auto line = [&](simd_float2 a, simd_float2 b, float half, u32 halo) {
        out.glyphs.push_back({.origin = a,
                              .end = b,
                              .scale = half,
                              .haloWidth = halo != 0 ? s.halo : 0.0f,
                              .cell = kLabelLine,
                              .ink = ink,
                              .halo = halo,
                              .bounds = 0});
    };
    // The ring, of segments turned by a fixed step, so the same bits everywhere.
    if (d.ring > 0.0f) {
        constexpr int kSegments = 64;
        constexpr double kCos = 0.99518472667219688624, kSin = 0.09801714032956060199; // 2π/64
        const u32 halo = inks.sheet(d.spot.y, 0.8f);
        double x = 1.0, y = 0.0;
        simd_float2 from = d.spot + simd_make_float2(d.ring, 0.0f);
        for (int k = 0; k < kSegments; ++k) {
            const double nx = x * kCos - y * kSin, ny = x * kSin + y * kCos;
            x = nx;
            y = ny;
            const simd_float2 to = d.spot + simd_make_float2(float(x) * d.ring, float(y) * d.ring);
            line(from, to, 0.6f * scale, halo);
            from = to;
        }
    }
    // The square's frame.
    const float half = 0.5f * scale;
    const simd_float2 tl = {d.rect.x + half, d.rect.y + half},
                      br = {d.rect.z - half, d.rect.w - half};
    line(tl, simd_make_float2(br.x, tl.y), half, 0);
    line(simd_make_float2(br.x, tl.y), br, half, 0);
    line(br, simd_make_float2(tl.x, br.y), half, 0);
    line(simd_make_float2(tl.x, br.y), tl, half, 0);

    const float capHalf = 0.5f * kCapHeight * s.em;
    const auto text = [&](std::string_view utf8, simd_float2 centre, u32 halo) {
        const std::vector<u32> codes = render::codePoints(utf8);
        const float halfWidth = 0.5f * float(codes.size()) * render::kLabelAdvance * s.em;
        out.missing += render::setLabelText(codes, {centre.x - halfWidth, centre.y + capHalf}, s.em,
                                            ink, halo, out.glyphs);
    };
    Rect letter{};
    if (d.ring > 0.0f) {
        const float reach = d.ring * kRoot + s.gap;
        const simd_float2 corner = d.spot + simd_make_float2(reach, -reach);
        const simd_float2 centre =
            against(corner, simd_make_float2(kRoot, -kRoot), d.letter.size(), s);
        text(d.letter, centre, inks.sheet(corner.y, 1.0f));
        letter = s.text(centre, d.letter.size());
    }
    const std::string caption = fmt("DETAIL {} ×{}", d.letter, timesText(d.magnification));
    const usize count = render::codePoints(caption).size();
    const simd_float2 corner = {d.rect.x + 6.0f * scale, d.rect.y + 6.0f * scale};
    text(caption, against(corner, simd_make_float2(1.0f, 1.0f), count, s),
         inks.sheet(corner.y, 1.0f));
    return letter;
}

} // namespace

std::optional<DetailPlacement> placeDetail(const DetailView& detail, const LabelView& view) {
    const float scale = view.pixelsPerPoint;
    const float width = float(view.viewport.width), height = float(view.viewport.height);
    const Rect clear{float(view.insets.left), float(view.insets.top),
                     width - float(view.insets.right), height - float(view.insets.bottom)};
    const float margin = 12.0f * scale;
    const float shorter = std::min(clear.x1 - clear.x0, clear.y1 - clear.y0);
    const float side = std::floor(std::min(kDetailShare * shorter, kDetailMost * scale));
    if (side < kDetailLeast * scale || side + 2.0f * margin > shorter) {
        return std::nullopt;
    }
    const Projection project(view.camera, view.viewport);
    const Vec3 at = simd_make_double3(detail.at[0], detail.at[1], detail.at[2]);
    const Projection::Point spot = project(at);
    if (project.behind(spot)) {
        return std::nullopt;
    }
    // The pixels a model unit spans at the spot, and so how much larger the square shows it.
    const double halfHeight = view.camera.perspective ? spot.depth * tangent(view.camera.fovY * 0.5)
                                                      : view.camera.orthoHalfHeight;
    const double perUnit = view.viewport.height / (2.0 * halfHeight);
    const double magnification = double(side) / (detail.size * perUnit);
    if (!(magnification > 1.0)) {
        return std::nullopt;
    }
    // The corner farthest from the spot, among those clear of the cube and the scale bar; the
    // bottom left first where two are as far.
    const float x0 = std::ceil(clear.x0 + margin), x1 = std::floor(clear.x1 - margin) - side;
    const float y0 = std::ceil(clear.y0 + margin), y1 = std::floor(clear.y1 - margin) - side;
    const std::array<Rect, 4> corners = {
        Rect{x0, y1, x0 + side, y1 + side}, Rect{x1, y1, x1 + side, y1 + side},
        Rect{x0, y0, x0 + side, y0 + side}, Rect{x1, y0, x1 + side, y0 + side}};
    const Rect* best = nullptr;
    float farthest = -1.0f;
    for (const Rect& corner : corners) {
        const bool blocked = std::any_of(view.keepOut.begin(), view.keepOut.end(), [&](auto& r) {
            return r.z > r.x && r.w > r.y && corner.overlaps({r.x, r.y, r.z, r.w});
        });
        const float dx = 0.5f * (corner.x0 + corner.x1) - spot.pixel.x;
        const float dy = 0.5f * (corner.y0 + corner.y1) - spot.pixel.y;
        if (!blocked && dx * dx + dy * dy > farthest) {
            farthest = dx * dx + dy * dy;
            best = &corner;
        }
    }
    if (best == nullptr) {
        return std::nullopt;
    }
    DetailPlacement out;
    out.camera = view.camera;
    out.camera.perspective = false;
    out.camera.orthoHalfHeight = 0.5 * detail.size;
    out.camera.position = at - view.camera.forward() * view.camera.focusDistance;
    out.rect = best->rect();
    out.magnification = float(magnification);
    out.spot = spot.pixel;
    const float ring = float(0.5 * detail.size * perUnit);
    if (clear.holds(spot.pixel) && !best->holds(spot.pixel)) {
        out.ring = std::max(ring, 3.0f * scale);
    }
    out.letter = detail.letter;
    return out;
}

std::optional<DimensionOnView> dimensionOnView(const MarkText& text, const LabelView& view) {
    const Projection project(view.camera, view.viewport);
    const Projection::Point a = project(text.from), b = project(text.to),
                            m = project((text.from + text.to) * 0.5);
    if (project.behind(m) || project.behind(a) || project.behind(b)) {
        return std::nullopt;
    }
    // Across the line on screen, toward its side, as the shaders find it; else toward the side
    // preferred, up; straight up if seen end on.
    double nx = -(double(b.pixel.y) - a.pixel.y), ny = double(b.pixel.x) - a.pixel.x;
    const double length = std::sqrt(nx * nx + ny * ny);
    if (length < 1e-3) {
        nx = 0.0;
        ny = -1.0;
    } else {
        nx /= length;
        ny /= length;
        // Its side says which way while it lies off the line on screen, and isn't seen end on:
        // moving along it moves a point a fiftieth as far as along the line, at least.
        const simd_double2 side = project.toward((text.from + text.to) * 0.5, text.side);
        const double reach = std::sqrt(side.x * side.x + side.y * side.y);
        const Vec3 span = text.to - text.from;
        const bool sided = dot(text.side, text.side) > 0.0 &&
                           reach * std::sqrt(dot(span, span)) > kSideSeen * length &&
                           std::abs(side.x * ny - side.y * nx) < kSideAlong * reach;
        if (sided ? nx * side.x + ny * side.y < 0.0 : nx * kPreferX + ny * kPreferY < 0.0) {
            nx = -nx;
            ny = -ny;
        }
    }
    DimensionOnView on;
    on.from = a.pixel;
    on.to = b.pixel;
    on.middle = m.pixel;
    on.across = simd_make_float2(float(nx), float(ny));
    on.line = m.pixel + on.across * (text.offset * view.pixelsPerPoint);
    on.span = float(length);
    on.outside = text.outside && on.span < float(kArrowsInsidePoints) * view.pixelsPerPoint;
    return on;
}

// How far a dimension's line runs on past each end, its arrows outside it.
float runOn(const DimensionOnView& on, float pixelsPerPoint) {
    return on.outside ? float(kArrowPoints + kDimensionStubPoints) * pixelsPerPoint : 0.0f;
}

// The strokes of a drawing's dimension on the view, as the shaders draw them: its line, run on
// past its arrows outside it, and the extension lines out to it from its points.
template <typename F>
void dimensionStrokes(const MarkText& text, const DimensionOnView& on, float pixelsPerPoint,
                      F&& each) {
    const simd_float2 off = on.line - on.middle;
    const simd_float2 along =
        on.span > 1e-3f ? (on.to - on.from) / on.span : simd_make_float2(0.0f, 0.0f);
    const float past = runOn(on, pixelsPerPoint);
    each(on.from + off - along * past, on.to + off + along * past);
    const float offset = text.offset * pixelsPerPoint, gap = 2.0f * pixelsPerPoint;
    if (std::abs(offset) > gap) {
        const float sign = offset < 0.0f ? -1.0f : 1.0f;
        for (const simd_float2 at : {on.from, on.to}) {
            each(at + on.across * (sign * gap), at + on.across * (offset + sign * gap));
        }
    }
}

LabelLayout layoutLabels(const Marks& marks, const LabelView& view, LabelHistory* history) {
    LabelLayout out;
    if (marks.texts.empty() && marks.pins.empty() && marks.labels.empty() &&
        view.detail == nullptr) {
        return out;
    }
    const Sizes s(view.pixelsPerPoint);
    const float width = float(view.viewport.width), height = float(view.viewport.height);
    const Rect clear{float(view.insets.left), float(view.insets.top),
                     width - float(view.insets.right), height - float(view.insets.bottom)};
    if (!(clear.x1 > clear.x0 && clear.y1 > clear.y0)) {
        return out;
    }
    const Inks inks{view.styleData != nullptr ? *view.styleData : render::styleNamed(view.style),
                    render::toneTable(view.style), height};
    const Projection project(view.camera, view.viewport);
    if (history != nullptr) {
        history->places.resize(marks.items.size());
        ++history->frame;
    }
    // A drawing's items have none of the kit's focus; while a drawing's item is focused
    // (draw.focus), every other item steps back.
    const auto ofDrawing = [&](u32 mark) {
        return mark < marks.items.size() && marks.items[mark].layer == kDrawnLayer;
    };
    const auto alphaOf = [&](u32 mark) {
        return view.markFocus != 0 && view.markFocus != mark + 1 &&
                       (view.focusDrawn || !ofDrawing(mark))
                   ? kSteppedBack
                   : 1.0f;
    };
    // A drawing's own colour, else its tone's.
    const auto inkOf = [&](const std::optional<u32>& color, Tone tone, float alpha) {
        return color ? withAlpha(*color, alpha) : inks.tone(tone, alpha);
    };
    // How much of an item shows now, by its disclosure.
    const auto shown = [&](u32 mark) {
        return mark < marks.items.size() ? shownNow(marks.items[mark], mark, view.markFocus)
                                         : Shown::All;
    };
    Taken taken(clear, std::max(4.0f * s.em, 32.0f));
    std::vector<Rect> kept; // the areas kept out of, with their pins
    std::array<simd_float4, 3> keepOut = {view.keepOut[0], view.keepOut[1], simd_float4{}};
    if (view.detail != nullptr) {
        keepOut[2] = view.detail->rect;
        const Rect letter = detailGlyphs(*view.detail, s, inks, view.pixelsPerPoint, out);
        out.detailGlyphs = u32(out.glyphs.size());
        if (view.detail->ring > 0.0f) {
            // Labels, values and leaders keep clear of the ring's line and its letter, as of the
            // cube (brief 08 of the geometry linter: the ring ran through its own item's label).
            taken.setRing({view.detail->spot, view.detail->ring,
                           0.6f * view.pixelsPerPoint + s.halo + 0.5f * s.gap});
            taken.add(letter);
        }
    }
    for (const simd_float4& r : keepOut) {
        if (r.z > r.x && r.w > r.y) {
            taken.add({r.x, r.y, r.z, r.w});
            kept.push_back({r.x - s.pin, r.y - s.pin, r.z + s.pin, r.w + s.pin});
        }
    }

    struct Text {
        std::vector<u32> codes;
        simd_float2 centre; // the middle of its digits
        float em;
        u32 ink, halo;
    };
    std::vector<Text> texts;
    std::vector<Rect> fixedBoxes; // drawings' fixed text, which pins and counts keep clear of
    // Drawings' fixed text, where it was put, whatever is near: what is laid out below keeps clear
    // of it.
    for (const MarkLabel& label : marks.labels) {
        simd_float2 at;
        if (label.onView) {
            at = simd_make_float2(float(label.at.x), float(label.at.y)) * view.pixelsPerPoint;
        } else {
            if (cut(label.at, view.sectionPlanes)) {
                continue;
            }
            const Projection::Point p = project(label.at);
            if (project.behind(p)) {
                continue;
            }
            at = p.pixel;
        }
        at += label.offset * view.pixelsPerPoint;
        const float em = (label.size > 0.0f ? label.size : kLabelPoints) * view.pixelsPerPoint;
        const float half = 0.5f * float(label.text.size()) * render::kLabelAdvance * em;
        const float capHalf = 0.5f * kCapHeight * em;
        const simd_float2 centre = {label.align == 0   ? at.x + half
                                    : label.align == 2 ? at.x - half
                                                       : at.x,
                                    at.y};
        const Rect box{centre.x - half - kEdgeRoom * em, centre.y - capHalf - kEdgeRoom * em,
                       centre.x + half + kEdgeRoom * em, centre.y + capHalf + kDescent * em};
        if (box.x1 < 0.0f || box.y1 < 0.0f || box.x0 > width || box.y0 > height) {
            out.offView += label.onView ? 1 : 0; // one in the model is off with its point
            continue;
        }
        taken.add(box);
        fixedBoxes.push_back(box);
        // Pins keep clear of it too: one whose disc and halo would touch it is left out, as one
        // under the cube is.
        const float clearing = s.pin + s.halo;
        kept.push_back(
            {box.x0 - clearing, box.y0 - clearing, box.x1 + clearing, box.y1 + clearing});
        // Stepped back while another drawn item is focused, but on the view.
        const float alpha = label.opacity * (label.onView ? 1.0f : alphaOf(label.mark));
        texts.push_back({label.text, centre, em, inkOf(label.color, label.tone, alpha),
                         inks.sheet(centre.y, alpha)});
        out.hits.push_back(
            {box.rect(), label.mark, 1, Aabb{label.at, label.at}, true, 0.0f, 1, true});
    }

    // Pins on the view, in rank: the focused item's, the hovered one's, then by tone, strongest
    // first, then in order.
    std::vector<Spot> spots;
    const Rect pinArea{clear.x0 + s.pin, clear.y0 + s.pin, clear.x1 - s.pin, clear.y1 - s.pin};
    for (u32 p = 0; p < marks.pins.size(); ++p) {
        const MarkPin& pin = marks.pins[p];
        if (cut(pin.anchor, view.sectionPlanes) || shown(pin.mark) == Shown::Nothing) {
            continue;
        }
        const Projection::Point at = project(pin.anchor);
        if (project.behind(at) || !pinArea.holds(at.pixel) ||
            std::any_of(kept.begin(), kept.end(),
                        [&](const Rect& r) { return r.holds(at.pixel); })) {
            continue;
        }
        spots.push_back({at.pixel, p, 0, 1, view.markFocus == pin.mark + 1,
                         Aabb{pin.anchor, pin.anchor}, at.pixel, at.pixel});
    }
    const auto rank = [&](const Spot& spot) {
        const MarkPin& pin = marks.pins[spot.pin];
        const u32 lead = spot.focused ? 0 : view.markHover == pin.mark + 1 ? 1 : 2;
        return std::tuple{lead, u32(pin.tone), spot.pin};
    };
    std::sort(spots.begin(), spots.end(),
              [&](const Spot& a, const Spot& b) { return rank(a) < rank(b); });

    // Crowds: each pin joins the count of the first pin before it that it comes too close to, or
    // heads its own. One that was in a count stays in it a little farther apart. A focused pin
    // stands alone, and those that would crowd with it are left out while it is focused: it is
    // drawn over them, and a count of them, wider than a pin, would show round it and take the
    // places its label turns between.
    const float join = 2.0f * s.pin + s.crowd, leave = join * kCrowdLeave;
    // An item with a pin at each placement: its pins that come too close stand as one, the first
    // in rank, so a count counts items, never one item's pins.
    bool siblings = false;
    for (usize p = 1; p < marks.pins.size() && !siblings; ++p) {
        siblings = marks.pins[p].mark == marks.pins[p - 1].mark;
    }
    if (siblings) {
        Grid alone(clear, join); // the spots kept, by where they are
        usize n = 0;
        for (usize k = 0; k < spots.size(); ++k) {
            const Spot spot = spots[k];
            const u32 mark = marks.pins[spot.pin].mark;
            u32 into = ~0u;
            alone.any(around(spot.at, join), [&](u32 h) {
                const simd_float2 d = spots[h].at - spot.at;
                if (marks.pins[spots[h].pin].mark == mark && d.x * d.x + d.y * d.y < join * join) {
                    into = h;
                    return true;
                }
                return false;
            });
            if (into != ~0u) {
                Spot& one = spots[into];
                ++one.pins;
                one.anchors = {simd_min(one.anchors.min, spot.anchors.min),
                               simd_max(one.anchors.max, spot.anchors.max)};
                continue;
            }
            alone.add(around(spot.at, 0.0f), u32(n));
            spots[n++] = spot;
        }
        spots.resize(n);
    }
    if (!spots.empty() && spots.front().focused) { // in rank, the focused pin comes first
        const simd_float2 focus = spots.front().at;
        std::erase_if(spots, [&](const Spot& spot) {
            const simd_float2 d = spot.at - focus;
            return !spot.focused && d.x * d.x + d.y * d.y < join * join;
        });
    }
    {
        Grid heads(clear, leave);
        for (u32 k = 0; k < spots.size(); ++k) {
            Spot& spot = spots[k];
            spot.head = k;
            if (spot.focused) {
                continue;
            }
            const LabelHistory::Place* place =
                history != nullptr ? &history->places[marks.pins[spot.pin].mark] : nullptr;
            u32 found = k;
            heads.any(around(spot.at, leave), [&](u32 h) {
                if (h < found) {
                    const simd_float2 d = spots[h].at - spot.at;
                    const float reach =
                        place != nullptr && place->head == marks.pins[spots[h].pin].mark + 1 ? leave
                                                                                             : join;
                    if (d.x * d.x + d.y * d.y < reach * reach) {
                        found = h;
                    }
                }
                return false;
            });
            if (found != k) {
                spot.head = found;
            } else {
                heads.add(around(spot.at, 0.0f), k);
            }
        }
    }
    // The spot heading a spot's count, following merged heads.
    const auto headOf = [&](u32 k) {
        while (spots[k].head != k) {
            k = spots[k].head;
        }
        return k;
    };
    const auto radiusOf = [&](u32 members) {
        if (members <= 1) {
            return s.pin;
        }
        float digits = 2.0f; // and the times sign before them
        for (u32 m = members; m >= 10; m /= 10) {
            digits += 1.0f;
        }
        return std::max(1.5f * s.pin,
                        (0.5f * digits * render::kLabelAdvance + 0.3f) * kCountEms * s.em);
    };
    // Each count's disc is wider than a pin, and may reach a pin or disc that was too far to join
    // it: in rank, a disc that would overlap one already placed joins that one's count, until none
    // does. Joining grows a disc, which may then reach another, so a crowd can take dozens of
    // passes (38 for brief 08's 500 pins); every pass but the last joins two, so they end. The
    // focused pin stays alone, drawn over the rest.
    std::vector<u32> members(spots.size(), 0);
    for (usize pass = 0; pass < spots.size(); ++pass) {
        std::fill(members.begin(), members.end(), 0u);
        for (u32 k = 0; k < spots.size(); ++k) {
            ++members[headOf(k)];
        }
        Grid discs(clear, std::max(4.0f * s.em, 32.0f)); // the heads placed, by their discs
        bool merged = false;
        for (u32 k = 0; k < spots.size(); ++k) {
            if (spots[k].head != k || spots[k].focused) {
                continue;
            }
            const Rect box = around(spots[k].at, radiusOf(members[k]) + 0.5f * s.gap);
            u32 into = k; // the first, in rank, of those it overlaps
            discs.any(box, [&](u32 h) {
                if (h < into &&
                    around(spots[h].at, radiusOf(members[h]) + 0.5f * s.gap).overlaps(box)) {
                    into = h;
                }
                return false;
            });
            if (into != k) {
                spots[k].head = into;
                merged = true;
            } else {
                discs.add(box, k);
            }
        }
        if (!merged) {
            break;
        }
    }
    for (u32 k = 0; k < spots.size(); ++k) {
        const u32 h = headOf(k);
        spots[k].head = h;
        if (h != k) {
            ++spots[h].members;
            spots[h].pins += spots[k].pins;
            spots[h].anchors = {simd_min(spots[h].anchors.min, spots[k].anchors.min),
                                simd_max(spots[h].anchors.max, spots[k].anchors.max)};
            const simd_float2 at = spots[k].at, low = spots[h].low, high = spots[h].high;
            spots[h].low = {std::min(low.x, at.x), std::min(low.y, at.y)};
            spots[h].high = {std::max(high.x, at.x), std::max(high.y, at.y)};
        }
        if (history != nullptr) {
            history->places[marks.pins[spots[k].pin].mark].head =
                h == k ? 0 : marks.pins[spots[h].pin].mark + 1;
        }
    }

    // A count of one item's far-apart pins, with others' or alone, counts that item once.
    if (siblings) {
        std::vector<std::pair<u32, u32>> items; // (head, mark), each once
        for (u32 k = 0; k < spots.size(); ++k) {
            items.push_back({spots[k].head, marks.pins[spots[k].pin].mark});
        }
        std::sort(items.begin(), items.end());
        items.erase(std::unique(items.begin(), items.end()), items.end());
        for (u32 k = 0; k < spots.size(); ++k) {
            if (spots[k].head == k) {
                spots[k].members = 0;
            }
        }
        for (const auto& [head, mark] : items) {
            ++spots[head].members;
        }
    }

    // Pins and counts take their room first.
    struct Drawn {
        u32 spot;
        u32 box;      // in `taken`
        float radius; // a count's disc's, else the pin's
    };
    std::vector<Drawn> drawn;
    for (u32 k = 0; k < spots.size(); ++k) {
        if (spots[k].head == k) {
            const float radius = radiusOf(spots[k].members);
            // A count is wider than a pin: one whose disc would touch a drawing's fixed text is
            // left out, with its pins, as a pin under it is.
            const Rect disc = around(spots[k].at, radius + s.halo);
            if (radius > s.pin && std::any_of(fixedBoxes.begin(), fixedBoxes.end(),
                                              [&](const Rect& r) { return r.overlaps(disc); })) {
                out.underText += spots[k].pins;
                continue;
            }
            drawn.push_back({k, taken.add(around(spots[k].at, radius + 0.5f * s.gap)), radius});
        }
    }

    // Drawings' dimensions' lines, which labels and other values keep clear of.
    for (u32 k = 0; k < marks.texts.size(); ++k) {
        const MarkText& text = marks.texts[k];
        if (!ofDrawing(text.mark) || cut((text.from + text.to) * 0.5, view.sectionPlanes) ||
            shown(text.mark) != Shown::All) {
            continue;
        }
        if (const std::optional<DimensionOnView> on = dimensionOnView(text, view)) {
            dimensionStrokes(text, *on, view.pixelsPerPoint,
                             [&](simd_float2 a, simd_float2 b) { taken.addStroke(a, b, k); });
        }
    }

    // Dimensions' values: beside their line's middle on the side preferred, or a drawing's on its
    // line's far side from its points, else the other, else slid in from the edge; left out where
    // none of those is free.
    for (u32 k = 0; k < marks.texts.size(); ++k) {
        const MarkText& text = marks.texts[k];
        if (cut((text.from + text.to) * 0.5, view.sectionPlanes) ||
            shown(text.mark) != Shown::All) {
            continue;
        }
        const std::optional<DimensionOnView> on = dimensionOnView(text, view);
        if (!on) {
            continue; // behind the eye
        }
        if (!clear.holds(on->middle)) {
            continue; // its line's middle is off the view, or nowhere (a degenerate camera)
        }
        // A drawing's dimension's line stands off its points, as the shaders draw it; its value is
        // set beside it there, at its own height, on its far side from them first.
        const double side = text.offset < 0.0f ? -1.0 : 1.0;
        const double nx = side * on->across.x, ny = side * on->across.y;
        const simd_float2 line = on->line;
        if (text.offset != 0.0f && !clear.holds(line)) {
            continue;
        }
        const Sizes own(text.size > 0.0f ? view.pixelsPerPoint * text.size / kLabelPoints
                                         : view.pixelsPerPoint);
        const Sizes& ts = text.size > 0.0f ? own : s;
        const float halfWidth = 0.5f * float(text.text.size()) * render::kLabelAdvance * ts.em;
        const float reach = float(std::abs(nx)) * halfWidth + float(std::abs(ny)) * ts.capHalf;
        const simd_float2 across = simd_make_float2(float(nx), float(ny)) * (reach + s.gap);
        const auto slid = [&](simd_float2 c) {
            const Rect box = ts.text(c, text.text.size());
            if (box.x1 - box.x0 <= clear.x1 - clear.x0) {
                c.x += std::max(clear.x0 - box.x0, 0.0f) - std::max(box.x1 - clear.x1, 0.0f);
            }
            if (box.y1 - box.y0 <= clear.y1 - clear.y0) {
                c.y += std::max(clear.y0 - box.y0, 0.0f) - std::max(box.y1 - clear.y1, 0.0f);
            }
            return c;
        };
        // Past a pin standing on its line's middle, as its own item's does when it has no anchor
        // and this is its only shape: one pin's width and a gap farther out.
        const simd_float2 past =
            simd_make_float2(float(nx), float(ny)) * (reach + 2.0f * (s.pin + s.gap));
        std::array<simd_float2, 12> tries{};
        usize tried = 0;
        const auto add = [&](std::initializer_list<simd_float2> more) {
            for (const simd_float2 c : more) {
                tries[tried++] = c;
            }
        };
        // A drawing's dimension's value may go beside its line outside its points, in line past
        // the arrow and the line run on there: to the right first, else the lower end. It goes
        // there first where it doesn't fit between them.
        const simd_float2 along =
            on->span > 1e-3f ? (on->to - on->from) / on->span : simd_make_float2(1.0f, 0.0f);
        const float alongHalf = std::abs(along.x) * halfWidth + std::abs(along.y) * ts.capHalf;
        const simd_float2 ahead = std::abs(along.x) > 1e-3f
                                      ? along * (along.x > 0.0f ? 1.0f : -1.0f)
                                      : along * (along.y > 0.0f ? 1.0f : -1.0f);
        const float beside = 0.5f * on->span + runOn(*on, view.pixelsPerPoint) + s.gap + alongHalf;
        const bool cramped = text.outside && 2.0f * (alongHalf + s.gap) > on->span;
        if (cramped) {
            add({line + ahead * beside, line - ahead * beside});
        }
        if (text.offset == 0.0f) {
            add({line + across, line - across, line + past, line - past, slid(line + across),
                 slid(line - across)});
        } else {
            // Standing off, between its line and its points only where nothing else is free; slid
            // in from the edge only as far as its line.
            add({line + across, line + past});
            if (const simd_float2 c = slid(line + across); dot(c - line, across) > 0.0f) {
                add({c});
            }
            if (text.outside && !cramped) {
                add({line + ahead * beside, line - ahead * beside});
            }
            add({line - across, line - past, slid(line - across)});
        }
        // Within a detail view's ring, just outside it too, either side.
        if (const Ring& ring = taken.ring(); ring.active() && ring.encloses(line)) {
            const simd_float2 n = simd_make_float2(float(nx), float(ny));
            tries[tried++] = line + n * (ring.exit(line, n) + reach + s.gap);
            tries[tried++] = line - n * (ring.exit(line, -n) + reach + s.gap);
        }
        bool placed = false;
        for (usize t = 0; t < tried; ++t) {
            const simd_float2 c = tries[t];
            const Rect box = ts.text(c, text.text.size());
            const simd_float4 ink = textInk(c, text.text.size(), ts.em);
            if (box.inside(clear) && !taken.blocks(box, k, {ink.x, ink.y, ink.z, ink.w})) {
                taken.add(box);
                out.valueBoxes.push_back(box.rect());
                out.valueTexts.push_back(k);
                out.valueInks.push_back(ink);
                const float alpha = alphaOf(text.mark) * text.opacity;
                texts.push_back({text.text, c, ts.em, inkOf(text.color, text.tone, alpha),
                                 inks.sheet(c.y, alpha)});
                placed = true;
                break;
            }
        }
        if (placed) {
            ++out.values;
        } else {
            ++out.crowded;
            out.crowdedFocus += view.markFocus == text.mark + 1 ? 1 : 0;
        }
    }

    // Labels: each beside its pin where it fits, else farther off on a leader, else left out, its
    // pin still there. In the live view a label stays where it was while it fits: the focused and
    // hovered ones are laid out first, then those that can stay, then the rest, each group in
    // rank, so one that has to move takes only room no other is in. A picture lays out in rank.
    struct Leader {
        simd_float2 a, b;
        u32 ink, halo;
    };
    std::vector<Leader> leaders;
    std::vector<LabelHit> labelHits;
    // Lays out the label of drawn[i]: anywhere, or with `stay` only where it was. Whether it did.
    const auto label = [&](const Drawn& d, bool stay) {
        const Spot& spot = spots[d.spot];
        const MarkPin& pin = marks.pins[spot.pin];
        LabelHistory::Place* place = history != nullptr ? &history->places[pin.mark] : nullptr;
        const bool held = place != nullptr && place->side != kNowhere;
        const bool rested =
            held && (place->changed == 0 || history->frame - place->changed >= kRestFrames);
        const bool comeIn = rested && place->side >= kDirections;
        if (stay && comeIn) {
            return false; // laid out with those that move, so it may come in
        }
        u8 best = kNowhere;
        u32 bestScore = ~0u;
        simd_float2 bestCentre{}, bestFoot{}, bestEnd{};
        for (u8 c = 0; c < kCandidates; ++c) {
            // In order, two apart: where it was ahead of all, or once it may come in, just behind
            // the places beside its pin; where it was before, after all, for a while.
            u32 score = 2 * (c + 1);
            if (held && c == place->side) {
                score = comeIn ? 2 * kDirections + 1 : 0;
            } else if (stay) {
                continue;
            } else if (held && c == place->before &&
                       history->frame - place->changed < kSettleFrames) {
                score += 4 * kCandidates;
            }
            if (score >= bestScore) {
                continue;
            }
            const simd_float2 direction = kDirection[c % kDirections];
            const bool far = c >= kDirections;
            const simd_float2 foot = spot.at + direction * (d.radius + 0.5f * s.gap);
            // A leader from within a detail view's ring reaches past it.
            const float reachOut =
                far ? std::max(s.leader, taken.ring().exit(foot, direction)) : 0.0f;
            const simd_float2 end = foot + direction * (s.gap + reachOut);
            const simd_float2 centre = against(end, direction, pin.label.size(), s);
            const Rect box = s.text(centre, pin.label.size());
            if (!box.inside(clear) || taken.blocks(box) ||
                (far && taken.blocks(foot, end, d.box, spot.at))) {
                continue;
            }
            best = c;
            bestScore = score;
            bestCentre = centre;
            bestFoot = foot;
            bestEnd = end;
        }
        if (best == kNowhere) {
            return false;
        }
        if (place != nullptr && best != place->side) {
            // Its first place is no move: it may move from there at once.
            place->changed = place->side == kNowhere ? 0 : history->frame;
            place->before = place->side;
            place->side = best;
        }
        const float alpha = alphaOf(pin.mark);
        const Rect box = s.text(bestCentre, pin.label.size());
        taken.add(box);
        if (best >= kDirections) {
            taken.addLeader(bestFoot, bestEnd);
            leaders.push_back({bestFoot, bestEnd, inks.outline(alpha * kLeaderInk),
                               inks.sheet(bestFoot.y, alpha)});
        }
        // In the style's ink, which reads on any part and on the sheet; the pin shows the tone. A
        // drawing's is in its own colour.
        texts.push_back(
            {pin.label, bestCentre, s.em,
             pin.shape != 0 ? inkOf(pin.color, pin.tone, alpha * pin.opacity) : inks.outline(alpha),
             inks.sheet(bestCentre.y, alpha)});
        labelHits.push_back({box.rect(), pin.mark, 1, spot.anchors, true});
        out.labelInks.push_back(textInk(bestCentre, pin.label.size(), s.em));
        return true;
    };
    std::vector<LabelGlyph> listShapes; // a count's list's tone shapes, over the pins
    const auto listCount = [&](const Drawn& d) {
        const Spot& head = spots[d.spot];
        struct Line {
            std::vector<u32> codes;
            u32 mark; // its item's; ~0u for how many more
            u32 spot; // one of its item's spots
        };
        std::vector<Line> lines;
        std::vector<u32> listed; // the items' marks, each once
        u32 more = 0;
        for (u32 k = 0; k < spots.size(); ++k) {
            const MarkPin& pin = marks.pins[spots[k].pin];
            if (spots[k].head != d.spot ||
                std::find(listed.begin(), listed.end(), pin.mark) != listed.end()) {
                continue;
            }
            listed.push_back(pin.mark);
            if (pin.label.empty() || lines.size() == kCountListLines) {
                ++more;
            } else {
                lines.push_back({pin.label, pin.mark, k});
            }
        }
        if (lines.empty()) {
            return;
        }
        if (more > 0) {
            if (lines.size() == kCountListLines) {
                lines.pop_back();
                ++more;
            }
            const std::string text = fmt("+{} more", more);
            lines.push_back({std::vector<u32>(text.begin(), text.end()), ~0u, d.spot});
        }
        usize widest = 0;
        for (const Line& line : lines) {
            widest = std::max(widest, line.codes.size());
        }
        // Beside the disc, to its right where there is room, else to its left, centred on it,
        // within the clear view: each item's tone's shape, as the disc shows the strongest
        // only, then its label; how many more under the labels.
        const float mark = 0.7f * s.pin, indent = 2.0f * mark + 0.5f * s.gap;
        const float step = s.height() + s.halo, width = indent + s.width(widest); // a halo apart
        const bool right = head.at.x + d.radius + s.gap + width <= clear.x1;
        const float left =
            right ? head.at.x + d.radius + s.gap : head.at.x - d.radius - s.gap - width;
        const float tall = step * float(lines.size());
        const float top =
            std::clamp(head.at.y - 0.5f * tall, clear.y0, std::max(clear.y0, clear.y1 - tall));
        const float above = s.capHalf + kEdgeRoom * s.em; // from a line's top to its digits' middle
        const float alpha = alphaOf(marks.pins[head.pin].mark);
        for (usize i = 0; i < lines.size(); ++i) {
            const Line& line = lines[i];
            const float y = top + float(i) * step + above;
            const simd_float2 centre{left + indent + 0.5f * s.width(line.codes.size()), y};
            const Rect box = s.text(centre, line.codes.size());
            taken.add({left, box.y0, box.x1, box.y1});
            const MarkPin& pin = marks.pins[spots[line.spot].pin];
            const u32 ink = inkOf(pin.color, pin.tone, alpha * pin.opacity);
            texts.push_back({line.codes, centre, s.em,
                             line.mark != ~0u && pin.shape != 0 ? ink : inks.outline(alpha),
                             inks.sheet(y, alpha)});
            if (line.mark == ~0u) {
                continue;
            }
            listShapes.push_back(
                {.origin = simd_make_float2(left + mark, y),
                 .end = simd_make_float2(0.0f, 0.0f),
                 .scale = mark,
                 .haloWidth = s.halo,
                 .cell = pin.shape != 0 ? pin.shape : kLabelShapeBase + u32(pin.tone),
                 .ink = ink,
                 .halo = inks.sheet(y, alpha),
                 .bounds = inks.outline(alpha)});
            // The line the pointer is on, underlined in its item's tone.
            if (view.countLit == line.mark + 1) {
                const float under = y + s.capHalf + 0.5f * kDescent * s.em;
                leaders.push_back({simd_make_float2(box.x0 + kEdgeRoom * s.em, under),
                                   simd_make_float2(box.x1 - kEdgeRoom * s.em, under), ink,
                                   inks.sheet(under, alpha)});
            }
            // Its hit reaches the disc's and the lines' either side, so the pointer passes from
            // the count down its list with the list shown all the way.
            const float reach = d.radius + s.halo; // the disc's hit, as `around` makes it
            const simd_float4 rect =
                right ? simd_make_float4(head.at.x + reach, top + float(i) * step, box.x1,
                                         top + float(i + 1) * step)
                      : simd_make_float4(left, top + float(i) * step, head.at.x - reach,
                                         top + float(i + 1) * step);
            LabelHit hit{rect, line.mark, 1, spots[line.spot].anchors, true};
            hit.listOf = view.countHover;
            labelHits.push_back(hit);
        }
    };
    // The count under the pointer lists its items, before any label is laid out, so the labels
    // keep clear of it: each labelled one's label on a line of its own beside its disc, in rank,
    // then how many more. The pointer on a line lights its item, and a click there focuses it.
    if (view.countHover != 0) {
        const auto hovered = std::find_if(drawn.begin(), drawn.end(), [&](const Drawn& d) {
            const Spot& spot = spots[d.spot];
            return spot.members > 1 && marks.pins[spot.pin].mark + 1 == view.countHover;
        });
        if (hovered != drawn.end()) {
            listCount(*hovered);
        }
    }
    std::vector<u8> tried(drawn.size(), 0);
    std::vector<u8> labelled(siblings ? marks.items.size() : 0, 0); // an item's label, once
    for (usize i = 0; i < drawn.size(); ++i) {
        const Spot& spot = spots[drawn[i].spot];
        const MarkPin& pin = marks.pins[spot.pin];
        // A label its item's disclosure keeps back shows while the pointer is on its pin.
        const bool heldBack = shown(pin.mark) == Shown::Pin && view.markHover != pin.mark + 1;
        tried[i] = spot.members > 1 || pin.label.empty() || heldBack ? 1 : 0;
        if (siblings && tried[i] == 0 && pin.mark < labelled.size()) {
            // Beside the first of its item's pins on the view, in rank: the first in tree order.
            tried[i] = labelled[pin.mark];
            labelled[pin.mark] = 1;
        }
        if (tried[i] == 0 && (spot.focused || view.markHover == pin.mark + 1)) {
            label(drawn[i], false);
            tried[i] = 1;
        }
    }
    if (history != nullptr) {
        for (usize i = 0; i < drawn.size(); ++i) {
            if (tried[i] == 0 && label(drawn[i], true)) {
                tried[i] = 1;
            }
        }
    }
    for (usize i = 0; i < drawn.size(); ++i) {
        if (tried[i] == 0) {
            // One that can't stay moves, unless it has only just moved.
            const LabelHistory::Place* place =
                history != nullptr ? &history->places[marks.pins[spots[drawn[i].spot].pin].mark]
                                   : nullptr;
            const bool resting = place != nullptr && place->side != kNowhere &&
                                 place->changed != 0 &&
                                 history->frame - place->changed < kRestFrames;
            if (!resting) {
                label(drawn[i], false);
            }
        }
    }

    // Drawn from the bottom: leaders, then pins and counts' discs, the focused one last, then text.
    for (const Leader& leader : leaders) {
        out.glyphs.push_back({.origin = leader.a,
                              .end = leader.b,
                              .scale = s.line,
                              .haloWidth = s.halo,
                              .cell = kLabelLine,
                              .ink = leader.ink,
                              .halo = leader.halo,
                              .bounds = 0});
    }
    std::stable_partition(drawn.begin(), drawn.end(),
                          [&](const Drawn& d) { return !spots[d.spot].focused; });
    for (const Drawn& d : drawn) {
        const Spot& spot = spots[d.spot];
        const MarkPin& pin = marks.pins[spot.pin];
        const float alpha = alphaOf(pin.mark);
        const bool count = spot.members > 1;
        out.glyphs.push_back({.origin = spot.at,
                              .end = simd_make_float2(0.0f, 0.0f),
                              .scale = d.radius,
                              .haloWidth = s.halo,
                              .cell = count            ? u32(kLabelCircle)
                                      : pin.shape != 0 ? pin.shape
                                                       : kLabelShapeBase + u32(pin.tone),
                              .ink = inkOf(pin.color, pin.tone, alpha * pin.opacity),
                              .halo = inks.sheet(spot.at.y, alpha),
                              .bounds = inks.outline(alpha)});
        // Nearer by as much as spreads its pins four crowds' widths across.
        const simd_float2 span = spot.high - spot.low;
        const float spread = std::max(span.x, span.y);
        const float zoom =
            count && spread >= 1.0f ? std::clamp(4.0f * join / spread, 1.5f, kCountZoom) : 0.0f;
        out.hits.push_back({around(spot.at, d.radius + s.halo).rect(), pin.mark, spot.members,
                            spot.anchors, false, zoom, spot.pins});
        if (count) {
            // "×3": how many, never read as an item's label "3", as a bare number would be.
            const std::string digits = std::to_string(spot.members);
            std::vector<u32> codes{kTimesSign};
            codes.insert(codes.end(), digits.begin(), digits.end());
            texts.push_back(
                {std::move(codes), spot.at, kCountEms * s.em, inks.sheet(spot.at.y, alpha), 0});
        }
    }
    out.glyphs.insert(out.glyphs.end(), listShapes.begin(), listShapes.end());
    out.hits.insert(out.hits.end(), labelHits.begin(), labelHits.end());
    for (const Text& text : texts) {
        const float halfWidth = 0.5f * float(text.codes.size()) * render::kLabelAdvance * text.em;
        const float capHalf = 0.5f * kCapHeight * text.em;
        out.missing +=
            render::setLabelText(text.codes, {text.centre.x - halfWidth, text.centre.y + capHalf},
                                 text.em, text.ink, text.halo, out.glyphs);
        if (out.glyphs.size() > kMaxLabelGlyphs) {
            out.glyphs.resize(kMaxLabelGlyphs);
            break;
        }
    }
    return out;
}

} // namespace geo::annotate
