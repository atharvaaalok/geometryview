// Triangle mode (ADR 0021): hovering over and selecting single triangles of a mesh file. The ids a
// frame draws name faces, so the triangle under the pointer is found by a ray test the renderer
// runs on the GPU with the next frame, through the point the frame drew there, among the
// triangles of the face it drew. The answer comes back as the frame's ids do, a frame or two
// later; meanwhile the GPU draws it as hovered from what it wrote itself.
#include "core/core.h"

#include <cmath>

namespace geo::engine {

namespace {

// A ray test's answer is about this point only while it still lies on the triangle: within this
// share of its distance from the eye, for depth's precision.
constexpr double kStillUnderSlack = 1e-4;

} // namespace

bool Core::hasMeshes() const {
    for (u32 d = 0; d < scene_.documentCount(); ++d) {
        const scene::Document& document = scene_.document(d);
        if (document.hasModel() && !document.annotation() && !document.surfaceFaces()) {
            return true;
        }
    }
    return false;
}

// What an id names, if it is a face of a mesh file whose geometry has arrived.
std::optional<scene::PickTarget> Core::meshTarget(u32 id) const {
    if (id == 0 || id >= kMarkIdBase) {
        return std::nullopt;
    }
    const std::optional<scene::PickTarget> pick = scene_.resolve(id);
    if (!pick || pick->document >= scene_.documentCount()) {
        return std::nullopt;
    }
    const scene::Document& document = scene_.document(pick->document);
    if (document.annotation() || document.surfaceFaces()) {
        return std::nullopt;
    }
    const format::OccurrenceRecord& occurrence = document.model().occurrences[pick->occurrence];
    if (document.geometry(occurrence.definition) == nullptr) {
        return std::nullopt;
    }
    return pick;
}

Vec3 Core::rayDirection(Vec3 point) const {
    if (camera_.perspective) {
        const Vec3 toward = point - camera_.position;
        const double length = simd_length(toward);
        if (length > 0.0) {
            return toward / length;
        }
    }
    return camera_.forward();
}

// A point of a definition where an occurrence places it.
Vec3 Core::placed(u32 document, u32 occurrence, simd_float3 p) const {
    const std::array<float, 12>& m =
        scene_.document(document).model().occurrences[occurrence].transform;
    return simd_make_double3(double(m[0]) * p.x + double(m[3]) * p.y + double(m[6]) * p.z + m[9],
                             double(m[1]) * p.x + double(m[4]) * p.y + double(m[7]) * p.z + m[10],
                             double(m[2]) * p.x + double(m[5]) * p.y + double(m[8]) * p.z + m[11]);
}

std::array<Vec3, 3> Core::placedCorners(const model::PickedTriangle& t) const {
    std::array<Vec3, 3> out;
    for (usize k = 0; k < 3; ++k) {
        out[k] = placed(t.ref.document, t.ref.occurrence, t.corners[k]);
    }
    return out;
}

// Whether the pointer's point still lies on a triangle found before, so asking again would find
// it again: the ray through the point meets it there, on the same face.
bool Core::stillUnder(const model::PickedTriangle& triangle, const nav::SurfaceHit& hit) const {
    const std::optional<scene::PickTarget> pick = scene_.resolve(hit.id);
    if (!pick || pick->document != triangle.ref.document ||
        pick->occurrence != triangle.ref.occurrence || pick->face != triangle.face) {
        return false;
    }
    const std::optional<double> t =
        model::lineMeets(placedCorners(triangle), hit.point, rayDirection(hit.point));
    return t && std::abs(*t) <= kStillUnderSlack * std::max(hit.viewDepth, 1e-9);
}

// Asks the renderer which triangle of the face drawn at a pixel lies under it.
void Core::askTriangle(const nav::SurfaceHit& hit, const scene::PickTarget& pick, bool click,
                       bool extend) {
    const scene::Document& document = scene_.document(pick.document);
    const format::OccurrenceRecord& occurrence = document.model().occurrences[pick.occurrence];
    const format::DefinitionRecord* geometry = document.geometry(occurrence.definition);
    if (geometry == nullptr) {
        return;
    }
    // Into the definition's space, by the inverse of the occurrence's placement, in double.
    const std::array<float, 12>& m = occurrence.transform;
    const simd_double3x3 linear =
        simd_matrix(simd_make_double3(m[0], m[1], m[2]), simd_make_double3(m[3], m[4], m[5]),
                    simd_make_double3(m[6], m[7], m[8]));
    const double determinant =
        simd_dot(linear.columns[0], simd_cross(linear.columns[1], linear.columns[2]));
    if (std::abs(determinant) < 1e-30) {
        return;
    }
    const simd_double3x3 inverse = simd_inverse(linear);
    const Vec3 origin = simd_mul(inverse, hit.point - simd_make_double3(m[9], m[10], m[11]));
    Vec3 direction = simd_mul(inverse, rayDirection(hit.point));
    const double length = simd_length(direction);
    if (length <= 0.0) {
        return;
    }
    direction /= length;

    u32 definitionBase = 0;
    for (u32 d = 0; d < pick.document; ++d) {
        if (scene_.document(d).hasModel()) {
            definitionBase += u32(scene_.document(d).model().definitionInfos.size());
        }
    }
    TriangleQuery query{};
    query.origin = simd_make_float4(float(origin.x), float(origin.y), float(origin.z), 0.0f);
    query.direction =
        simd_make_float4(float(direction.x), float(direction.y), float(direction.z), 0.0f);
    query.face = pick.face;
    query.occurrence = pick.globalOccurrence;
    query.definition = definitionBase + occurrence.definition;
    query.meshletCount = geometry->meshletCount;
    query.serial = ++triangleSerial_;
    renderer_.queryTriangle(query);
    triangleAsk_ =
        TriangleAsk{query.serial, pick, click, extend, hit.point, rayDirection(hit.point)};
    requestFrame();
}

// While hovering in triangle mode: asks for the triangle under the pointer unless the one found
// before is still there.
void Core::hoverTriangle(const std::optional<nav::SurfaceHit>& hit) {
    const std::optional<scene::PickTarget> pick = hit ? meshTarget(hit->id) : std::nullopt;
    if (!pick) {
        if (triangleAsk_ && !triangleAsk_->click) {
            triangleAsk_.reset();
        }
        if (triangleHover_ || hoveredTriangle_) {
            triangleHover_ = false;
            hoveredTriangle_.reset();
            trianglesChanged();
        }
        return;
    }
    if (!triangleHover_) {
        triangleHover_ = true;
        syncTriangles();
    }
    if (hoveredTriangle_ && stillUnder(*hoveredTriangle_, *hit)) {
        return;
    }
    if (triangleAsk_ && triangleAsk_->click) {
        return; // a click waits for its answer, which is also the hover's
    }
    // Asked already, for this point seen this way: wait for the answer.
    if (triangleAsk_ &&
        simd_length(triangleAsk_->point - hit->point) <=
            kStillUnderSlack * std::max(hit->viewDepth, 1e-9) &&
        simd_dot(triangleAsk_->direction, rayDirection(hit->point)) > 1.0 - 1e-12) {
        return;
    }
    askTriangle(*hit, *pick, false, false);
}

void Core::clickTriangle(double x, double y, bool extend) {
    const std::optional<nav::SurfaceHit> hit = pickAt(x, y);
    const std::optional<scene::PickTarget> pick = hit ? meshTarget(hit->id) : std::nullopt;
    if (!pick) {
        if (!extend && triangles_.clear()) {
            trianglesChanged();
        }
        return;
    }
    if (hoveredTriangle_ && stillUnder(*hoveredTriangle_, *hit)) {
        if (triangles_.click(*hoveredTriangle_, extend)) {
            trianglesChanged();
        }
        return;
    }
    askTriangle(*hit, *pick, true, extend);
}

// Reads the newest answer, once the renderer has it.
void Core::takeTriangleAnswer() {
    if (!triangleAsk_) {
        return;
    }
    const std::optional<TriangleAnswer> answer = renderer_.triangleAnswer();
    if (!answer || answer->serial != triangleAsk_->serial) {
        needsFrame_ = true; // the answer comes with a frame drawn after the ask
        return;
    }
    const TriangleAsk ask = *triangleAsk_;
    triangleAsk_.reset();
    std::optional<model::PickedTriangle> found;
    if (answer->found != 0 && answer->mark.occurrence == ask.pick.globalOccurrence) {
        const TriangleMark& mark = answer->mark;
        found = model::PickedTriangle{{ask.pick.document, ask.pick.occurrence, answer->winner},
                                      ask.pick.globalOccurrence,
                                      ask.pick.face,
                                      {mark.a.xyz, mark.b.xyz, mark.c.xyz}};
    }
    if (triangleHover_) {
        const bool changed = found.has_value() != hoveredTriangle_.has_value() ||
                             (found && found->ref != hoveredTriangle_->ref);
        hoveredTriangle_ = found;
        if (changed) {
            trianglesChanged();
        }
    }
    if (ask.click) {
        const bool changed =
            found ? triangles_.click(*found, ask.extend) : (!ask.extend && triangles_.clear());
        if (changed) {
            trianglesChanged();
        }
    }
}

// Hands the renderer what to draw: the selected triangles, and the hovered one while the pointer
// is over a mesh.
void Core::syncTriangles() {
    const bool hover = triangleMode() && triangleHover_;
    if (triangles_.version() == syncedTriangles_ && hover == syncedTriangleHover_) {
        return;
    }
    syncedTriangles_ = triangles_.version();
    syncedTriangleHover_ = hover;
    const std::vector<TriangleMark> marks = triangles_.marks();
    renderer_.syncTriangleMarks(marks, hover);
    requestFrame();
}

// After the selected or hovered triangles change: draw, tell the app, publish the details.
void Core::trianglesChanged() {
    syncTriangles();
    std::vector<GeoTriangleInfo> selected;
    selected.reserve(triangles_.size());
    for (const model::PickedTriangle& t : triangles_.all()) {
        selected.push_back(triangleInfo(t));
    }
    std::optional<GeoTriangleInfo> hovered;
    if (hoveredTriangle_) {
        hovered = triangleInfo(*hoveredTriangle_);
    }
    host_.publishTriangles(std::move(selected), hovered);
    publishedStateVersion_ = ~u64(0);
    publishState();
    emit(GeoEventTrianglesChanged, "", 0, GEO_NO_NODE, u32(triangles_.size()),
         hoveredTriangle_ ? 1 : 0);
}

// Leaving triangle mode, or closing the files it selects in: nothing selected or hovered.
void Core::leaveTriangles() {
    triangleAsk_.reset();
    const bool had = !triangles_.empty() || hoveredTriangle_ || triangleHover_;
    triangles_.clear();
    hoveredTriangle_.reset();
    triangleHover_ = false;
    if (had) {
        trianglesChanged();
    }
}

GeoTriangleInfo Core::triangleInfo(const model::PickedTriangle& t) const {
    GeoTriangleInfo info{};
    info.document = t.ref.document;
    const std::optional<std::pair<model::NodeRef, u32>> part =
        interaction_.partAt(scene_.idRange(t.ref.document, t.ref.occurrence).first);
    info.node = GEO_NO_NODE;
    if (const std::optional<model::NodeRef> body = interaction_.bodyOf(t.globalOccurrence)) {
        info.node = body->node;
    } else if (part) {
        info.node = part->first.node;
    }
    info.number = GEO_NO_TRIANGLE;
    info.exact = false;
    const std::array<Vec3, 3> corners = placedCorners(t);
    for (usize k = 0; k < 3; ++k) {
        info.corners[k][0] = corners[k].x;
        info.corners[k][1] = corners[k].y;
        info.corners[k][2] = corners[k].z;
    }
    const Vec3 normal = simd_cross(corners[1] - corners[0], corners[2] - corners[0]);
    const double twice = simd_length(normal);
    info.area = 0.5 * twice;
    if (twice > 0.0) {
        info.normal[0] = normal.x / twice;
        info.normal[1] = normal.y / twice;
        info.normal[2] = normal.z / twice;
    }
    return info;
}

std::optional<Aabb> Core::triangleBounds() const {
    std::optional<Aabb> box;
    for (const model::PickedTriangle& t : triangles_.all()) {
        for (const Vec3& p : placedCorners(t)) {
            if (!box) {
                box = Aabb{p, p};
            } else {
                box->min = simd_min(box->min, p);
                box->max = simd_max(box->max, p);
            }
        }
    }
    return box;
}

} // namespace geo::engine
