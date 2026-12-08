#include "annotate/check.h"

#include "base/fmt.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace geo::annotate {
namespace {

// Whether the item at `mark` among the marks' items is a drawing's (ADR 0023).
bool drawnItem(const Marks& marks, u32 mark) {
    return mark < marks.items.size() && marks.items[mark].layer == kDrawnLayer;
}

bool overlap(simd_float4 a, simd_float4 b) {
    return a.x < b.z && b.x < a.z && a.y < b.w && b.y < a.w;
}

bool contains(simd_float4 r, simd_float2 p, float slack) {
    return p.x >= r.x - slack && p.x <= r.z + slack && p.y >= r.y - slack && p.y <= r.w + slack;
}

// Whether the segment from a to b passes through the rectangle, by sampling it finely.
bool crosses(simd_float2 a, simd_float2 b, simd_float4 r) {
    for (int k = 1; k < 64; ++k) {
        const simd_float2 p = a + (b - a) * (float(k) / 64.0f);
        if (p.x > r.x && p.x < r.z && p.y > r.y && p.y < r.w) {
            return true;
        }
    }
    return false;
}

bool crosses(simd_float2 a, simd_float2 b, simd_float2 c, simd_float2 d) {
    const auto side = [](simd_float2 p, simd_float2 q, simd_float2 r) {
        return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x);
    };
    const float d1 = side(c, d, a), d2 = side(c, d, b), d3 = side(a, b, c), d4 = side(a, b, d);
    return ((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0));
}

float length(simd_float2 v) {
    return std::sqrt(v.x * v.x + v.y * v.y);
}

// A detail view's ring: whether a box touches its line, or a segment from outside it meets it.
struct RingLine {
    simd_float2 centre{};
    float radius = 0.0f, half = 0.0f;

    bool touches(simd_float4 r) const {
        const float nx = std::clamp(centre.x, r.x, r.z) - centre.x,
                    ny = std::clamp(centre.y, r.y, r.w) - centre.y;
        const float fx = std::max(std::abs(r.x - centre.x), std::abs(r.z - centre.x)),
                    fy = std::max(std::abs(r.y - centre.y), std::abs(r.w - centre.y));
        return std::sqrt(nx * nx + ny * ny) < radius + half &&
               std::sqrt(fx * fx + fy * fy) > radius - half;
    }
    // By sampling, as for boxes. A leader from a pin within the ring must cross it, so one whose
    // foot, at a, is within the line's outer edge is left to the layout.
    bool crossed(simd_float2 a, simd_float2 b) const {
        if (length(a - centre) < radius + half) {
            return false;
        }
        for (int k = 0; k <= 64; ++k) {
            const float d = length(a + (b - a) * (float(k) / 64.0f) - centre);
            if (d > radius - half && d < radius + half) {
                return true;
            }
        }
        return false;
    }
};

} // namespace

LayoutProblems checkLayout(const Marks& marks, const LabelView& view, const LabelLayout& layout) {
    LayoutProblems problems;
    static_assert(sizeof(LabelGlyph) == 40, "a glyph has no padding to hash");
    u64 hash = 14695981039346656037ull;
    for (const LabelGlyph& g : layout.glyphs) {
        const auto* bytes = reinterpret_cast<const u8*>(&g);
        for (usize b = 0; b < sizeof(LabelGlyph); ++b) {
            hash = (hash ^ bytes[b]) * 1099511628211ull;
        }
    }
    problems.hash = hash;
    problems.values = layout.values;
    problems.crowded = layout.crowded;
    problems.outside = layout.offView;
    const float x0 = float(view.insets.left), y0 = float(view.insets.top),
                x1 = float(view.viewport.width - view.insets.right),
                y1 = float(view.viewport.height - view.insets.bottom);
    const simd_float4 clear = simd_make_float4(x0, y0, x1, y1);
    const float reach = kPinPoints * view.pixelsPerPoint; // a pin's radius
    const std::vector<LabelHit>& hits = layout.hits;
    // The overlay's cube and scale bar, and a detail view's square, where nothing goes; and the
    // line of its ring, which labels, values and leaders keep clear of (ADR 0022 #7).
    std::vector<simd_float4> kept;
    for (const simd_float4& r : view.keepOut) {
        if (r.z > r.x && r.w > r.y) {
            kept.push_back(r);
        }
    }
    std::optional<RingLine> ring;
    if (view.detail != nullptr) {
        const simd_float4 r = view.detail->rect;
        if (r.z > r.x && r.w > r.y) {
            kept.push_back(r);
        }
        if (view.detail->ring > 0.0f) {
            // Its ink, 0.6 points either side, and its halo of a point.
            ring = RingLine{view.detail->spot, view.detail->ring, 1.6f * view.pixelsPerPoint};
        }
    }
    u32 counted = 0;
    for (usize i = 0; i < hits.size(); ++i) {
        const LabelHit& hit = hits[i];
        const simd_float2 centre = {(hit.rect.x + hit.rect.z) / 2, (hit.rect.y + hit.rect.w) / 2};
        if (hit.label) {
            ++problems.labels;
            if (hit.rect.x < x0 || hit.rect.y < y0 || hit.rect.z > x1 || hit.rect.w > y1) {
                ++problems.outside;
            }
        } else {
            hit.count > 1 ? ++problems.counts : ++problems.pins;
            counted += hit.pins;
            if (!contains(clear, centre, 0.0f)) {
                ++problems.outside;
            }
        }
        // Over the cube, the scale bar or a detail view: a label anywhere; a pin's ink, its halo
        // aside. A label on a detail view's ring.
        if (std::any_of(kept.begin(), kept.end(),
                        [&](const simd_float4& r) {
                            return hit.label ? overlap(hit.rect, r)
                                             : contains(r, centre, reach - 1);
                        }) ||
            (hit.label && ring && ring->touches(hit.rect))) {
            ++problems.outside;
        }
        // The focused pin is drawn over the rest, as the layout means it to be.
        const auto focusedPin = [&](const LabelHit& h) {
            return !h.label && h.count == 1 && view.markFocus == h.mark + 1;
        };
        for (usize j = 0; j < i; ++j) {
            if (overlap(hit.rect, hits[j].rect) && !focusedPin(hit) && !focusedPin(hits[j])) {
                ++problems.overlaps;
            }
        }
    }
    // Every pin whose anchor is well inside the clear area is drawn, alone or in a count; none
    // outside it is. A pin's own reach either side of the edge is left to the layout.
    u32 inside = 0, near = 0;
    const auto onScreen = [&](Vec3 anchor) -> std::optional<simd_float2> {
        const nav::NdcPoint ndc = view.camera.project(anchor, view.viewport);
        if (ndc.viewDepth <= 0.0) {
            return std::nullopt;
        }
        return simd_make_float2(float((ndc.x * 0.5 + 0.5) * view.viewport.width),
                                float((0.5 - ndc.y * 0.5) * view.viewport.height));
    };
    // The focused pin, which those that would crowd with it are left out under.
    // With a pin at each placement, the first in order that is on the view, as the layout ranks.
    std::optional<simd_float2> focus;
    for (const MarkPin& p : marks.pins) {
        if (view.markFocus == p.mark + 1 && !focus) {
            const std::optional<simd_float2> at = onScreen(p.anchor);
            if (at && at->x >= x0 + reach && at->x <= x1 - reach && at->y >= y0 + reach &&
                at->y <= y1 - reach) {
                focus = at;
            }
        }
    }
    const float join = 2.0f * reach + kCrowdPoints * view.pixelsPerPoint;
    for (const MarkPin& p : marks.pins) {
        const std::optional<simd_float2> at = onScreen(p.anchor);
        if (!at || (p.mark < marks.items.size() &&
                    shownNow(marks.items[p.mark], p.mark, view.markFocus) == Shown::Nothing)) {
            continue; // or its item shows nothing beside the focus, as its aside says
        }
        const float px = at->x, py = at->y;
        bool underFocus = false;
        if (focus && view.markFocus != p.mark + 1) {
            const simd_float2 d = *at - *focus;
            underFocus = d.x * d.x + d.y * d.y < (join + 1) * (join + 1);
        }
        // As the layout leaves out what a section cuts away.
        const bool cut = std::any_of(view.sectionPlanes.begin(), view.sectionPlanes.end(),
                                     [&](const simd_float4& plane) {
                                         return p.anchor.x * plane.x + p.anchor.y * plane.y +
                                                    p.anchor.z * plane.z + plane.w >
                                                0.0;
                                     });
        if (cut) {
            continue;
        }
        // A pin by the cube or the scale bar, or by a drawing's fixed text with its halo, is left
        // out.
        const auto by = [&](const simd_float4& r, float slack) {
            return contains(r, simd_make_float2(px, py), slack);
        };
        const float haloed = reach + kHaloPoints * view.pixelsPerPoint + 1;
        const bool byKept = std::any_of(kept.begin(), kept.end(),
                                        [&](const simd_float4& r) { return by(r, reach + 1); }) ||
                            std::any_of(hits.begin(), hits.end(), [&](const LabelHit& h) {
                                return h.fixed && by(h.rect, haloed);
                            });
        inside += !byKept && !underFocus && px >= x0 + reach + 1 && px <= x1 - reach - 1 &&
                  py >= y0 + reach + 1 && py <= y1 - reach - 1;
        near += px >= x0 + reach - 1 && px <= x1 - reach + 1 && py >= y0 + reach - 1 &&
                py <= y1 - reach + 1;
    }
    // A count by a drawing's fixed text is left out with its pins, as the layout says.
    const u32 accounted = counted + layout.underText;
    problems.missing = inside > accounted ? inside - accounted : 0;
    problems.stray = counted > near ? counted - near : 0;
    // A dimension's value on a detail view's ring.
    for (const simd_float4& box : layout.valueBoxes) {
        if (ring && ring->touches(box)) {
            ++problems.outside;
        }
    }
    // Drawings' dimensions whose middle is on the view: two arrows drawn inside a line too short
    // for them cross into a blob.
    for (const MarkText& text : marks.texts) {
        if (!drawnItem(marks, text.mark)) {
            continue;
        }
        const Vec3 middle = (text.from + text.to) * 0.5;
        const bool cutAway = std::any_of(
            view.sectionPlanes.begin(), view.sectionPlanes.end(), [&](const simd_float4& plane) {
                return middle.x * plane.x + middle.y * plane.y + middle.z * plane.z + plane.w > 0.0;
            });
        const std::optional<DimensionOnView> on = dimensionOnView(text, view);
        if (cutAway || !on || !contains(clear, on->middle, 0.0f)) {
            continue;
        }
        if (!text.outside && on->span < float(kArrowsInsidePoints) * view.pixelsPerPoint) {
            ++problems.crossedArrows;
        }
    }
    // A value standing off with its line goes on the line's far side from its points: between
    // them, it lies over what it measures.
    for (usize v = 0; v < layout.valueInks.size() && v < layout.valueTexts.size(); ++v) {
        const MarkText& text = marks.texts[layout.valueTexts[v]];
        const std::optional<DimensionOnView> on = dimensionOnView(text, view);
        if (text.offset == 0.0f || !on || !drawnItem(marks, text.mark)) {
            continue;
        }
        const simd_float4 ink = layout.valueInks[v];
        const simd_float2 centre = {(ink.x + ink.z) / 2, (ink.y + ink.w) / 2};
        const simd_float2 far = on->across * (text.offset < 0.0f ? -1.0f : 1.0f);
        const simd_float2 out = centre - on->line;
        if (out.x * far.x + out.y * far.y < -0.5f) {
            ++problems.valuesInside;
        }
    }
    // Leaders: from their pin's edge to their label's, crossing nothing but their own two, nor a
    // detail view's ring unless they start within it. A detail view's own lines are not leaders.
    std::vector<std::pair<simd_float2, simd_float2>> leaders;
    for (usize g = layout.detailGlyphs; g < layout.glyphs.size(); ++g) {
        if (layout.glyphs[g].cell == kLabelLine) {
            leaders.push_back({layout.glyphs[g].origin, layout.glyphs[g].end});
        }
    }
    for (usize i = 0; i < leaders.size(); ++i) {
        const auto [a, b] = leaders[i];
        problems.crossings += ring && ring->crossed(a, b) ? 1 : 0;
        for (usize j = 0; j < i; ++j) {
            problems.crossings += crosses(a, b, leaders[j].first, leaders[j].second) ? 1 : 0;
        }
        for (const LabelHit& hit : hits) {
            if (crosses(a, b, hit.rect) && !contains(hit.rect, a, 0.5f) &&
                !contains(hit.rect, b, 0.5f)) {
                ++problems.crossings;
            }
        }
    }
    return problems;
}

Steadiness checkSteadiness(const Marks& marks, LabelView view) {
    Steadiness steadiness;
    LabelHistory history;
    const nav::Camera start = view.camera;
    const Vec3 target = start.target();
    const Vec3 offset = start.position - target;
    std::vector<std::vector<std::pair<u32, u8>>> sides(marks.items.size()); // (frame, side)
    for (u32 degree = 0; degree < 360; ++degree) {
        const double a = double(degree) * 3.141592653589793 / 180.0;
        const Vec3 turned =
            simd_make_double3(offset.x * std::cos(a) - offset.y * std::sin(a),
                              offset.x * std::sin(a) + offset.y * std::cos(a), offset.z);
        view.camera = start;
        view.camera.lookAt(target + turned, target, simd_make_double3(0.0, 0.0, 1.0));
        const LabelLayout layout = layoutLabels(marks, view, &history);
        steadiness.unclean += checkLayout(marks, view, layout).clean() ? 0 : 1;
        ++steadiness.frames;
        for (u32 m = 0; m < history.places.size() && m < sides.size(); ++m) {
            const u8 side = history.places[m].side;
            if (side != 0xFF && (sides[m].empty() || sides[m].back().second != side)) {
                sides[m].push_back({history.frame, side});
            }
        }
    }
    for (u32 m = 0; m < sides.size(); ++m) {
        const auto& s = sides[m];
        // The focused label never hides, so it moves where it must: counted apart.
        u32& most = view.markFocus == m + 1 ? steadiness.focusMoves : steadiness.mostMoves;
        most = std::max(most, u32(s.empty() ? 0 : s.size() - 1));
        bool back = false;
        for (usize k = 2; k < s.size(); ++k) {
            back = back ||
                   (s[k].second == s[k - 2].second && s[k].first - s[k - 1].first < kSteadyFrames);
        }
        steadiness.backAndForth += back ? 1 : 0;
    }
    return steadiness;
}

FocusSeen checkFocus(const Marks& marks, const LabelView& view, const LabelLayout& layout, u32 mark,
                     std::optional<Aabb> framed) {
    FocusSeen seen;
    seen.valuesLeftOut = view.markFocus == mark + 1 ? layout.crowdedFocus : 0;
    bool labelled = false;
    for (const MarkPin& pin : marks.pins) {
        if (pin.mark == mark) {
            seen.pinned = true;
            labelled = labelled || !pin.label.empty();
            framed = framed.value_or(Aabb{pin.anchor, pin.anchor});
        }
    }
    if (!framed) {
        seen.onView = 1.0f; // nothing of its own to frame: the view keeps the whole file
        return seen;
    }
    const Aabb& box = *framed;
    bool pinShown = false, labelShown = false;
    for (const LabelHit& hit : layout.hits) {
        if (hit.mark == mark && hit.count == 1) {
            (hit.label ? labelShown : pinShown) = true;
        }
    }
    seen.shown = seen.pinned && pinShown && (!labelled || labelShown);
    // Its box's corners as they appear, and how much of what they span the clear area holds.
    float x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    for (u32 corner = 0; corner < 8; ++corner) {
        const Vec3 p = simd_make_double3(corner & 1 ? box.max.x : box.min.x,
                                         corner & 2 ? box.max.y : box.min.y,
                                         corner & 4 ? box.max.z : box.min.z);
        const nav::NdcPoint ndc = view.camera.project(p, view.viewport);
        if (ndc.viewDepth <= 0.0) {
            return seen; // behind the eye: not on the view as a whole
        }
        const float px = float((ndc.x * 0.5 + 0.5) * view.viewport.width),
                    py = float((0.5 - ndc.y * 0.5) * view.viewport.height);
        x0 = std::min(x0, px), y0 = std::min(y0, py), x1 = std::max(x1, px), y1 = std::max(y1, py);
    }
    const float cx0 = float(view.insets.left), cy0 = float(view.insets.top),
                cx1 = float(view.viewport.width - view.insets.right),
                cy1 = float(view.viewport.height - view.insets.bottom);
    const float w = std::max(x1 - x0, 1.0f), h = std::max(y1 - y0, 1.0f);
    const float iw = std::clamp(std::min(x1, cx1) - std::max(x0, cx0), 0.0f, w),
                ih = std::clamp(std::min(y1, cy1) - std::max(y0, cy0), 0.0f, h);
    // A box seen edge on, or a point, is a pixel across: on the view if that pixel is.
    seen.onView = (x1 - x0 < 1.0f || y1 - y0 < 1.0f)
                      ? float(x0 >= cx0 - 1 && x1 <= cx1 + 1 && y0 >= cy0 - 1 && y1 <= cy1 + 1)
                      : (iw * ih) / (w * h);
    return seen;
}

std::string layoutProblemsJson(const LayoutProblems& p, const Steadiness* s, const FocusSeen* f) {
    char hash[17];
    for (int d = 0; d < 16; ++d) {
        hash[d] = "0123456789abcdef"[(p.hash >> (60 - 4 * d)) & 0xF];
    }
    hash[16] = '\0';
    std::string json =
        fmt("{{\"labels\": {}, \"pins\": {}, \"counts\": {}, \"values\": {}, \"hash\": \"{}\", "
            "\"overlaps\": {}, \"outside\": {}, \"crossings\": {}, \"missing\": {}, "
            "\"stray\": {}, \"crowded\": {}, \"crossedArrows\": {}, \"valuesInside\": {}",
            p.labels, p.pins, p.counts, p.values, hash, p.overlaps, p.outside, p.crossings,
            p.missing, p.stray, p.crowded, p.crossedArrows, p.valuesInside);
    if (s != nullptr) {
        json += fmt(", \"steadiness\": {{\"frames\": {}, \"mostMoves\": {}, \"focusMoves\": {}, "
                    "\"backAndForth\": {}, \"unclean\": {}}}",
                    s->frames, s->mostMoves, s->focusMoves, s->backAndForth, s->unclean);
    }
    if (f != nullptr) {
        json += fmt(", \"focus\": {{\"pinned\": {}, \"shown\": {}, \"onView\": {:.3f}, "
                    "\"valuesLeftOut\": {}, \"seen\": {}}}",
                    f->pinned, f->shown, f->onView, f->valuesLeftOut, f->seen());
    }
    return json + "}";
}

InkBoxes inkBoxes(const Marks& marks, const LabelLayout& layout) {
    InkBoxes out;
    for (usize v = 0; v < layout.valueInks.size() && v < layout.valueTexts.size(); ++v) {
        if (drawnItem(marks, marks.texts[layout.valueTexts[v]].mark)) {
            out.values.push_back(layout.valueInks[v]);
        }
    }
    out.labels = layout.labelInks;
    return out;
}

InkProblems checkInk(const InkBoxes& boxes, std::span<const u32> ids, u32 width, u32 height,
                     const std::function<u32(u32)>& partOf) {
    InkProblems problems;
    if (ids.size() < usize(width) * height) {
        return problems;
    }
    const auto at = [&](u32 x, u32 y) { return ids[usize(y) * width + x]; };
    const auto stroke = [](u32 id) { return id >= kMarkIdBase && id < kCubeIdBase; };
    // The pixels a box covers whole, its edges' part-covered ones aside.
    const auto pixels = [&](simd_float4 box, auto&& each) {
        const u32 x0 = u32(std::clamp(std::ceil(box.x), 0.0f, float(width)));
        const u32 y0 = u32(std::clamp(std::ceil(box.y), 0.0f, float(height)));
        const u32 x1 = u32(std::clamp(std::floor(box.z), 0.0f, float(width)));
        const u32 y1 = u32(std::clamp(std::floor(box.w), 0.0f, float(height)));
        for (u32 y = y0; y < y1; ++y) {
            for (u32 x = x0; x < x1; ++x) {
                if (each(x, y)) {
                    return true;
                }
            }
        }
        return false;
    };
    const auto overStroke = [&](u32 x, u32 y) { return stroke(at(x, y)); };
    // Where the model meets the sheet, or one part another: two pixels side by side, neither a
    // stroke's, of different parts, the sheet's being none.
    const auto part = [&](u32 id) { return id == 0 ? 0u : partOf(id); };
    const auto onOutline = [&](u32 x, u32 y) {
        const auto plain = [&](u32 id) { return id < kMarkIdBase; }; // the model's, or the sheet's
        if (!plain(at(x, y))) {
            return false;
        }
        const u32 mine = part(at(x, y));
        for (const auto [dx, dy] :
             {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
            const u32 nx = u32(i64(x) + dx), ny = u32(i64(y) + dy); // past the edge, a large one
            if (nx < width && ny < height && plain(at(nx, ny)) && part(at(nx, ny)) != mine) {
                return true;
            }
        }
        return false;
    };
    for (const simd_float4& box : boxes.values) {
        problems.valuesOverStrokes += pixels(box, overStroke) ? 1 : 0;
        problems.valuesOverOutline += pixels(box, onOutline) ? 1 : 0;
    }
    for (const simd_float4& box : boxes.labels) {
        problems.labelsOverStrokes += pixels(box, overStroke) ? 1 : 0;
    }
    return problems;
}

std::string withInkProblems(std::string json, const InkProblems& p) {
    if (json.empty() || json.back() != '}') {
        return json;
    }
    json.pop_back();
    return json + fmt(", \"valuesOverStrokes\": {}, \"labelsOverStrokes\": {}, "
                      "\"valuesOverOutline\": {}}}",
                      p.valuesOverStrokes, p.labelsOverStrokes, p.valuesOverOutline);
}

} // namespace geo::annotate
