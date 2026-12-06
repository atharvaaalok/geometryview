// The meshes an annotation layer draws (ADR 0020, decision 6), as the viewer hands them to an
// importer to pack: a header, then the meshes, their placements, their points and their triangles,
// each array in that order, straight after the one before. Everything is little-endian.
//
// The importer packs each mesh as one definition, as it would an STL file's triangles, under a part
// of its own placed at each of its placements, in order, into a cache file of their own: so the
// viewer knows the occurrence that each mesh's every placement became. The file comes from the
// viewer, but an importer reads it as untrusted, as it does any file (ADR 0012).
#pragma once

#include "base/types.h"

#include <array>
#include <span>
#include <string>
#include <vector>

namespace geo::format {

inline constexpr std::array<char, 8> kMeshRequestMagic = {'G', 'E', 'O', 'M', 'E', 'S', 'H', '\0'};
inline constexpr u32 kMeshRequestVersion = 1;
/// How a request is packed, apart from the format: a cached pack of an older revision is packed
/// again. 1: packed vertices know their points (SectionKind::VertexSources).
inline constexpr u32 kMeshPackRevision = 1;

struct MeshRequestHeader {
    std::array<char, 8> magic;
    u32 version;
    u32 meshCount;
    u32 placementCount; // every mesh's together
    u32 pointCount;     // every mesh's together
    u32 indexCount;     // every mesh's together: three a triangle
    u32 reserved;
};
static_assert(sizeof(MeshRequestHeader) == 32);

struct MeshRequestMesh {
    u32 firstPoint, pointCount;
    u32 firstIndex, indexCount; // each index counts from the mesh's first point
    u32 firstPlacement, placementCount;
};
static_assert(sizeof(MeshRequestMesh) == 24);

/// A placement: three columns of a 3x4 matrix, then the translation, as OccurrenceRecord keeps it.
using MeshPlacement = std::array<float, 12>;

/// At most this many of each, so a request is bounded whatever it says. The viewer packs the
/// meshes of every layer shown into one request, and leaves out those past these; one layer has at
/// most a million shape vertices, and a mesh at most two million triangles
/// (Docs/api/annotations-1.md).
inline constexpr u32 kMaxRequestMeshes = 200'000;
inline constexpr u32 kMaxRequestPoints = 2'000'000;
inline constexpr u32 kMaxRequestIndices = 12'000'000;
inline constexpr u32 kMaxRequestPlacements = 2'000'000;

/// A request read whole and checked.
struct MeshRequest {
    std::vector<MeshRequestMesh> meshes;
    std::vector<MeshPlacement> placements;
    std::vector<float> points; // three a point
    std::vector<u32> indices;
};

/// Reads `file` into `out` if it is a request whose every count is within its limit, every range
/// inside its array, every index inside its mesh and every number finite; otherwise false, with a
/// message.
bool readMeshRequest(std::span<const u8> file, MeshRequest& out, std::string& error);

} // namespace geo::format
