// Fuzzes the geometry queries (ADR 0023, "Built (X10)"; core/scene_queries.h). Their params come
// from programs GeometryView does not run: any bytes must be refused with an error, or answered,
// within the answer's limit, as JSON that reads. The first byte picks the method; the rest is its
// params, asked of a model of two boxes, one placed beside the other.
#include "base/json.h"
#include "core/scene_queries.h"
#include "import.h"
#include "scene/scene.h"
#include "scene/segment.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

using namespace geo;

namespace {

// A unit box as an STL file: twelve triangles, two to a side.
std::string boxStl(float x) {
    const std::array<std::array<float, 3>, 8> corner{
        {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}};
    const std::array<std::array<int, 3>, 12> triangles{{{0, 2, 1},
                                                        {0, 3, 2},
                                                        {4, 5, 6},
                                                        {4, 6, 7},
                                                        {0, 1, 5},
                                                        {0, 5, 4},
                                                        {1, 2, 6},
                                                        {1, 6, 5},
                                                        {2, 3, 7},
                                                        {2, 7, 6},
                                                        {3, 0, 4},
                                                        {3, 4, 7}}};
    std::string text = "solid box\n";
    for (const auto& triangle : triangles) {
        for (const int k : triangle) {
            text += "vertex " + std::to_string(corner[k][0] + x) + " " +
                    std::to_string(corner[k][1]) + " " + std::to_string(corner[k][2]) + "\n";
        }
    }
    return text + "endsolid box\n";
}

// Each box imported as the viewer imports an STL file, a document of the scene.
const scene::Scene& boxes() {
    static const scene::Scene* made = [] {
        auto* scene = new scene::Scene;
        for (const float x : {0.0f, 3.0f}) {
            const std::string stl = boxStl(x);
            char path[] = "/tmp/geofuzzqueriesXXXXXX";
            const int fd = mkstemp(path);
            import::ImportResult result;
            std::vector<std::shared_ptr<scene::Segment>> segments;
            std::string error;
            if (fd < 0 ||
                !import::importMesh({reinterpret_cast<const u8*>(stl.data()), stl.size()}, fd,
                                    nullptr, result, error) ||
                !scene::openCacheFile(fd, segments, error)) {
                std::fprintf(stderr, "the boxes didn't import: %s\n", error.c_str());
                std::abort();
            }
            close(fd);
            unlink(path);
            scene::Document& document = scene->document(scene->addDocument());
            for (const std::shared_ptr<scene::Segment>& segment : segments) {
                if (!document.add(segment, error)) {
                    std::abort();
                }
            }
        }
        return scene;
    }();
    return *made;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) {
        return 0;
    }
    static constexpr std::array<std::string_view, 6> kMethods{
        "scene.box", "scene.faces", "scene.mesh", "scene.distance", "scene.at", "scene.nothing"};
    const std::string_view method = kMethods[data[0] % kMethods.size()];
    const std::string_view params(reinterpret_cast<const char*>(data) + 1, size - 1);
    const scene::Scene& scene = boxes();

    std::string answer;
    engine::SceneQuery query;
    std::string error;
    if (!engine::readQuery(scene, method, params, query, error)) {
        answer = error;
    } else if (query.kind == engine::SceneQuery::Kind::At) {
        // Picked in a view; what's under the point comes back as a pick's JSON, and the normal is
        // added to it. Here the params stand in for that pick.
        engine::SceneQuery normal;
        if (!engine::normalQuery(scene, std::string(params), normal)) {
            return 0;
        }
        query = std::move(normal);
    }
    if (answer.empty()) {
        for (engine::SceneQuery::Body& body : query.bodies) {
            std::optional<model::BodyRanges> ranges;
            if (!engine::findBody(scene, body, ranges, answer)) {
                break;
            }
            if (!body.ready) {
                std::fprintf(stderr, "a body in memory isn't ready\n");
                __builtin_trap();
            }
        }
    }
    if (answer.empty()) {
        answer = engine::answerSceneQuery(scene, query);
    }
    // Answered or refused, it reads as JSON, and is no larger than a message may be.
    json::Value value;
    std::string why;
    if (answer.size() > engine::kQueryAnswerBytes + 256 || !json::parse(answer, value, why)) {
        std::fprintf(stderr, "%zu bytes that don't read: %s\n", answer.size(), why.c_str());
        __builtin_trap();
    }
    return 0;
}
