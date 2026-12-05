#include "annotate/marks.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace geo::annotate {
namespace {

using Frame = std::array<float, 12>; // three columns, then the translation, as the cache keeps it

const double kSmoothTurn = std::cos(12.0 * std::numbers::pi / 180.0);

// Writes one shape's strokes, placed by a frame or in the file's own.
class Emitter {
public:
    Emitter(Marks& out, u32 mark, u32 flags, const Frame* frame, Aabb& bounds, bool& any)
        : out_(out), mark_(mark), flags_(flags), frame_(frame), bounds_(bounds), any_(any) {}

    Vec3 place(const Point& p) const {
        if (frame_ == nullptr) {
            return simd_make_double3(p[0], p[1], p[2]);
        }
        const Frame& t = *frame_;
        Vec3 q;
        for (int k = 0; k < 3; ++k) {
            q[k] = double(t[k]) * p[0] + double(t[3 + k]) * p[1] + double(t[6 + k]) * p[2] +
                   double(t[9 + k]);
        }
        return q;
    }

    void stroke(Vec3 a, Vec3 b, double along, u32 stroke, u32 more = 0) {
        MarkSegment s{};
        s.a = simd_make_float4(float(a.x), float(a.y), float(a.z), float(along));
        s.b = simd_make_float4(float(b.x), float(b.y), float(b.z), 0.0f);
        s.flags = flags_ | (stroke << kMarkStrokeShift) | more;
        s.mark = mark_;
        out_.segments.push_back(s);
        include(a);
        include(b);
    }

    // Straight strokes through `points`, the length along them running on from one to the next,
    // each end that turns less than 12 degrees into its neighbour marked smooth. A drawing turns
    // the same seen from anywhere, near enough, so this is known here, once.
    void line(const std::vector<Vec3>& points, bool closed) {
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
                   (smoothBefore ? u32(kMarkSmoothA) : 0u) |
                       (smoothAfter ? u32(kMarkSmoothB) : 0u));
            along += simd_length(at(k + 1) - at(k));
            smoothBefore = smoothAfter;
        }
    }

private:
    void include(Vec3 p) {
        if (!any_) {
            bounds_ = Aabb{p, p};
            any_ = true;
        } else {
            bounds_.min = simd_min(bounds_.min, p);
            bounds_.max = simd_max(bounds_.max, p);
        }
    }

    Marks& out_;
    u32 mark_;
    u32 flags_;
    const Frame* frame_;
    Aabb& bounds_;
    bool& any_;
};

void emit(const Shape& shape, Emitter& e) {
    const std::vector<Point>& p = shape.points;
    switch (shape.kind) {
    case Shape::Kind::Point: {
        const Vec3 at = e.place(p[0]);
        e.stroke(at, at, 0.0, kStrokeCross);
        e.stroke(at, at, 0.0, kStrokeCross, kMarkSecond);
        break;
    }
    case Shape::Kind::Polyline: {
        std::vector<Vec3> placed(p.size());
        std::transform(p.begin(), p.end(), placed.begin(),
                       [&](const Point& q) { return e.place(q); });
        e.line(placed, shape.closed);
        break;
    }
    case Shape::Kind::Circle: {
        // Round in its own frame, then placed, so a frame that turns it turns it whole.
        const Vec3 center = simd_make_double3(p[0][0], p[0][1], p[0][2]);
        const Vec3 normal = simd_normalize(simd_make_double3(p[1][0], p[1][1], p[1][2]));
        const Vec3 helper = std::abs(normal.x) < 0.9 ? simd_make_double3(1.0, 0.0, 0.0)
                                                     : simd_make_double3(0.0, 1.0, 0.0);
        const Vec3 u = simd_normalize(simd_cross(normal, helper));
        const Vec3 v = simd_cross(normal, u);
        std::vector<Vec3> placed(kCircleStrokes);
        for (u32 k = 0; k < kCircleStrokes; ++k) {
            const double angle = 2.0 * std::numbers::pi * double(k) / double(kCircleStrokes);
            const Vec3 q = center + shape.radius * (std::cos(angle) * u + std::sin(angle) * v);
            placed[k] = e.place({q.x, q.y, q.z});
        }
        e.line(placed, true);
        break;
    }
    case Shape::Kind::Axis: {
        const Vec3 from = e.place(p[0]), to = e.place(p[1]);
        e.stroke(from, to, 0.0, kStrokeAxis);
        e.stroke(from, to, 0.0, kStrokeEndOn);
        e.stroke(from, to, 0.0, kStrokeEndOn, kMarkSecond);
        break;
    }
    case Shape::Kind::Box: {
        // The twelve edges, each from a corner with the length along it starting there.
        Vec3 corners[8];
        for (u32 k = 0; k < 8; ++k) {
            corners[k] = e.place({p[(k & 1) != 0 ? 1 : 0][0], p[(k & 2) != 0 ? 1 : 0][1],
                                  p[(k & 4) != 0 ? 1 : 0][2]});
        }
        for (u32 k = 0; k < 8; ++k) {
            for (const u32 bit : {1u, 2u, 4u}) {
                if ((k & bit) == 0) {
                    e.stroke(corners[k], corners[k | bit], 0.0, kStrokeLine);
                }
            }
        }
        break;
    }
    case Shape::Kind::Dimension: {
        const Vec3 from = e.place(p[0]), to = e.place(p[1]);
        e.stroke(from, to, 0.0, kStrokeLine);
        for (const auto& [head, tail] : {std::pair{from, to}, std::pair{to, from}}) {
            e.stroke(head, tail, 0.0, kStrokeArrow);
            e.stroke(head, tail, 0.0, kStrokeArrow, kMarkSecond);
        }
        break;
    }
    case Shape::Kind::Mesh:
        break; // drawn as a part is
    }
}

} // namespace

std::optional<u32> Marks::find(u32 layer, u32 item) const {
    const auto at = std::lower_bound(items.begin(), items.end(), std::pair{layer, item},
                                     [](const MarkItem& m, std::pair<u32, u32> key) {
                                         return std::pair{m.layer, m.item} < key;
                                     });
    if (at == items.end() || at->layer != layer || at->item != item) {
        return std::nullopt;
    }
    return u32(at - items.begin());
}

Aabb Marks::reach(const Aabb& bounds) const {
    if (!extent_) {
        return bounds;
    }
    // Marks far beyond the model are cut off, rather than spreading the depth range so thin that
    // the model's own depths run together.
    const Vec3 middle = bounds.center();
    const double far = 100.0 * std::max(bounds.radius(), 1e-3);
    const Vec3 lo = simd_max(extent_->min, middle - far), hi = simd_min(extent_->max, middle + far);
    return {simd_min(bounds.min, lo), simd_max(bounds.max, hi)};
}

Marks buildMarks(const LayerSet& layers, const scene::Scene& scene) {
    Marks out;
    const std::vector<LayerSet::Shown>& shown = layers.layers();
    for (u32 l = 0; l < shown.size(); ++l) {
        const LayerSet::Shown& s = shown[l];
        if (s.hidden || !s.report || s.document >= scene.documentCount() ||
            !scene.document(s.document).hasModel()) {
            continue;
        }
        const format::SegmentView& model = scene.document(s.document).model();
        const std::vector<ShapeOutcome>& frames = s.report->shapes;
        usize nextFrame = 0;
        for (u32 i = 0; i < s.layer.items.size(); ++i) {
            const Item& item = s.layer.items[i];
            if (item.shapes.empty()) {
                continue;
            }
            const u32 mark = u32(out.items.size());
            Aabb bounds{};
            bool any = false;
            for (u32 k = 0; k < item.shapes.size(); ++k) {
                const Shape& shape = item.shapes[k];
                const u32 flags =
                    u32(shape.tone.value_or(item.markTone())) | (u32(shape.role) << kMarkRoleShift);
                if (!shape.in) {
                    Emitter e(out, mark, flags, nullptr, bounds, any);
                    emit(shape, e);
                    continue;
                }
                // Its frame's outcome: the report lists every shape with an `in`, in order.
                while (nextFrame < frames.size() &&
                       std::pair{frames[nextFrame].item, frames[nextFrame].shape} <
                           std::pair{i, k}) {
                    ++nextFrame;
                }
                if (nextFrame == frames.size() || frames[nextFrame].item != i ||
                    frames[nextFrame].shape != k ||
                    frames[nextFrame].resolution.status != Status::Ok) {
                    continue;
                }
                for (const u32 node : frames[nextFrame].resolution.nodes) {
                    const std::optional<Frame> frame = nodeFrame(model, node);
                    if (frame) {
                        Emitter e(out, mark, flags, &*frame, bounds, any);
                        emit(shape, e);
                    }
                }
            }
            if (any) {
                out.items.push_back({l, i, bounds});
                out.extent_ = out.extent_ ? Aabb{simd_min(out.extent_->min, bounds.min),
                                                 simd_max(out.extent_->max, bounds.max)}
                                          : bounds;
            }
        }
    }
    return out;
}

} // namespace geo::annotate
