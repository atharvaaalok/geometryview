#include "kit/marks.h"

#include "annotate/strokes.h"
#include "model/visibility.h"
#include "render/labels.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace geo::kit {
namespace {

// Writes one shape's strokes, placed by a frame or in the file's own.
class Emitter {
public:
    Emitter(Marks& out, u32 mark, u32 flags, const Frame* frame)
        : out_(out), mark_(mark), flags_(flags), frame_(frame), strokes_(out, mark, flags) {}

    void text(Vec3 from, Vec3 to, const std::string& utf8) {
        if (!utf8.empty()) {
            out_.texts.push_back(
                {from, to, render::codePoints(utf8), mark_, Tone(flags_ & kMarkToneMask)});
        }
    }

    Vec3 place(const Point& p) const {
        const Vec3 q = simd_make_double3(p[0], p[1], p[2]);
        return frame_ == nullptr ? q : placed(*frame_, q);
    }

    void stroke(Vec3 a, Vec3 b, double along, u32 stroke, u32 more = 0) {
        strokes_.stroke(a, b, along, stroke, more);
    }
    void line(const std::vector<Vec3>& points, bool closed) { strokes_.line(points, closed); }
    std::optional<Aabb> bounds() const { return strokes_.bounds(); }

private:
    Marks& out_;
    u32 mark_;
    u32 flags_;
    const Frame* frame_;
    StrokeWriter strokes_;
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
        e.text(from, to, shape.text);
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

// The middle of each placement of the one part item `item` names, its outcomes from `first` in
// `outcomes`, where its own targets name just one part (a definition), placed more than once; none
// otherwise. Each gets a pin.
std::vector<Vec3> partAnchors(const scene::Document& document, const std::vector<Outcome>& outcomes,
                              usize first, u32 item, const Item& named) {
    const Outcome* only = nullptr;
    for (usize k = first; k < outcomes.size() && outcomes[k].item == item; ++k) {
        const Emphasis& emphasis = named.emphasis[outcomes[k].emphasis];
        if (emphasis.place != 0 || outcomes[k].resolution.status != Status::Ok) {
            continue;
        }
        if (only != nullptr || emphasis.target.form != Target::Form::Part) {
            return {};
        }
        only = &outcomes[k];
    }
    if (only == nullptr || only->resolution.nodes.size() < 2) {
        return {};
    }
    const format::SegmentView& model = document.model();
    std::vector<Vec3> anchors;
    for (const u32 node : only->resolution.nodes) {
        if (node >= model.nodes.size()) {
            continue;
        }
        std::optional<Aabb> box;
        for (u32 o = model.nodes[node].firstOccurrence;
             o < model.nodes[node].occurrenceEnd && o < model.occurrences.size(); ++o) {
            if (const std::optional<Aabb> part =
                    model::occurrenceBox(document, model.occurrences[o])) {
                box = box ? Aabb{simd_min(box->min, part->min), simd_max(box->max, part->max)}
                          : *part;
            }
        }
        if (box) {
            anchors.push_back(box->center());
        }
    }
    return anchors;
}

// The box of what the item `item` names, its outcomes from `first` in `outcomes`: every occurrence
// under a node it names, and every one with a face it names; with `place`, what that place of it
// names. None if those have no known bounds.
std::optional<Aabb> namedBox(const scene::Document& document, const std::vector<Outcome>& outcomes,
                             usize first, u32 item, const Item& named, u32 place = 0) {
    const format::SegmentView& model = document.model();
    std::optional<Aabb> box;
    const auto take = [&](u32 o) {
        if (o >= model.occurrences.size()) {
            return;
        }
        if (const std::optional<Aabb> part = model::occurrenceBox(document, model.occurrences[o])) {
            box = box ? Aabb{simd_min(box->min, part->min), simd_max(box->max, part->max)} : *part;
        }
    };
    for (usize k = first; k < outcomes.size() && outcomes[k].item == item; ++k) {
        const Resolution& resolution = outcomes[k].resolution;
        if (resolution.status != Status::Ok ||
            named.emphasis[outcomes[k].emphasis].place != place) {
            continue; // the item's own targets, or one place's
        }
        for (const u32 node : resolution.nodes) {
            if (node < model.nodes.size()) {
                for (u32 o = model.nodes[node].firstOccurrence; o < model.nodes[node].occurrenceEnd;
                     ++o) {
                    take(o);
                }
            }
        }
        for (const FaceRef& face : resolution.faces) {
            take(face.occurrence);
        }
    }
    return box;
}

} // namespace

Marks buildMarks(const LayerSet& layers, const scene::Scene& scene) {
    Marks out;
    MeshRequestWriter request;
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
        const std::vector<Outcome>& outcomes = s.report->outcomes;
        usize nextOutcome = 0;
        for (u32 i = 0; i < s.layer.items.size(); ++i) {
            const Item& item = s.layer.items[i];
            const bool pinned =
                !item.label.empty() || item.anchor || item.show.overview != Overview::Everything;
            if (item.shapes.empty() && !pinned) {
                continue;
            }
            const u32 mark = u32(out.items.size());
            Aabb bounds{};
            bool any = false;
            // The placements every shape drawn is placed at, while they all share them, and the
            // box of the shapes at each: a pin stands at every one (fault: one pin between four
            // screws). `shared` ends up empty once two shapes are placed differently.
            std::vector<Frame> shared;
            std::vector<Aabb> boxes;
            bool sharing = true;
            const auto share = [&](const std::vector<Frame>& placements) {
                if (!sharing) {
                    return;
                }
                if (shared.empty() && boxes.empty()) {
                    shared = placements;
                    boxes.assign(placements.size(), Aabb{});
                } else if (placements.size() != shared.size() ||
                           std::memcmp(placements.data(), shared.data(),
                                       shared.size() * sizeof(Frame)) != 0) {
                    sharing = false;
                    shared.clear();
                }
            };
            std::vector<bool> opened; // whether boxes[k] holds anything yet
            // Widens the box of placement `f` by `box`, while the shapes share their placements.
            const auto widen = [&](usize f, const Aabb& box) {
                if (sharing && f < boxes.size()) {
                    boxes[f] = opened[f] ? Aabb{simd_min(boxes[f].min, box.min),
                                                simd_max(boxes[f].max, box.max)}
                                         : box;
                    opened[f] = true;
                }
            };
            for (u32 k = 0; k < item.shapes.size(); ++k) {
                const Shape& shape = item.shapes[k];
                const Tone tone = shape.tone.value_or(item.markTone());
                const u32 flags =
                    u32(tone) | (u32(shape.role) << kMarkRoleShift) |
                    (item.show.overview != Overview::Everything ? u32(kMarkHideIdle) : 0u) |
                    (item.show.overview != Overview::Everything || item.show.aside != Aside::Faded
                         ? u32(kMarkHideAside)
                         : 0u);
                // Its outcome, if the report lists it: every shape with an `in` is, in order, and
                // a mesh that can't be drawn is.
                while (nextFrame < frames.size() &&
                       std::pair{frames[nextFrame].item, frames[nextFrame].shape} <
                           std::pair{i, k}) {
                    ++nextFrame;
                }
                const bool listed = nextFrame < frames.size() && frames[nextFrame].item == i &&
                                    frames[nextFrame].shape == k;
                if (listed && frames[nextFrame].resolution.status != Status::Ok) {
                    continue;
                }
                std::vector<Frame> placements;
                if (!shape.in) {
                    placements.push_back(kIdentityFrame);
                } else if (listed) {
                    for (const u32 node : frames[nextFrame].resolution.nodes) {
                        if (const std::optional<Frame> frame = nodeFrame(model, node)) {
                            placements.push_back(*frame);
                        }
                    }
                }
                if (shape.kind == Shape::Kind::Mesh) {
                    if (placements.empty() ||
                        !request.add(shape.points, shape.triangles, placements)) {
                        continue;
                    }
                    share(placements);
                    opened.resize(boxes.size(), false);
                    out.meshes.push_back({mark, tone, u32(placements.size()), std::nullopt, 1.0f,
                                          MarkMesh::kNoField});
                    // Its box in its own frame, placed by each placement's corners.
                    Aabb own{simd_make_double3(INFINITY, INFINITY, INFINITY),
                             simd_make_double3(-INFINITY, -INFINITY, -INFINITY)};
                    for (const Point& p : shape.points) {
                        const Vec3 q = simd_make_double3(p[0], p[1], p[2]);
                        own = {simd_min(own.min, q), simd_max(own.max, q)};
                    }
                    for (usize f = 0; f < placements.size(); ++f) {
                        Aabb at{};
                        for (u32 c = 0; c < 8; ++c) {
                            const Vec3 corner =
                                simd_make_double3((c & 1) != 0 ? own.max.x : own.min.x,
                                                  (c & 2) != 0 ? own.max.y : own.min.y,
                                                  (c & 4) != 0 ? own.max.z : own.min.z);
                            const Vec3 q = placed(placements[f], corner);
                            at = c == 0 ? Aabb{q, q}
                                        : Aabb{simd_min(at.min, q), simd_max(at.max, q)};
                        }
                        bounds =
                            any ? Aabb{simd_min(bounds.min, at.min), simd_max(bounds.max, at.max)}
                                : at;
                        any = true;
                        widen(f, at);
                    }
                    continue;
                }
                share(placements);
                opened.resize(boxes.size(), false);
                for (usize f = 0; f < placements.size(); ++f) {
                    Emitter e(out, mark, flags, shape.in ? &placements[f] : nullptr);
                    emit(shape, e);
                    if (!e.bounds()) {
                        continue;
                    }
                    const Aabb at = *e.bounds();
                    bounds =
                        any ? Aabb{simd_min(bounds.min, at.min), simd_max(bounds.max, at.max)} : at;
                    any = true;
                    widen(f, at);
                }
            }
            // Its pins: at its anchor; else amid its marks, at each placement they share; else
            // amid what it names, at each placement of the one part it names; else at each of the
            // places it gives.
            std::vector<Vec3> anchors;
            if (pinned) {
                while (nextOutcome < outcomes.size() && outcomes[nextOutcome].item < i) {
                    ++nextOutcome;
                }
                if (item.anchor) {
                    anchors.push_back(
                        simd_make_double3((*item.anchor)[0], (*item.anchor)[1], (*item.anchor)[2]));
                } else if (any && sharing && shared.size() > 1 &&
                           std::all_of(opened.begin(), opened.end(), [](bool o) { return o; })) {
                    for (const Aabb& box : boxes) {
                        anchors.push_back(box.center());
                    }
                } else if (any) {
                    anchors.push_back(bounds.center());
                } else {
                    const scene::Document& document = scene.document(s.document);
                    anchors = partAnchors(document, outcomes, nextOutcome, i, item);
                    if (anchors.empty()) {
                        if (const std::optional<Aabb> named =
                                namedBox(document, outcomes, nextOutcome, i, item)) {
                            anchors.push_back(named->center());
                        }
                    }
                    // Naming nothing of its own: at each of its places.
                    if (anchors.empty()) {
                        for (u32 q = 0; q < item.places.size(); ++q) {
                            const Place& p = item.places[q];
                            if (p.view.frame) {
                                const Box& f = *p.view.frame;
                                anchors.push_back(simd_make_double3(f.min[0] + f.max[0],
                                                                    f.min[1] + f.max[1],
                                                                    f.min[2] + f.max[2]) *
                                                  0.5);
                            } else if (const std::optional<Aabb> named = namedBox(
                                           document, outcomes, nextOutcome, i, item, q + 1)) {
                                anchors.push_back(named->center());
                            }
                        }
                    }
                }
            }
            if (!any && anchors.empty()) {
                continue;
            }
            out.items.push_back(
                {l, i, any ? std::optional<Aabb>(bounds) : std::nullopt, item.show});
            if (any) {
                out.takeIn(bounds);
            }
            if (!anchors.empty()) {
                const std::vector<u32> label = shownLabel(item.label);
                for (const Vec3& anchor : anchors) {
                    MarkPin pin;
                    pin.anchor = anchor;
                    pin.label = label;
                    pin.mark = mark;
                    pin.tone = item.markTone();
                    out.pins.push_back(std::move(pin));
                }
            }
        }
    }
    out.meshRequest = request.write();
    return out;
}

} // namespace geo::kit
