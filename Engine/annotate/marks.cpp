#include "annotate/marks.h"

#include "format/mesh_request.h"
#include "model/visibility.h"
#include "render/labels.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace geo::annotate {
namespace {

using Frame = std::array<float, 12>; // three columns, then the translation, as the cache keeps it

const double kSmoothTurn = std::cos(12.0 * std::numbers::pi / 180.0);
constexpr Frame kIdentity = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

Vec3 placed(const Frame& t, Vec3 p) {
    Vec3 q;
    for (int k = 0; k < 3; ++k) {
        q[k] =
            double(t[k]) * p.x + double(t[3 + k]) * p.y + double(t[6 + k]) * p.z + double(t[9 + k]);
    }
    return q;
}

// The meshes of a request, gathered array by array, and written once all are in.
class MeshRequestWriter {
public:
    // Adds a mesh at its placements, unless that would take the request past a limit.
    bool add(const Shape& shape, const std::vector<Frame>& placements) {
        if (meshes_.size() + 1 > format::kMaxRequestMeshes ||
            points_.size() / 3 + shape.points.size() > format::kMaxRequestPoints ||
            indices_.size() + shape.triangles.size() > format::kMaxRequestIndices ||
            placements_.size() + placements.size() > format::kMaxRequestPlacements) {
            return false;
        }
        meshes_.push_back({u32(points_.size() / 3), u32(shape.points.size()), u32(indices_.size()),
                           u32(shape.triangles.size()), u32(placements_.size()),
                           u32(placements.size())});
        for (const Point& p : shape.points) {
            points_.insert(points_.end(), {float(p[0]), float(p[1]), float(p[2])});
        }
        indices_.insert(indices_.end(), shape.triangles.begin(), shape.triangles.end());
        placements_.insert(placements_.end(), placements.begin(), placements.end());
        return true;
    }

    std::vector<u8> write() const {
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

private:
    std::vector<format::MeshRequestMesh> meshes_;
    std::vector<Frame> placements_;
    std::vector<float> points_;
    std::vector<u32> indices_;
};

// Writes one shape's strokes, placed by a frame or in the file's own.
class Emitter {
public:
    Emitter(Marks& out, u32 mark, u32 flags, const Frame* frame, Aabb& bounds, bool& any)
        : out_(out), mark_(mark), flags_(flags), frame_(frame), bounds_(bounds), any_(any) {}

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

std::vector<u32> shownLabel(std::string_view label) {
    std::vector<u32> codes = render::codePoints(label);
    if (codes.size() > kPinLabelLength) {
        codes.resize(kPinLabelLength - 1);
        codes.push_back(0x2026); // …
    }
    return codes;
}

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
                    placements.push_back(kIdentity);
                } else if (listed) {
                    for (const u32 node : frames[nextFrame].resolution.nodes) {
                        if (const std::optional<Frame> frame = nodeFrame(model, node)) {
                            placements.push_back(*frame);
                        }
                    }
                }
                if (shape.kind == Shape::Kind::Mesh) {
                    if (placements.empty() || !request.add(shape, placements)) {
                        continue;
                    }
                    share(placements);
                    opened.resize(boxes.size(), false);
                    out.meshes.push_back({mark, tone, u32(placements.size())});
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
                    Aabb at{};
                    bool drew = false;
                    Emitter e(out, mark, flags, shape.in ? &placements[f] : nullptr, at, drew);
                    emit(shape, e);
                    if (!drew) {
                        continue;
                    }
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
                out.extent_ = out.extent_ ? Aabb{simd_min(out.extent_->min, bounds.min),
                                                 simd_max(out.extent_->max, bounds.max)}
                                          : bounds;
            }
            if (!anchors.empty()) {
                const std::vector<u32> label = shownLabel(item.label);
                for (const Vec3& anchor : anchors) {
                    out.pins.push_back({anchor, label, mark, item.markTone()});
                }
            }
        }
    }
    out.meshRequest = request.write();
    return out;
}

} // namespace geo::annotate
