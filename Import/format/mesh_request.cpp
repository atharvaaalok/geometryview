// Reads a mesh request, as untrusted as any file an importer is given (ADR 0012).
#include "format/mesh_request.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace geo::format {

namespace {

template <typename T>
void readArray(std::span<const u8> file, usize& at, usize count, std::vector<T>& out) {
    out.resize(count);
    std::memcpy(out.data(), file.data() + at, count * sizeof(T));
    at += count * sizeof(T);
}

} // namespace

bool readMeshRequest(std::span<const u8> file, MeshRequest& out, std::string& error) {
    error = "This annotation layer's meshes could not be read.";
    MeshRequestHeader header{};
    if (file.size() < sizeof(header)) {
        return false;
    }
    std::memcpy(&header, file.data(), sizeof(header));
    if (header.magic != kMeshRequestMagic || header.version != kMeshRequestVersion ||
        header.meshCount == 0 || header.meshCount > kMaxRequestMeshes ||
        header.placementCount > kMaxRequestPlacements || header.pointCount > kMaxRequestPoints ||
        header.indexCount > kMaxRequestIndices) {
        return false;
    }
    const u64 size = sizeof(header) + u64(header.meshCount) * sizeof(MeshRequestMesh) +
                     u64(header.placementCount) * sizeof(MeshPlacement) +
                     u64(header.pointCount) * 3 * sizeof(float) +
                     u64(header.indexCount) * sizeof(u32);
    if (file.size() != size) {
        return false;
    }
    usize at = sizeof(header);
    readArray(file, at, header.meshCount, out.meshes);
    readArray(file, at, header.placementCount, out.placements);
    readArray(file, at, usize(header.pointCount) * 3, out.points);
    readArray(file, at, header.indexCount, out.indices);
    const auto finite = [](float v) { return std::isfinite(v); };
    if (!std::all_of(out.points.begin(), out.points.end(), finite) ||
        !std::all_of(out.placements.begin(), out.placements.end(), [&](const MeshPlacement& p) {
            return std::all_of(p.begin(), p.end(), finite);
        })) {
        return false;
    }
    for (const MeshRequestMesh& mesh : out.meshes) {
        if (mesh.pointCount < 3 || u64(mesh.firstPoint) + mesh.pointCount > header.pointCount ||
            mesh.indexCount < 3 || mesh.indexCount % 3 != 0 ||
            u64(mesh.firstIndex) + mesh.indexCount > header.indexCount ||
            mesh.placementCount == 0 ||
            u64(mesh.firstPlacement) + mesh.placementCount > header.placementCount) {
            return false;
        }
        const auto first = out.indices.begin() + mesh.firstIndex;
        if (std::any_of(first, first + mesh.indexCount,
                        [&](u32 index) { return index >= mesh.pointCount; })) {
            return false;
        }
    }
    error.clear();
    return true;
}

} // namespace geo::format
