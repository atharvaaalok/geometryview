#include "model/body_mesh.h"

#include "base/fmt.h"

#include <algorithm>
#include <cmath>

namespace geo::model {
namespace {

template <typename T>
std::span<const T> slice(std::span<const T> all, u64 first, u64 count) {
    if (first > all.size() || count > all.size() - first) {
        return {};
    }
    return all.subspan(usize(first), usize(count));
}

template <typename T>
std::span<const T> as(std::span<const u8> bytes) {
    return {reinterpret_cast<const T*>(bytes.data()), bytes.size() / sizeof(T)};
}

bool wide(const format::DefinitionRecord& record) {
    return (record.flags & kDefinitionWide) != 0;
}

FileRange rangeOf(const scene::Segment& segment, format::SectionKind kind, u64 first, u64 count,
                  u64 size) {
    const format::SegmentView& view = segment.view();
    if (count == 0 || first + count > view.count(kind)) {
        return {};
    }
    return {segment.fileOffset() + view.offset(kind) + first * size, count * size};
}

} // namespace

std::array<float, 3> octahedralNormal(i16 x, i16 y) {
    float u = std::max(float(x) / 32767.0f, -1.0f);
    float v = std::max(float(y) / 32767.0f, -1.0f);
    const float z = 1.0f - std::fabs(u) - std::fabs(v);
    if (z < 0.0f) {
        const float folded = u;
        u = (1.0f - std::fabs(v)) * (folded >= 0.0f ? 1.0f : -1.0f);
        v = (1.0f - std::fabs(folded)) * (v >= 0.0f ? 1.0f : -1.0f);
    }
    const float length = std::sqrt(u * u + v * v + z * z);
    if (length == 0.0f) {
        return {0.0f, 0.0f, 1.0f};
    }
    return {u / length, v / length, z / length};
}

std::optional<BodyBytes> bodyInMemory(const scene::Segment& segment,
                                      const format::DefinitionRecord& record) {
    const format::SegmentView& view = segment.view();
    BodyBytes bytes;
    bytes.record = &record;
    bytes.meshlets = slice(view.meshlets, record.firstMeshlet, record.meshletCount);
    bytes.vertices = slice(view.vertices, record.firstVertex, record.vertexCount);
    bytes.triangles = slice(view.triangles, record.firstTriangle, record.triangleCount);
    bytes.faces = slice(view.faces, record.firstFace, record.faceCount);
    if (wide(record)) {
        bytes.highBits = slice(view.highBits, record.firstHighBits, record.vertexCount);
    }
    const bool held = bytes.meshlets.size() == record.meshletCount &&
                      bytes.vertices.size() == record.vertexCount &&
                      bytes.triangles.size() == record.triangleCount &&
                      bytes.faces.size() == record.faceCount &&
                      (!wide(record) || bytes.highBits.size() == record.vertexCount);
    if (!held) {
        return std::nullopt;
    }
    return bytes;
}

std::optional<BodyRanges> bodyInFile(const scene::Segment& segment,
                                     const format::DefinitionRecord& record) {
    if (segment.fileOffset() == scene::Segment::kUnknownOffset ||
        slice(segment.view().meshlets, record.firstMeshlet, record.meshletCount).size() !=
            record.meshletCount) {
        return std::nullopt;
    }
    using format::SectionKind;
    BodyRanges ranges;
    ranges.vertices = rangeOf(segment, SectionKind::Vertices, record.firstVertex,
                              record.vertexCount, sizeof(PackedVertex));
    ranges.triangles = rangeOf(segment, SectionKind::Triangles, record.firstTriangle,
                               record.triangleCount, sizeof(u32));
    ranges.faces = rangeOf(segment, SectionKind::Faces, record.firstFace, record.faceCount,
                           sizeof(format::FaceRecord));
    if (wide(record)) {
        ranges.highBits = rangeOf(segment, SectionKind::HighBits, record.firstHighBits,
                                  record.vertexCount, sizeof(u32));
        if (ranges.highBits.length == 0) {
            return std::nullopt;
        }
    }
    if ((record.vertexCount > 0 && ranges.vertices.length == 0) ||
        (record.triangleCount > 0 && ranges.triangles.length == 0) ||
        (record.faceCount > 0 && ranges.faces.length == 0)) {
        return std::nullopt;
    }
    return ranges;
}

std::optional<BodyBytes> bodyFromRead(const scene::Segment& segment,
                                      const format::DefinitionRecord& record,
                                      std::span<const u8> vertices, std::span<const u8> highBits,
                                      std::span<const u8> triangles, std::span<const u8> faces) {
    BodyBytes bytes;
    bytes.record = &record;
    bytes.meshlets = slice(segment.view().meshlets, record.firstMeshlet, record.meshletCount);
    bytes.vertices = as<PackedVertex>(vertices);
    bytes.triangles = as<u32>(triangles);
    bytes.faces = as<format::FaceRecord>(faces);
    if (wide(record)) {
        bytes.highBits = as<u32>(highBits);
    }
    if (bytes.meshlets.size() != record.meshletCount ||
        bytes.vertices.size() != record.vertexCount ||
        bytes.triangles.size() != record.triangleCount || bytes.faces.size() != record.faceCount ||
        (wide(record) && bytes.highBits.size() != record.vertexCount)) {
        return std::nullopt;
    }
    return bytes;
}

bool decode(const BodyBytes& bytes, BodyMesh& mesh, std::string& error) {
    const format::DefinitionRecord& d = *bytes.record;
    mesh = {};
    mesh.faceCount = d.faceCount;
    mesh.faces.assign(bytes.faces.begin(), bytes.faces.end());
    mesh.points.reserve(bytes.vertices.size());
    mesh.normals.reserve(bytes.vertices.size());
    mesh.pointFaces.reserve(bytes.vertices.size());
    for (usize v = 0; v < bytes.vertices.size(); ++v) {
        const PackedVertex& packed = bytes.vertices[v];
        std::array<u32, 3> grid = {packed.x, packed.y, packed.z};
        if (!bytes.highBits.empty()) {
            const u32 high = bytes.highBits[v];
            grid[0] |= (high & 0xFF) << 16;
            grid[1] |= ((high >> 8) & 0xFF) << 16;
            grid[2] |= ((high >> 16) & 0xFF) << 16;
        }
        mesh.points.push_back({float(grid[0]) * d.decodeScale[0] + d.boundsMin[0],
                               float(grid[1]) * d.decodeScale[1] + d.boundsMin[1],
                               float(grid[2]) * d.decodeScale[2] + d.boundsMin[2]});
        mesh.normals.push_back(octahedralNormal(packed.octX, packed.octY));
        mesh.pointFaces.push_back(packed.localFace); // the meshlet's base is added below
    }
    std::vector<bool> based(bytes.vertices.size(), false);
    mesh.triangles.reserve(bytes.triangles.size());
    for (usize m = 0; m < bytes.meshlets.size(); ++m) {
        const Meshlet& meshlet = bytes.meshlets[m];
        if (u64(meshlet.vertexOffset) + meshlet.vertexCount > bytes.vertices.size() ||
            u64(meshlet.triangleOffset) + meshlet.triangleCount > bytes.triangles.size()) {
            error = fmt("Meshlet {} of definition {} reaches past its records.", m, d.definition);
            return false;
        }
        for (u32 v = 0; v < meshlet.vertexCount; ++v) {
            const usize at = meshlet.vertexOffset + v;
            if (!based[at]) {
                based[at] = true;
                mesh.pointFaces[at] += meshlet.faceBase;
                if (mesh.pointFaces[at] >= d.faceCount) {
                    error = fmt("A point of definition {} names a face it hasn't.", d.definition);
                    return false;
                }
            }
        }
        for (u32 t = 0; t < meshlet.triangleCount; ++t) {
            const u32 packed = bytes.triangles[meshlet.triangleOffset + t];
            const std::array<u32, 3> local = {packed & 0xFF, (packed >> 8) & 0xFF,
                                              (packed >> 16) & 0xFF};
            if (local[0] >= meshlet.vertexCount || local[1] >= meshlet.vertexCount ||
                local[2] >= meshlet.vertexCount) {
                error = fmt("A triangle of definition {} names a point its meshlet hasn't.",
                            d.definition);
                return false;
            }
            mesh.triangles.push_back({meshlet.vertexOffset + local[0],
                                      meshlet.vertexOffset + local[1],
                                      meshlet.vertexOffset + local[2]});
        }
    }
    return true;
}

} // namespace geo::model
