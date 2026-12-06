#include "cache/blob_writer.h"
#include "format/blob.h"
#include "import.h"
#include "mesh/indexed_mesh.h"

#include <cstdio>
#include <cstring>
#include <doctest/doctest.h>
#include <unistd.h>
#include <vector>

using namespace geo;
using namespace geo::format;

namespace {

constexpr std::string_view kTriangleStl =
    "solid s\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\nendsolid s\n";

struct Sample {
    std::vector<u8> file;

    SegmentEntry entry(usize index) const {
        return reinterpret_cast<const Header*>(file.data())->segments[index];
    }
    std::span<const u8> segment(usize index) const {
        const SegmentEntry e = entry(index);
        return std::span<const u8>(file).subspan(usize(e.offset), usize(e.size));
    }
    u8* mutableSegment(usize index) { return file.data() + entry(index).offset; }

    // The model is written first and geometry after it.
    usize modelIndex() const { return 0; }
    usize geometryIndex() const { return 1; }

    SectionEntry& section(usize segmentIndex, SectionKind kind) {
        auto* header = reinterpret_cast<SegmentHeader*>(mutableSegment(segmentIndex));
        for (u32 i = 0; i < header->sectionCount; ++i) {
            if (header->sections[i].kind == u32(kind)) {
                return header->sections[i];
            }
        }
        FAIL("missing section");
        return header->sections[0];
    }

    template <typename T>
    T& first(usize segmentIndex, SectionKind kind) {
        return *reinterpret_cast<T*>(mutableSegment(segmentIndex) +
                                     section(segmentIndex, kind).offset);
    }

    bool parses(usize index) const {
        SegmentView view;
        std::string error;
        return parseSegment(segment(index), view, error);
    }
};

Sample writeSample() {
    char path[] = "/tmp/geoblobXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::ImportResult result;
    std::string error;
    REQUIRE(
        import::importMesh({reinterpret_cast<const u8*>(kTriangleStl.data()), kTriangleStl.size()},
                           fd, nullptr, result, error));
    const off_t size = lseek(fd, 0, SEEK_END);
    Sample sample;
    sample.file.resize(usize(size));
    REQUIRE(pread(fd, sample.file.data(), sample.file.size(), 0) == size);
    close(fd);
    unlink(path);
    return sample;
}

// A model with every table of the file's own ids (ADR 0020): two usage runs, its definition's
// solid, and a merged solid's face ids.
Sample writeIdsSample() {
    import::ModelData model;
    model.info.flags = kModelSourceIds | kModelFaceIds;
    model.definitions.push_back({{0, 0, 0}, {1, 1, 1}, 2, 0});
    OccurrenceRecord occurrence{};
    occurrence.sourceId = 40;
    model.occurrences.push_back(occurrence);
    NodeRecord root{};
    root.parent = kNoParent;
    root.subtreeEnd = 1;
    root.occurrenceEnd = 1;
    root.sourceId = 9;
    model.nodes.push_back(root);
    model.usages = {{20, 5}, {21, 6}};
    model.definitionSources = {30};
    model.bodyFaces = {{40, 0, 0, 2}};
    model.faceIds = {41, 42};

    char path[] = "/tmp/geoblobXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::BlobStream stream(fd, nullptr);
    REQUIRE(stream.writeModel(model));
    REQUIRE(stream.finish({}));
    Sample sample;
    sample.file.resize(usize(lseek(fd, 0, SEEK_END)));
    REQUIRE(pread(fd, sample.file.data(), sample.file.size(), 0) == ssize_t(sample.file.size()));
    close(fd);
    unlink(path);
    return sample;
}

} // namespace

TEST_CASE("a model keeps the file's own ids") {
    const Sample sample = writeIdsSample();
    SegmentView view;
    std::string error;
    REQUIRE_MESSAGE(parseSegment(sample.segment(0), view, error), error);
    CHECK(view.modelFlags() == (kModelSourceIds | kModelFaceIds));
    CHECK(view.nodes[0].sourceId == 9);
    CHECK(view.occurrences[0].sourceId == 40);
    REQUIRE(view.usages.size() == 2);
    CHECK(view.usages[1].product == 6);
    CHECK(view.definitionSources.size() == 1);
    REQUIRE(view.bodyFaces.size() == 1);
    CHECK(view.faceIds.size() == 2);
}

// A STEP model's faces are its surfaces, so a smooth edge between two is a tangent edge, drawn; a
// mesh's are groups of its triangles, and its smooth edges are not. Caches written before the
// flag say so by their ids, or a Body node.
TEST_CASE("a model says whether its faces are a file's own surfaces") {
    const auto modelWith = [](u32 flags, NodeKind kind) {
        import::ModelData model;
        model.info.flags = flags;
        model.definitions.push_back({{0, 0, 0}, {1, 1, 1}, 1, 0});
        model.occurrences.push_back({});
        NodeRecord root{};
        root.parent = kNoParent;
        root.subtreeEnd = 1;
        root.occurrenceEnd = 1;
        root.kind = u32(kind);
        model.nodes.push_back(root);
        char path[] = "/tmp/geoblobXXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        import::BlobStream stream(fd, nullptr);
        REQUIRE(stream.writeModel(model));
        REQUIRE(stream.finish({}));
        Sample sample;
        sample.file.resize(usize(lseek(fd, 0, SEEK_END)));
        REQUIRE(pread(fd, sample.file.data(), sample.file.size(), 0) ==
                ssize_t(sample.file.size()));
        close(fd);
        unlink(path);
        SegmentView view;
        std::string error;
        REQUIRE_MESSAGE(parseSegment(sample.segment(0), view, error), error);
        return view.facesAreSurfaces();
    };
    CHECK(modelWith(kModelSurfaceFaces, NodeKind::Part));
    CHECK(modelWith(kModelSourceIds, NodeKind::Part)); // a sliced STEP import before the flag
    CHECK(modelWith(0, NodeKind::Body));               // a whole-file STEP import before it
    CHECK_FALSE(modelWith(0, NodeKind::Part));         // a mesh

    const Sample stl = writeSample();
    SegmentView view;
    std::string error;
    REQUIRE_MESSAGE(parseSegment(stl.segment(stl.modelIndex()), view, error), error);
    REQUIRE(view.hasModel());
    CHECK_FALSE(view.facesAreSurfaces());
}

TEST_CASE("tables of ids out of order or out of bounds are rejected") {
    Sample sample = writeIdsSample();
    sample.first<UsageRun>(0, SectionKind::Usages).last = 25; // past the next run's
    CHECK_FALSE(sample.parses(0));

    sample = writeIdsSample();
    sample.first<UsageRun>(0, SectionKind::Usages).last = 21; // the same as the next run's
    CHECK_FALSE(sample.parses(0));

    sample = writeIdsSample();
    sample.first<BodyFaces>(0, SectionKind::BodyFaces).faceCount = 3; // not its definition's
    CHECK_FALSE(sample.parses(0));

    sample = writeIdsSample();
    sample.first<BodyFaces>(0, SectionKind::BodyFaces).firstFaceId = 1; // past the ids
    CHECK_FALSE(sample.parses(0));

    sample = writeIdsSample();
    sample.first<BodyFaces>(0, SectionKind::BodyFaces).definition = 1;
    CHECK_FALSE(sample.parses(0));

    sample = writeIdsSample();
    sample.section(0, SectionKind::DefinitionSources).size = 0; // not one per definition
    sample.section(0, SectionKind::DefinitionSources).kind = u32(SectionKind::DefinitionSources);
    CHECK(sample.parses(0)); // none at all is allowed
    sample = writeIdsSample();
    sample.section(0, SectionKind::DefinitionSources).size = 8;
    CHECK_FALSE(sample.parses(0));
}

TEST_CASE("a written file reads back as a model and geometry") {
    const Sample sample = writeSample();
    std::span<const SegmentEntry> segments;
    std::string error;
    REQUIRE(parseHeader(sample.file, segments, error));
    REQUIRE(segments.size() == 2);

    SegmentView model, geometry;
    REQUIRE(parseSegment(sample.segment(0), model, error));
    REQUIRE(parseSegment(sample.segment(1), geometry, error));
    CHECK(model.hasModel());
    CHECK(model.definitionInfos.size() == 1);
    CHECK(model.occurrences.size() == 1);
    CHECK(model.nodes.size() == 1);
    CHECK_FALSE(geometry.hasModel());
    CHECK(geometry.definitions.size() == 1);
    CHECK(geometry.triangles.size() == 1);
    CHECK(geometry.definitions[0].meshletCount == geometry.meshlets.size());
    CHECK(geometry.faces.size() == geometry.definitions[0].faceCount);
    // A lone triangle is an open surface, bounded by its three sides.
    CHECK(geometry.edgeSegments.size() == 3);
    CHECK(geometry.edgeChunks.size() == 1);
    CHECK(geometry.definitions[0].edgeSegmentCount == 3);
    CHECK(sample.file.size() % kAlignment == 0);
}

TEST_CASE("segments start and end on page boundaries") {
    const Sample sample = writeSample();
    std::span<const SegmentEntry> segments;
    std::string error;
    REQUIRE(parseHeader(sample.file, segments, error));
    for (const SegmentEntry& entry : segments) {
        CHECK(entry.offset % kAlignment == 0);
        CHECK(entry.size % kAlignment == 0);
    }
}

TEST_CASE("a damaged header is rejected") {
    const auto parses = [](const std::vector<u8>& file) {
        std::span<const SegmentEntry> segments;
        std::string error;
        return parseHeader(file, segments, error);
    };
    Sample sample = writeSample();
    sample.file[0] = 'X';
    CHECK_FALSE(parses(sample.file));

    sample = writeSample();
    reinterpret_cast<Header*>(sample.file.data())->version = kVersion + 1;
    CHECK_FALSE(parses(sample.file));

    sample = writeSample();
    sample.file.resize(sample.file.size() - 1);
    CHECK_FALSE(parses(sample.file));

    sample = writeSample();
    reinterpret_cast<Header*>(sample.file.data())->segments[0].size = u64(1) << 62;
    CHECK_FALSE(parses(sample.file));

    CHECK_FALSE(parses({}));
}

TEST_CASE("a damaged segment header is rejected") {
    Sample sample = writeSample();
    sample.mutableSegment(0)[0] = 'X';
    CHECK_FALSE(sample.parses(0));

    sample = writeSample();
    reinterpret_cast<SegmentHeader*>(sample.mutableSegment(0))->size += 1;
    CHECK_FALSE(sample.parses(0));
}

TEST_CASE("a section pointing outside its segment is rejected") {
    Sample sample = writeSample();
    sample.section(1, SectionKind::Vertices).size = u64(1) << 62;
    CHECK_FALSE(sample.parses(1));

    sample = writeSample();
    sample.section(1, SectionKind::Vertices).offset = ~u64(0) - 15;
    CHECK_FALSE(sample.parses(1));

    sample = writeSample();
    sample.section(1, SectionKind::Vertices).offset += 1;
    CHECK_FALSE(sample.parses(1));
}

TEST_CASE("a section with the wrong record size is rejected") {
    Sample sample = writeSample();
    sample.section(1, SectionKind::Meshlets).stride = 16;
    CHECK_FALSE(sample.parses(1));
}

TEST_CASE("a meshlet pointing outside its geometry is rejected") {
    Sample sample = writeSample();
    sample.first<Meshlet>(1, SectionKind::Meshlets).vertexOffset = 0xFFFFFFFF;
    CHECK_FALSE(sample.parses(1));

    sample = writeSample();
    sample.first<Meshlet>(1, SectionKind::Meshlets).triangleOffset = 1000;
    CHECK_FALSE(sample.parses(1));

    sample = writeSample();
    sample.first<Meshlet>(1, SectionKind::Meshlets).vertexCount = 200;
    CHECK_FALSE(sample.parses(1));
}

TEST_CASE("an edge chunk pointing outside its edges is rejected") {
    Sample sample = writeSample();
    sample.first<EdgeChunk>(1, SectionKind::EdgeChunks).firstSegment = 2;
    CHECK_FALSE(sample.parses(1));

    sample = writeSample();
    sample.first<EdgeChunk>(1, SectionKind::EdgeChunks).segmentCount = kEdgeChunkSegments + 1;
    CHECK_FALSE(sample.parses(1));

    sample = writeSample();
    sample.first<DefinitionRecord>(1, SectionKind::Definitions).edgeChunkCount = 2;
    CHECK_FALSE(sample.parses(1));
}

TEST_CASE("a definition pointing outside its geometry is rejected") {
    Sample sample = writeSample();
    sample.first<DefinitionRecord>(1, SectionKind::Definitions).meshletCount = 0xFFFFFFFF;
    CHECK_FALSE(sample.parses(1));

    sample = writeSample();
    sample.first<DefinitionRecord>(1, SectionKind::Definitions).firstVertex = 0xFFFFFFF0;
    CHECK_FALSE(sample.parses(1));

    sample = writeSample();
    sample.first<DefinitionRecord>(1, SectionKind::Definitions).faceCount = 0xFFFFFFFF;
    CHECK_FALSE(sample.parses(1));
}

TEST_CASE("an occurrence of a missing definition is rejected") {
    Sample sample = writeSample();
    sample.first<OccurrenceRecord>(0, SectionKind::Occurrences).definition = 7;
    CHECK_FALSE(sample.parses(0));
}

TEST_CASE("a tree node that leaves the tree is rejected") {
    Sample sample = writeSample();
    sample.first<NodeRecord>(0, SectionKind::Nodes).subtreeEnd = 99;
    CHECK_FALSE(sample.parses(0));

    sample = writeSample();
    sample.first<NodeRecord>(0, SectionKind::Nodes).nameLength = 99;
    CHECK_FALSE(sample.parses(0));
}

// A segment streamed to the GPU keeps only what the CPU reads, each section copied apart.
TEST_CASE("a segment validates with only the CPU's sections in memory") {
    Sample sample = writeSample();
    const std::span<const u8> bytes = sample.segment(sample.geometryIndex());
    SegmentHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));

    // Each section the CPU reads, copied to its own aligned place.
    std::vector<std::vector<u64>> copies;
    const auto apart = [&](bool all) {
        SectionBytes memory{};
        copies.clear();
        copies.reserve(header.sectionCount);
        for (u32 i = 0; i < header.sectionCount; ++i) {
            const SectionEntry& entry = header.sections[i];
            if (!all && !readOnCpu(SectionKind(entry.kind))) {
                continue;
            }
            std::vector<u64>& copy = copies.emplace_back(usize(entry.size + 7) / 8 + 1);
            std::memcpy(copy.data(), bytes.data() + entry.offset, usize(entry.size));
            memory[entry.kind] = reinterpret_cast<const u8*>(copy.data());
        }
        return memory;
    };

    SegmentView full, parts;
    std::string error;
    REQUIRE(parseSegment(bytes, full, error));
    REQUIRE_MESSAGE(parseSegmentParts(header, bytes.size(), apart(false), parts, error), error);
    CHECK(parts.definitions.size() == full.definitions.size());
    CHECK(parts.meshlets.size() == full.meshlets.size());
    CHECK(parts.edgeChunks.size() == full.edgeChunks.size());
    // What only the GPU reads is not in memory, but its place is known.
    CHECK(parts.vertices.empty());
    CHECK(parts.triangles.empty());
    CHECK(parts.count(SectionKind::Triangles) == full.triangles.size());
    CHECK(parts.count(SectionKind::Vertices) == full.vertices.size());
    CHECK(parts.places == full.places);
    CHECK(parts.offset(SectionKind::Vertices) ==
          u64(reinterpret_cast<const u8*>(full.vertices.data()) - bytes.data()));

    // A section the CPU reads must be in memory.
    SectionBytes missing = apart(false);
    missing[usize(SectionKind::Meshlets)] = nullptr;
    CHECK_FALSE(parseSegmentParts(header, bytes.size(), missing, parts, error));

    // Definitions are still checked against the counts of what is held elsewhere.
    sample.first<DefinitionRecord>(sample.geometryIndex(), SectionKind::Definitions)
        .triangleCount += 1;
    std::memcpy(&header, bytes.data(), sizeof(header));
    CHECK_FALSE(parseSegmentParts(header, bytes.size(), apart(false), parts, error));
}
