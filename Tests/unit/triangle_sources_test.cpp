// A mesh file's triangles keep their numbers in the file through import (ADR 0021): past triangles
// the reader drops, welding drops and the packer reorders, into the cache, where the numbers are
// read on demand and never placed on the GPU.
#include "format/blob.h"
#include "import.h"
#include "mesh/indexed_mesh.h"
#include "mesh/packer.h"
#include "scene/segment.h"
#include "stl/stl_reader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <doctest/doctest.h>
#include <limits>
#include <map>
#include <unistd.h>
#include <vector>

using namespace geo;
using namespace geo::import;

namespace {

// A binary STL: a facet with a NaN, one that collapses to a line, a wavy sheet of `squares` by
// `squares`, and a copy of the sheet's sixth triangle.
struct NumberedFile {
    std::vector<std::array<float, 9>> facets;
    std::vector<u8> bytes;

    explicit NumberedFile(int squares) {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        facets.push_back({0, 0, 0, 1, 0, 0, nan, 1, 0});
        facets.push_back({0, 0, 0, 1, 1, 1, 0, 0, 0});
        const auto at = [](int x, int y) {
            return std::array<float, 3>{float(x), float(y),
                                        0.2f * std::sin(0.6f * float(x) + 0.35f * float(y))};
        };
        for (int y = 0; y < squares; ++y) {
            for (int x = 0; x < squares; ++x) {
                const auto a = at(x, y), b = at(x + 1, y), c = at(x + 1, y + 1), d = at(x, y + 1);
                facets.push_back({a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2]});
                facets.push_back({a[0], a[1], a[2], c[0], c[1], c[2], d[0], d[1], d[2]});
            }
        }
        facets.push_back(facets[2 + 5]);
        const u32 count = u32(facets.size());
        bytes.assign(84 + facets.size() * 50, 0);
        std::memcpy(bytes.data() + 80, &count, 4);
        for (usize f = 0; f < facets.size(); ++f) {
            std::memcpy(bytes.data() + 84 + f * 50 + 12, facets[f].data(), 36);
        }
    }
};

// Whether a packed triangle's corners, as decoded, are the facet's, in any order, within `slack`.
bool sameTriangle(const std::array<std::array<float, 3>, 3>& drawn,
                  const std::array<float, 9>& file, float slack) {
    for (int k = 0; k < 3; ++k) {
        bool found = false;
        for (const std::array<float, 3>& corner : drawn) {
            found = found || (std::fabs(corner[0] - file[k * 3]) <= slack &&
                              std::fabs(corner[1] - file[k * 3 + 1]) <= slack &&
                              std::fabs(corner[2] - file[k * 3 + 2]) <= slack);
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("each packed triangle knows its number in the file, past every triangle dropped") {
    const NumberedFile file(40);
    TriangleSoup soup;
    std::string error;
    REQUIRE(readStl(file.bytes, soup, error));
    const PackedDefinition packed = packMesh(buildIndexedMesh(std::move(soup)), true);
    REQUIRE(packed.triangleSources.size() == packed.triangles.size());

    // Facets 0 and 1 are dropped, by the reader and by welding; every other one is drawn once,
    // the repeated one included, each under its own number.
    std::map<u32, int> drawn;
    const float slack =
        2.0f * std::max({packed.decodeScale[0], packed.decodeScale[1], packed.decodeScale[2]});
    int matching = 0;
    for (const Meshlet& meshlet : packed.meshlets) {
        for (u32 t = 0; t < meshlet.triangleCount; ++t) {
            const u32 index = meshlet.triangleOffset + t;
            const u32 packedCorners = packed.triangles[index];
            std::array<std::array<float, 3>, 3> corners{};
            for (int k = 0; k < 3; ++k) {
                const u32 local = (packedCorners >> (8 * k)) & 0xFF;
                corners[k] = decodePosition(packed, meshlet.vertexOffset + local);
            }
            const u32 number = packed.triangleSources[index];
            REQUIRE(number < file.facets.size());
            ++drawn[number];
            matching += sameTriangle(corners, file.facets[number], slack) ? 1 : 0;
        }
    }
    CHECK(matching == int(packed.triangles.size()));
    CHECK(drawn.size() == file.facets.size() - 2);
    CHECK(drawn.count(0) == 0);
    CHECK(drawn.count(1) == 0);
    CHECK(std::all_of(drawn.begin(), drawn.end(), [](const auto& n) { return n.second == 1; }));
}

TEST_CASE("a mesh file's cache holds its triangles' numbers, and a renderer is given none") {
    const NumberedFile file(40);  // 3,204 facets: numbers for under a page share the GPU's bytes
    const NumberedFile large(80); // 12,804: over a page, on pages of their own
    for (const NumberedFile* source : {&file, &large}) {
        char path[] = "/tmp/geosourcesXXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        ImportResult result;
        std::string error;
        REQUIRE_MESSAGE(importMesh(source->bytes, fd, nullptr, result, error), error);
        std::vector<std::shared_ptr<scene::Segment>> mapped;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, mapped, error), error);
        std::vector<u8> bytes(usize(lseek(fd, 0, SEEK_END)));
        REQUIRE(pread(fd, bytes.data(), bytes.size(), 0) == ssize_t(bytes.size()));
        close(fd);
        unlink(path);

        const bool paged = source == &large;
        CAPTURE(paged);
        usize numbered = 0;
        for (const std::shared_ptr<scene::Segment>& segment : mapped) {
            const format::SegmentView& view = segment->view();
            CHECK(view.triangleSources.size() == view.triangles.size());
            numbered += view.triangleSources.size();
            if (view.triangles.empty()) {
                CHECK(segment->gpuSize() == segment->size());
                continue;
            }
            const u64 offset = view.offset(format::SectionKind::TriangleSources);
            CHECK(segment->gpuSize() == (paged ? offset : segment->size()));
            CHECK((offset % format::kAlignment == 0) == paged);
        }
        CHECK(numbered == result.triangles);

        // Streamed to a renderer, the numbers are neither placed nor held: they are read from
        // the file when wanted, where the segment says they are.
        struct Sink : scene::SegmentSink {
            struct Placed : scene::Placement {
                u64 size = 0, written = 0;
            };
            std::vector<std::shared_ptr<Placed>> placed;
            std::shared_ptr<scene::Placement> place(u64 size) override {
                placed.push_back(std::make_shared<Placed>());
                placed.back()->size = size;
                return placed.back();
            }
            void write(scene::Placement& placement, u64 offset,
                       std::span<const u8> bytes) override {
                auto& p = static_cast<Placed&>(placement);
                REQUIRE(offset == p.written);
                REQUIRE(offset + bytes.size() <= p.size);
                p.written += bytes.size();
            }
        } sink;
        std::vector<std::shared_ptr<scene::Segment>> streamed;
        scene::CacheStream reader(&sink, [&](std::shared_ptr<scene::Segment> segment) {
            streamed.push_back(std::move(segment));
        });
        for (usize at = 0; at < bytes.size(); at += 5000) {
            REQUIRE_MESSAGE(
                reader.append(
                    std::span(bytes).subspan(at, std::min<usize>(5000, bytes.size() - at)), error),
                error);
        }
        REQUIRE_MESSAGE(reader.finish(error), error);
        REQUIRE(streamed.size() == mapped.size());
        for (usize s = 0; s < streamed.size(); ++s) {
            CHECK(sink.placed[s]->size == mapped[s]->gpuSize());
            CHECK(sink.placed[s]->written == mapped[s]->gpuSize());
            CHECK(streamed[s]->view().triangleSources.empty());
            CHECK(streamed[s]->view().places == mapped[s]->view().places);
            CHECK(streamed[s]->gpuSize() == mapped[s]->gpuSize());
            // Where the page reads a triangle's number: the segment's place in the file, and the
            // section's in the segment.
            const format::SegmentView& view = streamed[s]->view();
            CHECK(streamed[s]->fileOffset() == mapped[s]->fileOffset());
            REQUIRE(view.count(format::SectionKind::TriangleSources) ==
                    mapped[s]->view().triangleSources.size());
            const u64 at =
                streamed[s]->fileOffset() + view.offset(format::SectionKind::TriangleSources);
            for (usize t = 0; t < mapped[s]->view().triangleSources.size(); ++t) {
                u32 number = 0;
                std::memcpy(&number, bytes.data() + at + t * 4, 4);
                REQUIRE(number == mapped[s]->view().triangleSources[t]);
            }
        }
    }
}
