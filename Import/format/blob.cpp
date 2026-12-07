#include "format/blob.h"

#include "base/fmt.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace geo::format {
namespace {

template <typename T>
bool readSection(const SegmentHeader& header, u64 segmentSize, const SectionBytes& bytes,
                 SectionKind kind, std::span<const T>& out, SegmentView& view, std::string& error) {
    out = {};
    for (u32 i = 0; i < header.sectionCount; ++i) {
        const SectionEntry& section = header.sections[i];
        if (section.kind != u32(kind)) {
            continue;
        }
        // Written so that no sum can overflow, because these values are untrusted.
        if (section.stride != sizeof(T) || section.offset % alignof(T) != 0 ||
            section.offset > segmentSize || section.size > segmentSize - section.offset ||
            section.size % sizeof(T) != 0) {
            error = fmt("Section {} has an invalid layout.", u32(kind));
            return false;
        }
        const u64 count = section.size / sizeof(T);
        view.places[usize(kind)] = {section.offset, count};
        const u8* memory = bytes[usize(kind)];
        if (memory == nullptr) {
            if (readOnCpu(kind) && count != 0) {
                error = fmt("Section {} is not in memory.", u32(kind));
                return false;
            }
            return true;
        }
        if (reinterpret_cast<uintptr_t>(memory) % alignof(T) != 0) {
            error = fmt("Section {} is misaligned in memory.", u32(kind));
            return false;
        }
        // The count fits in usize, the section having been checked against the segment's size.
        out = {reinterpret_cast<const T*>(memory), usize(count)};
        return true;
    }
    return true; // a missing section is simply empty
}

// The tables of the file's own ids. Lookups search them, so they must be in order.
bool validateSources(const SegmentView& view, std::string& error) {
    const bool sourcesOutsideModel =
        !view.hasModel() && (!view.usages.empty() || !view.definitionSources.empty() ||
                             !view.bodyFaces.empty() || !view.faceIds.empty());
    if (sourcesOutsideModel || (!view.definitionSources.empty() &&
                                view.definitionSources.size() != view.definitionInfos.size())) {
        error = "A model's ids do not match it.";
        return false;
    }
    for (usize r = 0; r < view.usages.size(); ++r) {
        if (r > 0 && view.usages[r - 1].last >= view.usages[r].last) {
            error = "A model's usages are out of order.";
            return false;
        }
    }
    for (usize b = 0; b < view.bodyFaces.size(); ++b) {
        const BodyFaces& body = view.bodyFaces[b];
        if (body.definition >= view.definitionInfos.size() ||
            body.faceCount != view.definitionInfos[body.definition].faceCount ||
            body.firstFaceId > view.faceIds.size() ||
            body.faceCount > view.faceIds.size() - body.firstFaceId) {
            error = "A body's face ids are invalid.";
            return false;
        }
        if (b > 0) {
            const BodyFaces& previous = view.bodyFaces[b - 1];
            if (previous.solid > body.solid ||
                (previous.solid == body.solid && previous.definition >= body.definition)) {
                error = "A model's body faces are out of order.";
                return false;
            }
        }
    }
    return true;
}

bool validateModel(const SegmentView& view, std::string& error) {
    if (view.modelInfo.size() > 1) {
        error = "A segment has two models.";
        return false;
    }
    for (const OccurrenceRecord& o : view.occurrences) {
        if (o.definition >= view.definitionInfos.size() || o.node >= view.nodes.size()) {
            error = "An occurrence points to something that does not exist.";
            return false;
        }
    }
    const usize nodeCount = view.nodes.size();
    const usize occurrenceCount = view.occurrences.size();
    for (usize n = 0; n < nodeCount; ++n) {
        const NodeRecord& node = view.nodes[n];
        if ((node.parent != kNoParent && node.parent >= n) || node.subtreeEnd <= n ||
            node.subtreeEnd > nodeCount || node.firstOccurrence > node.occurrenceEnd ||
            node.occurrenceEnd > occurrenceCount || node.nameOffset > view.strings.size() ||
            node.nameLength > view.strings.size() - node.nameOffset) {
            error = "A tree node is invalid.";
            return false;
        }
    }
    if (!view.faceKinds.empty()) {
        u64 faces = 0;
        for (const DefinitionInfo& info : view.definitionInfos) {
            faces += info.faceCount;
        }
        if (faces != view.faceKinds.size()) {
            error = "A model's surface kinds do not match its faces.";
            return false;
        }
    }
    return validateSources(view, error);
}

// Sections held only on the GPU are checked by their counts.
bool validateDefinition(const SegmentView& view, const DefinitionRecord& d, std::string& error) {
    const u64 vertices = view.count(SectionKind::Vertices);
    const u64 triangles = view.count(SectionKind::Triangles);
    const u64 faces = view.count(SectionKind::Faces);
    const u64 edgeSegments = view.count(SectionKind::EdgeSegments);
    const u64 highBits = view.count(SectionKind::HighBits);
    if (d.firstMeshlet > view.meshlets.size() ||
        d.meshletCount > view.meshlets.size() - d.firstMeshlet || d.firstVertex > vertices ||
        d.vertexCount > vertices - d.firstVertex || d.firstTriangle > triangles ||
        d.triangleCount > triangles - d.firstTriangle) {
        error = "A definition points outside its geometry.";
        return false;
    }
    if (d.firstFace > faces || d.faceCount > faces - d.firstFace) {
        error = "A definition points outside its face table.";
        return false;
    }
    if (d.firstEdgeChunk > view.edgeChunks.size() ||
        d.edgeChunkCount > view.edgeChunks.size() - d.firstEdgeChunk ||
        d.firstEdgeSegment > edgeSegments ||
        d.edgeSegmentCount > edgeSegments - d.firstEdgeSegment) {
        error = "A definition points outside its edges.";
        return false;
    }
    if ((d.flags & kDefinitionWide) != 0 &&
        (d.firstHighBits > highBits || d.vertexCount > highBits - d.firstHighBits)) {
        error = "A wide definition has no high bits.";
        return false;
    }
    for (u32 i = 0; i < d.meshletCount; ++i) {
        const Meshlet& m = view.meshlets[d.firstMeshlet + i];
        if (m.vertexCount > kMeshletMaxVertices || m.triangleCount > kMeshletMaxTriangles ||
            m.vertexOffset > d.vertexCount || m.vertexCount > d.vertexCount - m.vertexOffset ||
            m.triangleOffset > d.triangleCount ||
            m.triangleCount > d.triangleCount - m.triangleOffset ||
            (m.vertexCount == 0 && m.triangleCount != 0)) {
            error = "A meshlet points outside its geometry.";
            return false;
        }
    }
    // Segments' vertices and faces are clamped by the shaders instead, because checking them here
    // would read every page of edges.
    for (u32 i = 0; i < d.edgeChunkCount; ++i) {
        const EdgeChunk& c = view.edgeChunks[d.firstEdgeChunk + i];
        if (c.segmentCount > kEdgeChunkSegments || c.firstSegment > d.edgeSegmentCount ||
            c.segmentCount > d.edgeSegmentCount - c.firstSegment) {
            error = "An edge chunk points outside its edges.";
            return false;
        }
    }
    return true;
}

} // namespace

std::string_view surfaceKindName(u8 kind) {
    static constexpr std::string_view kNames[] = {"",        "plane",  "cylinder",   "cone",
                                                  "sphere",  "torus",  "revolution", "extrusion",
                                                  "bspline", "offset", "other"};
    return kind < std::size(kNames) ? kNames[kind] : std::string_view();
}

bool SegmentView::facesAreSurfaces() const {
    if ((modelFlags() & (kModelSurfaceFaces | kModelSourceIds)) != 0) {
        return true;
    }
    return hasModel() && std::any_of(nodes.begin(), nodes.end(), [](const NodeRecord& node) {
               return node.kind == u32(NodeKind::Body);
           });
}

bool parseHeaderPrefix(std::span<const u8> prefix, std::span<const SegmentEntry>& segments,
                       u64& fileSize, std::string& error) {
    if (prefix.size() < kAlignment) {
        error = "The cache file is too short.";
        return false;
    }
    Header header;
    std::memcpy(&header, prefix.data(), sizeof(header));
    if (header.magic != kMagic) {
        error = "This is not a GeometryView cache file.";
        return false;
    }
    if (header.version != kVersion) {
        error = fmt("Unsupported cache version {}.", header.version);
        return false;
    }
    if (header.segmentCount > kMaxSegments || header.fileSize < kAlignment) {
        error = "The cache file is not valid.";
        return false;
    }
    const auto* base = reinterpret_cast<const Header*>(prefix.data());
    segments = {base->segments.data(), header.segmentCount};
    for (const SegmentEntry& entry : segments) {
        if (entry.offset % kAlignment != 0 || entry.size % kAlignment != 0 || entry.size == 0 ||
            entry.offset > header.fileSize || entry.size > header.fileSize - entry.offset) {
            error = "A segment lies outside the cache file.";
            return false;
        }
    }
    fileSize = header.fileSize;
    return true;
}

bool parseHeader(std::span<const u8> file, std::span<const SegmentEntry>& segments,
                 std::string& error) {
    u64 fileSize = 0;
    if (!parseHeaderPrefix(file, segments, fileSize, error)) {
        return false;
    }
    if (fileSize != file.size()) {
        error = "The cache file is incomplete.";
        return false;
    }
    return true;
}

bool readOnCpu(SectionKind kind) {
    switch (kind) {
    case SectionKind::Vertices:
    case SectionKind::HighBits:
    case SectionKind::Triangles:
    case SectionKind::Faces:
    case SectionKind::EdgeSegments:
    case SectionKind::TriangleSources:
        return false;
    default:
        return true;
    }
}

// The CPU's own sections, the triangles' and the vertices' sources, trail a segment; the GPU's
// bytes end where the first of them begins, if that is on a page of its own.
u64 gpuBytes(const SegmentHeader& header, u64 size) {
    const u32 sections = std::min<u32>(header.sectionCount, u32(kMaxSections));
    const auto trailing = [](const SectionEntry& s) {
        return s.kind == u32(SectionKind::TriangleSources) ||
               s.kind == u32(SectionKind::VertexSources);
    };
    u64 start = size;
    bool any = false;
    for (u32 i = 0; i < sections; ++i) {
        if (trailing(header.sections[i])) {
            start = std::min(start, header.sections[i].offset);
            any = true;
        }
    }
    if (!any || start % kAlignment != 0 || start > size) {
        return size;
    }
    for (u32 i = 0; i < sections; ++i) {
        const SectionEntry& other = header.sections[i];
        if (!trailing(other) && (other.offset > start || other.size > start - other.offset)) {
            return size;
        }
    }
    return start;
}

bool parseSegmentParts(const SegmentHeader& header, u64 size, const SectionBytes& bytes,
                       SegmentView& view, std::string& error) {
    if (header.magic != kSegmentMagic || header.version != kVersion || header.size != size ||
        header.sectionCount > kMaxSections) {
        error = "A cache segment is damaged.";
        return false;
    }
    view = {};
    const auto read = [&](SectionKind kind, auto& span) {
        return readSection(header, size, bytes, kind, span, view, error);
    };
    const bool sections =
        read(SectionKind::ModelInfo, view.modelInfo) &&
        read(SectionKind::DefinitionInfos, view.definitionInfos) &&
        read(SectionKind::Occurrences, view.occurrences) && read(SectionKind::Nodes, view.nodes) &&
        read(SectionKind::Strings, view.strings) &&
        read(SectionKind::Definitions, view.definitions) &&
        read(SectionKind::Meshlets, view.meshlets) && read(SectionKind::Vertices, view.vertices) &&
        read(SectionKind::HighBits, view.highBits) &&
        read(SectionKind::Triangles, view.triangles) && read(SectionKind::Faces, view.faces) &&
        read(SectionKind::EdgeSegments, view.edgeSegments) &&
        read(SectionKind::EdgeChunks, view.edgeChunks) && read(SectionKind::Usages, view.usages) &&
        read(SectionKind::DefinitionSources, view.definitionSources) &&
        read(SectionKind::BodyFaces, view.bodyFaces) && read(SectionKind::FaceIds, view.faceIds) &&
        read(SectionKind::TriangleSources, view.triangleSources) &&
        read(SectionKind::VertexSources, view.vertexSources) &&
        read(SectionKind::FaceKinds, view.faceKinds);
    if (!sections || !validateModel(view, error)) {
        return false;
    }
    const u64 sources = view.count(SectionKind::TriangleSources);
    if (sources != 0 && sources != view.count(SectionKind::Triangles)) {
        error = "A segment's triangle numbers do not match its triangles.";
        return false;
    }
    const u64 points = view.count(SectionKind::VertexSources);
    if (points != 0 && points != view.count(SectionKind::Vertices)) {
        error = "A segment's vertices' points do not match its vertices.";
        return false;
    }
    view.gpuSize = gpuBytes(header, size);
    return std::all_of(
        view.definitions.begin(), view.definitions.end(),
        [&](const DefinitionRecord& d) { return validateDefinition(view, d, error); });
}

bool parseSegment(std::span<const u8> bytes, SegmentView& view, std::string& error) {
    if (bytes.size() < sizeof(SegmentHeader)) {
        error = "A cache segment is too short.";
        return false;
    }
    SegmentHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.size != bytes.size() || header.sectionCount > kMaxSections) {
        error = "A cache segment is damaged.";
        return false;
    }
    // Every section is in the segment itself, at its own offset.
    SectionBytes memory{};
    for (u32 i = 0; i < header.sectionCount; ++i) {
        const SectionEntry& section = header.sections[i];
        // The first section of a kind is the one read, as readSection reads it.
        if (section.kind < kSectionKinds && section.offset <= bytes.size() &&
            memory[section.kind] == nullptr) {
            memory[section.kind] = bytes.data() + usize(section.offset);
        }
    }
    return parseSegmentParts(header, bytes.size(), memory, view, error);
}

} // namespace geo::format
