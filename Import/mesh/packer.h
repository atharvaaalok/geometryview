// Packs an indexed mesh into the compact, GPU-ready records stored in cache files.
#pragma once

#include "base/types.h"
#include "format/blob.h"
#include "format/gpu_records.h"
#include "mesh/indexed_mesh.h"

#include <array>
#include <vector>

namespace geo::import {

struct PackedDefinition {
    std::array<float, 3> boundsMin{};
    std::array<float, 3> boundsMax{};
    std::array<float, 3> decodeScale{}; // grid units to definition space
    std::array<float, 3> boundsScale{}; // 16-bit bounds grid to definition space
    u32 flags = 0;
    u32 faceCount = 0;
    std::vector<PackedVertex> vertices;
    std::vector<u32> highBits; // one per vertex in wide definitions, otherwise empty
    std::vector<u32> triangles;
    std::vector<Meshlet> meshlets;
    std::vector<EdgeSegment> edgeSegments;
    std::vector<EdgeChunk> edgeChunks;
    /// Packed face id to the caller's face id. Packing renumbers faces so that faces close in space
    /// have close ids, which is what lets a meshlet use a 16-bit local face.
    std::vector<u32> originalFace;
    /// Each packed triangle's number in its file (IndexedMesh::numbers), or kNoTriangleSource;
    /// only when asked for.
    std::vector<u32> triangleSources;
    /// Each packed vertex's point, where the mesh has them (IndexedMesh::sources); else empty.
    std::vector<u32> vertexSources;
};

using format::kNoTriangleSource;

/// Packs a mesh. With `numberTriangles`, each packed triangle also says which of the mesh's it is,
/// as its number in the file the mesh was read from.
PackedDefinition packMesh(const IndexedMesh& mesh, bool numberTriangles = false);

/// Decodes a vertex's position back to definition space, for tests and CPU-side consumers.
std::array<float, 3> decodePosition(const PackedDefinition& definition, usize vertex);

} // namespace geo::import
