// A body's triangles read back from its cache records, for the geometry queries (ADR 0023, X10).
// The GPU draws from the same records; this decodes them on the CPU, in the body's own space, as
// the shaders do. On the Mac, and in gcli, the records are read where they are mapped. On the page
// the GPU alone holds a body's points and triangles, so they are read again from ranges of its
// cache file (BodyRanges), and let go with the answer they were read for.
#pragma once

#include "base/types.h"
#include "format/blob.h"
#include "scene/segment.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace geo::model {

/// A body's triangles, in its definition's own space. A point shared by two meshlets is there
/// twice, as the GPU draws it.
struct BodyMesh {
    std::vector<std::array<float, 3>> points;
    std::vector<std::array<float, 3>> normals; // unit: the surface's at each point
    std::vector<u32> pointFaces;               // each point's face, from 0 within the definition
    std::vector<std::array<u32, 3>> triangles; // three points, counter-clockwise from outside
    /// Each face's record, where they were read: its id in the file, or a mesh's region.
    std::vector<format::FaceRecord> faces;
    u32 faceCount = 0;
};

/// The records a body is decoded from: its definition's meshlets, and its own ranges of the
/// segment's points, high bits, triangles and faces, each from the definition's first on.
struct BodyBytes {
    const format::DefinitionRecord* record = nullptr;
    std::span<const Meshlet> meshlets;
    std::span<const PackedVertex> vertices;
    std::span<const u32> highBits; // where the definition is wide
    std::span<const u32> triangles;
    std::span<const format::FaceRecord> faces;
};

/// A range of a cache file.
struct FileRange {
    u64 offset = 0;
    u64 length = 0;
};

/// Where a body's points, high bits, triangles and faces are in its cache file. A range of no
/// length is not read.
struct BodyRanges {
    FileRange vertices, highBits, triangles, faces;
};

/// The body's records, where its segment holds them in memory, as on the Mac.
std::optional<BodyBytes> bodyInMemory(const scene::Segment& segment,
                                      const format::DefinitionRecord& record);

/// Where its records are in its cache file, where the segment knows its place there.
std::optional<BodyRanges> bodyInFile(const scene::Segment& segment,
                                     const format::DefinitionRecord& record);

/// Its records from the bytes read at `ranges`, with the segment's meshlets, which memory keeps.
/// The spans point into `read`, which must outlive them.
std::optional<BodyBytes> bodyFromRead(const scene::Segment& segment,
                                      const format::DefinitionRecord& record,
                                      std::span<const u8> vertices, std::span<const u8> highBits,
                                      std::span<const u8> triangles, std::span<const u8> faces);

/// Decodes a body. Returns false, and sets `error`, if its records don't hold together.
bool decode(const BodyBytes& bytes, BodyMesh& mesh, std::string& error);

/// The unit normal an octahedral pair of a packed point encodes.
std::array<float, 3> octahedralNormal(i16 x, i16 y);

} // namespace geo::model
