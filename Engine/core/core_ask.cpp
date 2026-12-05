// What the core tells programs that drive the viewer (Docs/api/protocol-1.md): answers to their
// questions, reports they asked for, and the camera they move. None of it runs per frame unless a
// report is asked for.

#include "base/fmt.h"
#include "base/json.h"
#include "core/core.h"
#include "shaders/shared/gpu_types.h"

#include <algorithm>
#include <cmath>

namespace geo::engine {
namespace {

constexpr double kFitMargin = 1.12; // as the core frames everything else
constexpr double kDegrees = 180.0 / M_PI;

void writeVector(std::string& out, const Vec3& v) {
    out += fmt("[{}, {}, {}]", v.x, v.y, v.z);
}

bool finite(const double* v, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        if (!std::isfinite(v[i])) {
            return false;
        }
    }
    return true;
}

Vec3 vectorOf(const double v[3]) {
    return simd_make_double3(v[0], v[1], v[2]);
}

bool finite(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

} // namespace

std::string Core::cameraJson() const {
    const nav::Camera& c = camera_;
    const double points = double(pixelsPerPoint_);
    std::string out = "{\"eye\": ";
    writeVector(out, c.position);
    out += ", \"target\": ";
    writeVector(out, c.target());
    out += ", \"up\": ";
    writeVector(out, c.up());
    out +=
        c.perspective ? ", \"projection\": \"perspective\"" : ", \"projection\": \"orthographic\"";
    out += fmt(", \"height\": {}, \"fov\": {}", 2.0 * c.halfHeightAt(c.focusDistance),
               c.fovY * kDegrees);
    out += fmt(", \"viewport\": {{\"width\": {}, \"height\": {}}}", viewport_.width / points,
               viewport_.height / points);
    out += fmt(", \"clear\": {{\"left\": {}, \"top\": {}, \"right\": {}, \"bottom\": {}}}}}",
               insets_.left / points, insets_.top / points, insets_.right / points,
               insets_.bottom / points);
    return out;
}

// An annotation item, by its place among the marks' items.
std::string Core::itemJson(u32 mark) const {
    if (mark >= marks_.items.size()) {
        return "{}";
    }
    const annotate::MarkItem& m = marks_.items[mark];
    const std::vector<annotate::LayerSet::Shown>& shown = layers_.layers();
    if (m.layer >= shown.size() || m.item >= shown[m.layer].layer.items.size()) {
        return "{}";
    }
    std::string out = "{\"layer\": ";
    json::writeString(out, shown[m.layer].layer.id);
    out += ", \"item\": ";
    json::writeString(out, shown[m.layer].layer.items[m.item].id);
    out += "}";
    return out;
}

// Nothing until the renderer can read the frame `since` at the point (Backend::canRead).
std::optional<std::string> Core::pickJson(double x, double y, u64 since) {
    if (x < 0.0 || y < 0.0 || x >= viewport_.width || y >= viewport_.height) {
        return std::string("{}");
    }
    // Reading first moves a renderer's probe there, so the next frames are read where it waits.
    const std::optional<render::PixelHit> pixel =
        renderer_.readPixel(int(x), int(y), depthDecoder_);
    if (!renderer_.canRead(int(x), int(y), since)) {
        return std::nullopt;
    }
    if (cubeFaceAt(x, y) != 0) {
        return std::string("{}");
    }
    if (const annotate::LabelHit* hit = labels_.hitAt(float(x), float(y))) {
        return itemJson(hit->mark);
    }
    if (!pixel) {
        return std::string("{}"); // nothing drawn there
    }
    if (const u32 mark = markAt(x, y); mark != 0) {
        return itemJson(mark - 1);
    }
    const std::optional<nav::SurfaceHit> hit = pickAt(x, y);
    const std::optional<scene::PickTarget> target =
        hit ? scene_.resolve(hit->id) : std::optional<scene::PickTarget>();
    const std::optional<std::pair<model::NodeRef, u32>> part =
        hit ? interaction_.partAt(hit->id) : std::nullopt;
    const std::optional<model::NodeRef> body =
        target ? interaction_.bodyOf(target->globalOccurrence) : std::nullopt;
    if (!part || !body) {
        return std::string("{}");
    }
    std::string out = fmt(
        "{{\"document\": {}, \"node\": {}, \"part\": {}, \"face\": {}, \"point\": ", body->document,
        body->node, part->first.node, part->second);
    writeVector(out, hit->point);
    out += "}";
    return out;
}

std::string Core::selectionJson(u32 max) const {
    std::vector<model::Target> selected;
    const u32 count = interaction_.selected(selected, max);
    std::string out = fmt("{{\"count\": {}, \"selected\": [", count);
    bool first = true;
    for (const model::Target& target : selected) {
        const std::optional<model::NodeRef> body = interaction_.bodyOf(target.occurrence);
        if (!body) {
            continue;
        }
        out += first ? "" : ", ";
        first = false;
        out += fmt("{{\"document\": {}, \"node\": {}", body->document, body->node);
        if (target.face != model::Target::kWholeOccurrence) {
            out += fmt(", \"face\": {}", target.face);
        }
        out += "}";
    }
    out += "]}";
    return out;
}

std::string Core::filesJson() const {
    std::string out = "{\"files\": [";
    bool first = true;
    for (const OpenDocument& document : documents_) {
        if (!document.opened) {
            continue;
        }
        out += first ? "{\"name\": " : ", {\"name\": ";
        first = false;
        const usize slash = document.path.find_last_of('/');
        json::writeString(out, slash == std::string::npos ? document.path
                                                          : document.path.substr(slash + 1));
        out += ", \"path\": ";
        json::writeString(out, document.path);
        if (document.sourceBytes) {
            out += fmt(", \"bytes\": {}", *document.sourceBytes);
        }
        if (document.sourceHash) {
            out += ", \"hash\": \"";
            for (const u8 byte : *document.sourceHash) {
                out += fmt("{:02x}", byte);
            }
            out += "\"";
        }
        out += "}";
    }
    out += "]}";
    return out;
}

void Core::ask(u32 ask, GeoQuestion question, double x, double y) {
    std::string answer;
    switch (question) {
    case GeoAskCamera:
        answer = cameraJson();
        break;
    case GeoAskPick:
        // A pick asked while a frame is owed, as after the camera is set, answers from that frame.
        heldPicks_.push_back({ask, x * pixelsPerPoint_, y * pixelsPerPoint_,
                              needsFrame_ || flight_.active() || seeThrough_ != seeThroughTarget_
                                  ? frames_ + 1
                                  : frames_});
        answerPicks();
        if (!heldPicks_.empty()) {
            requestFrame(); // a frame reads the ids where the pick is
        }
        return;
    case GeoAskSelection:
        answer = selectionJson(x > 0.0 && x < 1e6 ? u32(x) : 1000u);
        break;
    case GeoAskFiles:
        answer = filesJson();
        break;
    case GeoAskScene: {
        const std::optional<Aabb> bounds = sceneBounds();
        const Vec3 low = bounds ? bounds->min : Vec3{};
        const Vec3 high = bounds ? bounds->max : Vec3{};
        answer =
            fmt(R"({{"faces": {}, "triangles": {}, "min": [{}, {}, {}], "max": [{}, {}, {}]}})",
                sceneFaces(), sceneTriangles(), low.x, low.y, low.z, high.x, high.y, high.z);
        break;
    }
    default:
        answer = "{}";
        break;
    }
    emit(GeoEventAnswer, answer.c_str(), 0, GEO_NO_NODE, ask, u32(question));
}

void Core::answerPicks() {
    while (!heldPicks_.empty()) {
        const HeldPick pick = heldPicks_.front();
        const std::optional<std::string> answer = pickJson(pick.x, pick.y, pick.since);
        if (!answer) {
            return;
        }
        heldPicks_.erase(heldPicks_.begin());
        emit(GeoEventAnswer, answer->c_str(), 0, GEO_NO_NODE, pick.ask, u32(GeoAskPick));
    }
}

std::optional<std::pair<double, double>> Core::pendingPick() const {
    if (heldPicks_.empty()) {
        return std::nullopt;
    }
    return std::pair(heldPicks_.front().x, heldPicks_.front().y);
}

void Core::setReports(u32 reports) {
    if ((reports & GeoReportCamera) != 0 && (reports_ & GeoReportCamera) == 0) {
        reportedCamera_.clear(); // the first frame after reports the camera as it is
    }
    reports_ = reports;
}

// The camera as it is drawn, if it moved since it was last reported.
void Core::reportCamera() {
    if ((reports_ & GeoReportCamera) == 0) {
        return;
    }
    std::string camera = cameraJson();
    if (camera != reportedCamera_) {
        reportedCamera_ = std::move(camera);
        emit(GeoEventCameraMoved, reportedCamera_.c_str());
    }
}

void Core::setCamera(const GeoCamera& given, bool fly) {
    if (!finite(given.eye, 3) || !finite(given.target, 3) || !finite(given.up, 3) ||
        !std::isfinite(given.height) || !std::isfinite(given.fov_degrees)) {
        return;
    }
    const u32 fields = given.fields;
    nav::Camera target = flight_.active() ? flight_.destination() : camera_;
    const double halfHeight = target.halfHeightAt(target.focusDistance);
    const Vec3 eye = (fields & GeoCameraEye) != 0 ? vectorOf(given.eye) : target.position;
    const Vec3 at = (fields & GeoCameraTarget) != 0 ? vectorOf(given.target) : target.target();
    const Vec3 up = (fields & GeoCameraUp) != 0 ? vectorOf(given.up) : target.up();
    if (simd_length(at - eye) < 1e-9 || simd_length(up) < 1e-12) {
        return;
    }
    if ((fields & GeoCameraProjection) != 0) {
        target.perspective = given.perspective != 0;
    }
    if ((fields & GeoCameraFov) != 0) {
        target.fovY = std::clamp(given.fov_degrees, 1.0, 120.0) / kDegrees;
    }
    target.lookAt(eye, at, up);
    // The view's height at the target: as given, else as it was, so a change of projection alone
    // shows the target as large as before.
    const double half =
        (fields & GeoCameraHeight) != 0 && given.height > 0.0 ? given.height * 0.5 : halfHeight;
    target.orthoHalfHeight = half;
    if (target.perspective && (fields & GeoCameraEye) == 0) {
        const double distance = half / std::tan(target.fovY * 0.5);
        target.position = at + target.back() * distance;
        target.focusDistance = distance;
    }
    userMovedCamera_ = true;
    if (fly) {
        flyTo(target);
        return;
    }
    flight_.cancel();
    camera_ = target;
    orbit_.navigated();
    navigated();
    requestFrame();
}

void Core::frameBox(const Aabb& box, const std::optional<Vec3>& from, bool fly) {
    if (!finite(box.min) || !finite(box.max) || box.min.x > box.max.x || box.min.y > box.max.y ||
        box.min.z > box.max.z) {
        return;
    }
    nav::Camera target = flight_.active() ? flight_.destination() : camera_;
    if (from && simd_length(*from) > 1e-12 && std::isfinite(simd_length(*from))) {
        const Vec3 center = box.center();
        target.lookAt(center + simd_normalize(*from), center, simd_make_double3(0.0, 0.0, 1.0));
    }
    nav::fit(target, box, viewport_, kFitMargin, insets_);
    userMovedCamera_ = true;
    if (fly) {
        flyTo(target);
        return;
    }
    flight_.cancel();
    camera_ = target;
    orbit_.navigated();
    navigated();
    requestFrame();
}

} // namespace geo::engine
