// A row of three bolts on a plate, in memory, for the kit's tests (marks_test.cpp, kit_test.cpp).
#pragma once

#include "base/json.h"
#include "cache/blob_writer.h"
#include "import.h"
#include "kit/layer_set.h"
#include "scene/segment.h"

#include <doctest/doctest.h>
#include <fcntl.h>
#include <unistd.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace geo::test {

using namespace geo::annotate;
using namespace geo::kit;

// A row of three bolts, one part (product #5) placed at x 0, 20 and 40, on a plate (product #6),
// written as an importer writes a STEP file's tree and opened as a viewer opens it: in memory, so
// these run in WebAssembly too.
struct Row {
    static constexpr int bolt = 5;
    scene::Scene scene;
    std::vector<OpenFile> files{{{"row.step", std::nullopt, std::nullopt}, true}};
    LayerSet layers;

    Row() {
        import::ModelData data;
        data.info.flags = format::kModelSourceIds;
        data.definitions.push_back({{0, 0, 0}, {4, 4, 12}, 6, 0});
        data.definitions.push_back({{0, 0, 0}, {50, 10, 2}, 6, 0});
        data.definitionSources = {30, 31};
        const auto node = [&](u32 parent, u32 end, u32 first, u32 last, std::string_view name,
                              format::NodeKind kind, u32 id) {
            format::NodeRecord row{};
            row.parent = parent;
            row.subtreeEnd = end;
            row.firstOccurrence = first;
            row.occurrenceEnd = last;
            row.nameOffset = u32(data.strings.size());
            row.nameLength = u32(name.size());
            row.kind = u32(kind);
            row.sourceId = id;
            data.strings += name;
            data.nodes.push_back(row);
        };
        node(format::kNoParent, 5, 0, 4, "row", format::NodeKind::Assembly, 1);
        for (u32 b = 0; b < 3; ++b) {
            node(0, b + 2, b, b + 1, "bolt", format::NodeKind::Part, 11 + b);
        }
        node(0, 5, 3, 4, "plate", format::NodeKind::Part, 14);
        const auto place = [&](u32 definition, u32 n, float x, float y, float z, u32 solid) {
            format::OccurrenceRecord occurrence{};
            occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, x, y, z};
            occurrence.definition = definition;
            occurrence.node = n;
            occurrence.sourceId = solid;
            data.occurrences.push_back(occurrence);
        };
        for (u32 b = 0; b < 3; ++b) {
            place(0, 1 + b, 20.0f * float(b), 0, 0, 30);
        }
        place(1, 4, -3, -3, -2, 31);
        data.usages = {{13, 5}, {14, 6}};
        char path[] = "/tmp/geomarksXXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        {
            import::BlobStream stream(fd, nullptr);
            REQUIRE(stream.writeModel(data));
            REQUIRE(stream.finish({}));
        }
        close(fd);
        const int in = open(path, O_RDONLY);
        REQUIRE(in >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        const bool opened = scene::openCacheFile(in, segments, error);
        close(in);
        unlink(path);
        REQUIRE_MESSAGE(opened, error);
        scene::Document& document = scene.document(scene.addDocument());
        for (std::shared_ptr<scene::Segment>& segment : segments) {
            REQUIRE_MESSAGE(document.add(std::move(segment), error), error);
        }
    }

    json::Value set(std::string_view text) {
        const std::optional<LayerSet::Reported> reported = layers.set(text, files, scene);
        REQUIRE(reported.has_value());
        json::Value report;
        std::string error;
        REQUIRE_MESSAGE(json::parse(reported->json, report, error), error);
        return report;
    }
};

} // namespace geo::test
