// The geometry queries (ADR 0023, X10; Docs/api/protocol-2.md, "Scene") over what a scene has
// open: boxes from the points drawn, a body's faces measured, a mesh to colour, the distance
// between two targets, and the surface's normal under a pick. Read from their params, they name
// the bodies they need; each body is decoded where its records are in memory, or from the bytes
// its cache file holds at ranges given here, read by whoever asks. The core answers programs with
// them, reading on the page through the host; gcli answers its command line.

#include "core/scene_queries.h"

#include "annotate/read.h"
#include "base/fmt.h"
#include "base/json.h"
#include "model/measure.h"
#include "model/visibility.h"

#include <algorithm>
#include <cmath>

namespace geo::engine {
namespace {

constexpr int kInvalid = -32602;
constexpr int kOverLimit = -32002;
constexpr int kNoModel = -32004;
constexpr int kNotOffered = -32005;

// Numbers as the records hold them, floats: their last digits in double are only the noise of
// placing them.
void writePoint(std::string& out, Vec3 v) {
    out += fmt("[{}, {}, {}]", float(v.x), float(v.y), float(v.z));
}

std::string base64(std::span<const u8> bytes) {
    static constexpr char kDigits[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (usize i = 0; i < bytes.size(); i += 3) {
        const u32 a = bytes[i];
        const u32 b = i + 1 < bytes.size() ? bytes[i + 1] : 0;
        const u32 c = i + 2 < bytes.size() ? bytes[i + 2] : 0;
        const u32 n = a << 16 | b << 8 | c;
        out += kDigits[(n >> 18) & 63];
        out += kDigits[(n >> 12) & 63];
        out += i + 1 < bytes.size() ? kDigits[(n >> 6) & 63] : '=';
        out += i + 2 < bytes.size() ? kDigits[n & 63] : '=';
    }
    return out;
}

template <typename T>
std::span<const u8> bytesOf(const std::vector<T>& values) {
    return {reinterpret_cast<const u8*>(values.data()), values.size() * sizeof(T)};
}

// A whole number from 0 below `end`, or nothing.
std::optional<u32> index(double value, u64 end) {
    if (!std::isfinite(value) || value < 0.0 || value != std::floor(value) ||
        value >= double(end)) {
        return std::nullopt;
    }
    return u32(value);
}

const char* statusText(annotate::Status status) {
    switch (status) {
    case annotate::Status::Missing:
        return "names nothing in the file";
    case annotate::Status::Ambiguous:
        return "names several things: a bare name must be unique among its siblings";
    case annotate::Status::Unsupported:
        return "names it by ids the file doesn't keep: name it by its names";
    default:
        return "names nothing";
    }
}

// A face as layers name it: by the file's id, where the file keeps them, else its number.
void writeFace(std::string& out, const format::SegmentView& model, const model::BodyMesh& mesh,
               u32 face) {
    const bool ids =
        !model.modelInfo.empty() && (model.modelInfo[0].flags & format::kModelFaceIds) != 0;
    if (ids && face < mesh.faces.size() && mesh.faces[face].sourceId != 0) {
        out += fmt("\"#{}\"", mesh.faces[face].sourceId);
    } else {
        out += fmt("{}", face);
    }
}

} // namespace

std::string queryError(int code, std::string_view message) {
    std::string out = fmt("{{\"error\": {{\"code\": {}, \"message\": ", code);
    json::writeString(out, message);
    out += "}}";
    return out;
}

void SceneQuery::need(u32 inDocument, u32 definition) {
    for (const Body& body : bodies) {
        if (body.document == inDocument && body.definition == definition) {
            return;
        }
    }
    Body& body = bodies.emplace_back();
    body.document = inDocument;
    body.definition = definition;
}

const model::BodyMesh* SceneQuery::meshOf(u32 inDocument, u32 definition) const {
    for (const Body& body : bodies) {
        if (body.document == inDocument && body.definition == definition && body.ready) {
            return &body.mesh;
        }
    }
    return nullptr;
}

bool readQuery(const scene::Scene& scene, std::string_view method, std::string_view params,
               SceneQuery& q, std::string& error) {
    q = {};
    const auto fail = [&](int code, std::string_view message) {
        error = queryError(code, message);
        return false;
    };

    // The params, as an object of the members each method reads.
    json::Reader r(params.empty() ? std::string_view("{}") : params);
    std::optional<double> x, y, node, document;
    std::vector<double> nodes;
    std::string encoding, why;
    bool hasNodes = false;
    std::array<bool, 2> sideGiven{};
    if (!r.beginObject()) {
        return fail(kInvalid, "The params are an object.");
    }
    std::string name;
    while (r.nextMember(name)) {
        double number = 0.0;
        if (name == "x" || name == "y" || name == "node" || name == "document") {
            if (!r.number(number)) {
                return fail(kInvalid, fmt("{} is a number.", name));
            }
            (name == "x" ? x : name == "y" ? y : name == "node" ? node : document) = number;
        } else if (name == "nodes") {
            hasNodes = true;
            if (!r.beginArray()) {
                return fail(kInvalid, "nodes is a list of nodes.");
            }
            while (r.nextItem()) {
                if (!r.number(number) || nodes.size() >= 10000) {
                    return fail(kInvalid, "nodes is a list of up to 10,000 nodes, each a number.");
                }
                nodes.push_back(number);
            }
        } else if (name == "encoding") {
            if (!r.string(encoding) || (encoding != "json" && encoding != "base64")) {
                return fail(kInvalid, "encoding is json or base64.");
            }
            q.base64 = encoding == "base64";
        } else if (name == "a" || name == "b") {
            const usize side = name == "a" ? 0 : 1;
            if (!annotate::target(r, q.sides[side].target, why, &q.sides[side].document)) {
                return fail(kInvalid, fmt("{}: {}.", name, why));
            }
            sideGiven[side] = true;
        } else {
            r.skip();
        }
    }
    if (r.failed()) {
        return fail(kInvalid, "The params are not valid JSON.");
    }
    if (document) {
        const std::optional<u32> d = index(*document, scene.documentCount());
        if (!d) {
            return fail(kInvalid, "document is an open file's place, from 0.");
        }
        q.document = *d;
    }

    if (method == "scene.at") {
        if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y)) {
            return fail(kInvalid, "scene.at is at {x, y}, in points.");
        }
        q.kind = SceneQuery::Kind::At;
        q.x = *x;
        q.y = *y;
        return true;
    }

    if (q.document >= scene.documentCount() || !scene.document(q.document).hasModel()) {
        return fail(kNoModel, "No model is open.");
    }
    const format::SegmentView& model = scene.document(q.document).model();
    const auto nodeOf = [&](double value) { return index(value, model.nodes.size()); };
    const auto triangles = [&](u32 inDocument, u32 occurrence) -> u64 {
        const scene::Document& document = scene.document(inDocument);
        const format::DefinitionRecord* record =
            document.geometry(document.model().occurrences[occurrence].definition);
        return record != nullptr ? record->triangleCount : 0;
    };

    if (method == "scene.box") {
        q.kind = SceneQuery::Kind::Box;
        if (!hasNodes || nodes.empty()) {
            return fail(kInvalid, "scene.box takes nodes: a list of the nodes to measure.");
        }
        u64 total = 0;
        for (const double value : nodes) {
            const std::optional<u32> n = nodeOf(value);
            if (!n) {
                return fail(kInvalid, fmt("{} is not a node of the file.", value));
            }
            const format::NodeRecord& record = model.nodes[*n];
            u64 count = 0;
            bool arrived = true;
            for (u32 o = record.firstOccurrence; o < record.occurrenceEnd; ++o) {
                count += triangles(q.document, o);
                arrived =
                    arrived &&
                    scene.document(q.document).geometry(model.occurrences[o].definition) != nullptr;
            }
            const bool exact = arrived && total + count <= kQueryTriangles;
            q.nodes.push_back(*n);
            q.exact.push_back(exact);
            if (exact) {
                total += count;
                for (u32 o = record.firstOccurrence; o < record.occurrenceEnd; ++o) {
                    q.need(q.document, model.occurrences[o].definition);
                }
            }
        }
    } else if (method == "scene.faces" || method == "scene.mesh") {
        const bool faces = method == "scene.faces";
        q.kind = faces ? SceneQuery::Kind::Faces : SceneQuery::Kind::Mesh;
        const std::optional<u32> n = node ? nodeOf(*node) : std::nullopt;
        if (!n) {
            return fail(kInvalid, fmt("{} takes node: a node of the file.", method));
        }
        const format::NodeRecord& record = model.nodes[*n];
        if (faces && record.occurrenceEnd - record.firstOccurrence != 1) {
            return fail(kInvalid,
                        "scene.faces measures one body: a body's node, or a part's that has "
                        "one body.");
        }
        u64 count = 0;
        for (u32 o = record.firstOccurrence; o < record.occurrenceEnd; ++o) {
            count += triangles(q.document, o);
            q.need(q.document, model.occurrences[o].definition);
        }
        if (count > kQueryTriangles) {
            return fail(kOverLimit,
                        fmt("Its {} triangles are past an answer's 4,000,000: ask for a "
                            "part of it.",
                            count));
        }
        q.nodes = {*n};
    } else if (method == "scene.distance") {
        q.kind = SceneQuery::Kind::Distance;
        if (!sideGiven[0] || !sideGiven[1]) {
            return fail(kInvalid,
                        "scene.distance takes a and b: two targets, as layers name them.");
        }
        u64 count = 0;
        for (usize s = 0; s < 2; ++s) {
            SceneQuery::Side& side = q.sides[s];
            if (side.document >= scene.documentCount() ||
                !scene.document(side.document).hasModel()) {
                return fail(kInvalid,
                            fmt("{}: its document is not an open file.", s == 0 ? "a" : "b"));
            }
            const format::SegmentView& sideModel = scene.document(side.document).model();
            const annotate::Addresses addresses(sideModel);
            annotate::Target whole = side.target;
            whole.faces.clear(); // the faces are found once the bodies' records are read
            const annotate::Resolution found = addresses.resolve(whole);
            if (found.status != annotate::Status::Ok) {
                return fail(kInvalid, fmt("{} {}.", s == 0 ? "a" : "b", statusText(found.status)));
            }
            for (const u32 n : found.nodes) {
                const format::NodeRecord& record = sideModel.nodes[n];
                for (u32 o = record.firstOccurrence; o < record.occurrenceEnd; ++o) {
                    if (std::find(side.occurrences.begin(), side.occurrences.end(), o) ==
                        side.occurrences.end()) {
                        side.occurrences.push_back(o);
                        count += triangles(side.document, o);
                        q.need(side.document, sideModel.occurrences[o].definition);
                    }
                }
            }
        }
        if (count > kQueryTriangles) {
            return fail(kOverLimit, fmt("Their {} triangles are past an answer's 4,000,000: name "
                                        "parts of them, or their faces.",
                                        count));
        }
    } else {
        return fail(-32601, fmt("{} is not a geometry query.", method));
    }
    return true;
}

bool findBody(const scene::Scene& scene, SceneQuery::Body& body,
              std::optional<model::BodyRanges>& ranges, std::string& error) {
    ranges.reset();
    const scene::Document& document = scene.document(body.document);
    body.record = document.geometry(body.definition);
    body.segment = document.geometrySegment(body.definition);
    if (body.record == nullptr || body.segment == nullptr) {
        error = queryError(kNotOffered, "Its geometry hasn't arrived yet: ask again "
                                        "once the file has opened.");
        return false;
    }
    if (const std::optional<model::BodyBytes> held =
            model::bodyInMemory(*body.segment, *body.record)) {
        std::string why;
        if (!model::decode(*held, body.mesh, why)) {
            error = queryError(kNotOffered, why);
            return false;
        }
        body.ready = true;
        return true;
    }
    ranges = model::bodyInFile(*body.segment, *body.record);
    if (!ranges) {
        // A refinement drawn but kept nowhere, as on the page: the finest level the cache
        // file holds.
        for (const std::shared_ptr<scene::Segment>& segment : document.segments()) {
            for (const format::DefinitionRecord& record : segment->view().definitions) {
                if (record.definition != body.definition ||
                    (ranges && record.level <= body.record->level)) {
                    continue;
                }
                if (const auto found = model::bodyInFile(*segment, record)) {
                    ranges = found;
                    body.record = &record;
                    body.segment = segment.get();
                }
            }
        }
    }
    if (!ranges) {
        error = queryError(kNotOffered, "This viewer keeps no copy of its triangles it can read: a "
                                        "page keeps one only where the browser gives it storage.");
        return false;
    }
    return true;
}

bool decodeRead(SceneQuery::Body& body, std::string& error) {
    const std::optional<model::BodyBytes> held = model::bodyFromRead(
        *body.segment, *body.record, body.bytes[0], body.bytes[1], body.bytes[2], body.bytes[3]);
    std::string why = "Its cache file's records were not what its model says.";
    if (!held || !model::decode(*held, body.mesh, why)) {
        error = queryError(kNotOffered, why);
        return false;
    }
    body.bytes = {};
    body.ready = true;
    return true;
}

std::string answerSceneQuery(const scene::Scene& scene, const SceneQuery& q) {
    const auto placed = [&](u32 inDocument, u32 occurrence) {
        const format::OccurrenceRecord& record =
            scene.document(inDocument).model().occurrences[occurrence];
        return model::PlacedBody{q.meshOf(inDocument, record.definition), record.transform};
    };
    std::string out;
    switch (q.kind) {
    case SceneQuery::Kind::Box: {
        const scene::Document& document = scene.document(q.document);
        const format::SegmentView& model = document.model();
        out = "{\"boxes\": [";
        for (usize i = 0; i < q.nodes.size(); ++i) {
            const format::NodeRecord& node = model.nodes[q.nodes[i]];
            std::optional<Aabb> box;
            if (q.exact[i]) {
                std::vector<model::PlacedBody> bodies;
                for (u32 o = node.firstOccurrence; o < node.occurrenceEnd; ++o) {
                    bodies.push_back(placed(q.document, o));
                }
                box = model::pointsBox(bodies);
            } else {
                for (u32 o = node.firstOccurrence; o < node.occurrenceEnd; ++o) {
                    if (const auto part = model::occurrenceBox(document, model.occurrences[o])) {
                        box =
                            box ? Aabb{simd_min(box->min, part->min), simd_max(box->max, part->max)}
                                : *part;
                    }
                }
            }
            out += fmt("{}{{\"document\": {}, \"node\": {}, ", i == 0 ? "" : ", ", q.document,
                       q.nodes[i]);
            if (box) {
                out += "\"min\": ";
                writePoint(out, box->min);
                out += ", \"max\": ";
                writePoint(out, box->max);
            } else {
                out += "\"min\": null, \"max\": null";
            }
            out += fmt(", \"exact\": {}}}", q.exact[i] && box ? "true" : "false");
        }
        out += "]}";
        break;
    }
    case SceneQuery::Kind::Faces: {
        const format::SegmentView& model = scene.document(q.document).model();
        const u32 occurrence = model.nodes[q.nodes[0]].firstOccurrence;
        const model::PlacedBody body = placed(q.document, occurrence);
        // Its faces' surfaces, where the file says: the definitions' kinds, one after another.
        const u32 definition = model.occurrences[occurrence].definition;
        u64 firstKind = 0;
        for (u32 d = 0; d < definition; ++d) {
            firstKind += model.definitionInfos[d].faceCount;
        }
        out = fmt("{{\"document\": {}, \"node\": {}, \"faces\": [", q.document, q.nodes[0]);
        bool first = true;
        for (const model::FaceMeasure& face : model::measureFaces(body)) {
            out += first ? "{\"face\": " : ", {\"face\": ";
            first = false;
            writeFace(out, model, *body.mesh, face.face);
            out += fmt(", \"area\": {}, \"center\": ", float(face.area));
            writePoint(out, face.center);
            if (face.normal) {
                out += ", \"normal\": ";
                writePoint(out, *face.normal);
            }
            if (firstKind + face.face < model.faceKinds.size()) {
                if (const std::string_view kind =
                        format::surfaceKindName(model.faceKinds[usize(firstKind + face.face)]);
                    !kind.empty()) {
                    out += fmt(", \"kind\": \"{}\"", kind);
                }
            }
            out += "}";
        }
        out += "]}";
        break;
    }
    case SceneQuery::Kind::Mesh: {
        const format::SegmentView& model = scene.document(q.document).model();
        const format::NodeRecord& node = model.nodes[q.nodes[0]];
        std::vector<float> positions;
        std::vector<u32> triangles, faces;
        std::string faceIds;
        u32 faceCount = 0;
        for (u32 o = node.firstOccurrence; o < node.occurrenceEnd; ++o) {
            const model::PlacedBody body = placed(q.document, o);
            const u32 base = u32(positions.size() / 3);
            for (const std::array<float, 3>& p : body.mesh->points) {
                const Vec3 at = model::place(body.transform, p);
                positions.insert(positions.end(), {float(at.x), float(at.y), float(at.z)});
            }
            for (const std::array<u32, 3>& t : body.mesh->triangles) {
                triangles.insert(triangles.end(), {base + t[0], base + t[1], base + t[2]});
                faces.push_back(faceCount + body.mesh->pointFaces[t[0]]);
            }
            for (u32 f = 0; f < body.mesh->faceCount; ++f) {
                faceIds += fmt("{}{{\"node\": {}, \"face\": ", faceIds.empty() ? "" : ", ",
                               model.occurrences[o].node);
                writeFace(faceIds, model, *body.mesh, f);
                faceIds += "}";
            }
            faceCount += body.mesh->faceCount;
        }
        out = fmt("{{\"document\": {}, \"node\": {}, ", q.document, q.nodes[0]);
        if (q.base64) {
            out += "\"encoding\": \"base64\", \"positions\": \"" + base64(bytesOf(positions)) +
                   "\", \"triangles\": \"" + base64(bytesOf(triangles)) + "\", \"faces\": \"" +
                   base64(bytesOf(faces)) + "\"";
        } else {
            const auto list = [&out](const auto& values) {
                out += '[';
                for (usize i = 0; i < values.size(); ++i) {
                    out += fmt("{}{}", i == 0 ? "" : ", ", values[i]);
                }
                out += ']';
            };
            out += "\"positions\": ";
            list(positions);
            out += ", \"triangles\": ";
            list(triangles);
            out += ", \"faces\": ";
            list(faces);
        }
        out += ", \"faceIds\": [" + faceIds + "]}";
        break;
    }
    case SceneQuery::Kind::Distance: {
        std::array<model::TriangleSet, 2> sets;
        for (usize s = 0; s < 2; ++s) {
            const SceneQuery::Side& side = q.sides[s];
            const format::SegmentView& model = scene.document(side.document).model();
            std::vector<annotate::FaceRef> faces;
            if (!side.target.faces.empty()) {
                const annotate::Addresses addresses(model);
                const u32 inDocument = side.document;
                const annotate::FaceRecords records = [&](u32 definition) {
                    const model::BodyMesh* mesh = q.meshOf(inDocument, definition);
                    return mesh != nullptr ? std::span<const format::FaceRecord>(mesh->faces)
                                           : std::span<const format::FaceRecord>();
                };
                const annotate::Resolution found = addresses.resolve(side.target, false, records);
                if (found.status != annotate::Status::Ok || found.faces.empty()) {
                    return queryError(kInvalid, fmt("{}'s faces {}.", s == 0 ? "a" : "b",
                                                    found.status == annotate::Status::Ok
                                                        ? "name none of its faces"
                                                        : statusText(found.status)));
                }
                faces = found.faces;
            }
            for (const u32 o : side.occurrences) {
                if (side.target.faces.empty()) {
                    sets[s].add(placed(side.document, o));
                    continue;
                }
                std::vector<u32> on;
                for (const annotate::FaceRef& face : faces) {
                    if (face.occurrence == o) {
                        on.push_back(face.face);
                    }
                }
                if (!on.empty()) {
                    sets[s].add(placed(side.document, o), on);
                }
            }
        }
        const std::optional<model::Nearest> nearest = model::nearest(sets[0], sets[1]);
        if (!nearest) {
            return queryError(kInvalid, "One of them has no triangles to measure.");
        }
        out = fmt("{{\"distance\": {}, \"from\": ", float(nearest->distance));
        writePoint(out, nearest->from);
        out += ", \"to\": ";
        writePoint(out, nearest->to);
        out += "}";
        break;
    }
    case SceneQuery::Kind::At:
        return queryError(kInvalid, "scene.at is answered by a pick first.");
    case SceneQuery::Kind::Normal: {
        const std::optional<Vec3> normal =
            model::normalAt(placed(q.document, q.occurrence), q.face, q.point);
        out = q.pick;
        if (normal && out.size() >= 2 && out.back() == '}') {
            out.pop_back();
            out += ", \"normal\": ";
            writePoint(out, *normal);
            out += "}";
        }
        break;
    }
    }
    if (out.size() > kQueryAnswerBytes) {
        return queryError(kOverLimit, fmt("The answer, {} MB, is past a message's 16 MB: ask for "
                                          "less, or for a mesh with encoding base64.",
                                          (out.size() + (1u << 20) - 1) >> 20));
    }
    return out;
}

bool normalQuery(const scene::Scene& scene, const std::string& pick, SceneQuery& q) {
    json::Value value;
    std::string error;
    if (!json::parse(pick, value, error) || !value["point"].isArray() ||
        !value["face"].isNumber()) {
        return false; // nothing there, or an annotation's: no surface to give a normal of
    }
    const std::optional<u32> document = index(value["document"].asNumber(), scene.documentCount());
    if (!document || !scene.document(*document).hasModel()) {
        return false;
    }
    const format::SegmentView& model = scene.document(*document).model();
    const std::optional<u32> node = index(value["node"].asNumber(), model.nodes.size());
    const std::optional<u32> face = index(value["face"].asNumber(), u64(UINT32_MAX) + 1);
    if (!node || !face || model.nodes[*node].occurrenceEnd <= model.nodes[*node].firstOccurrence) {
        return false;
    }
    q = {};
    q.kind = SceneQuery::Kind::Normal;
    q.document = *document;
    q.occurrence = model.nodes[*node].firstOccurrence;
    q.face = *face;
    const json::Value& point = value["point"];
    q.point = simd_make_double3(point[usize(0)].asNumber(), point[usize(1)].asNumber(),
                                point[usize(2)].asNumber());
    q.pick = pick;
    q.need(*document, model.occurrences[q.occurrence].definition);
    return true;
}

} // namespace geo::engine
