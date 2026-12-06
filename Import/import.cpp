#include "import.h"

#include "base/time.h"
#include "cache/blob_writer.h"
#include "format/mesh_request.h"
#include "mesh/indexed_mesh.h"
#include "mesh/packer.h"
#include "stl/stl_reader.h"

#define XXH_INLINE_ALL
#include "base/xxhash.h"

#include <algorithm>
#include <cstring>

namespace geo::import {

std::array<u8, 16> hashContents(std::span<const u8> file) {
    const XXH128_hash_t hash = XXH3_128bits(file.data(), file.size());
    std::array<u8, 16> bytes{};
    std::memcpy(bytes.data(), &hash, sizeof(hash));
    return bytes;
}

struct ContentHash::State {
    XXH3_state_t xxh;
};

ContentHash::ContentHash() : state_(std::make_unique<State>()) {
    XXH3_128bits_reset(&state_->xxh);
}

ContentHash::~ContentHash() = default;

void ContentHash::update(std::span<const u8> bytes) {
    XXH3_128bits_update(&state_->xxh, bytes.data(), bytes.size());
}

std::array<u8, 16> ContentHash::digest() const {
    const XXH128_hash_t hash = XXH3_128bits_digest(&state_->xxh);
    std::array<u8, 16> bytes{};
    std::memcpy(bytes.data(), &hash, sizeof(hash));
    return bytes;
}

namespace {

// A mesh file holds one nameless part, with no structure.
ModelData singlePartModel(const PackedDefinition& packed) {
    ModelData model; // a mesh has no tolerances, so its info stays zero and it is never refined
    format::DefinitionInfo info{};
    info.boundsMin = packed.boundsMin;
    info.boundsMax = packed.boundsMax;
    info.faceCount = packed.faceCount;
    info.flags = packed.flags;
    model.definitions.push_back(info);

    format::OccurrenceRecord occurrence{};
    occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    model.occurrences.push_back(occurrence);

    format::NodeRecord node{};
    node.parent = format::kNoParent;
    node.subtreeEnd = 1;
    node.occurrenceEnd = 1;
    node.kind = u32(format::NodeKind::Part);
    model.nodes.push_back(node);
    return model;
}

// Packs each mesh of a request as an STL file's triangles are, as a part of its own placed at each
// of its placements, in order.
bool importMeshRequest(std::span<const u8> file, int outputFd, SegmentListener* listener,
                       ImportResult& result, std::string& error) {
    const double start = nowSeconds();
    format::MeshRequest request;
    if (!format::readMeshRequest(file, request, error)) {
        return false;
    }
    result.times.parse = nowSeconds() - start;

    ModelData model;
    BlobStream stream(outputFd, listener);
    for (u32 m = 0; m < request.meshes.size(); ++m) {
        const format::MeshRequestMesh& mesh = request.meshes[m];
        TriangleSoup soup;
        soup.corners.reserve(usize(mesh.indexCount) * 3);
        soup.cornerSources.reserve(mesh.indexCount);
        for (u32 k = 0; k < mesh.indexCount; ++k) {
            const u32 index = request.indices[mesh.firstIndex + k];
            const float* point = &request.points[(usize(mesh.firstPoint) + index) * 3];
            soup.corners.insert(soup.corners.end(), point, point + 3);
            soup.cornerSources.push_back(index); // so values given for its points can colour it
        }
        PackedDefinition packed = packMesh(buildIndexedMesh(std::move(soup)));
        result.triangles += packed.triangles.size();
        result.faces += packed.faceCount;
        result.meshlets += packed.meshlets.size();

        format::DefinitionInfo info{};
        info.boundsMin = packed.boundsMin;
        info.boundsMax = packed.boundsMax;
        info.faceCount = packed.faceCount;
        info.flags = packed.flags;
        model.definitions.push_back(info);
        format::NodeRecord node{};
        node.parent = format::kNoParent;
        node.subtreeEnd = m + 1;
        node.firstOccurrence = u32(model.occurrences.size());
        for (u32 p = 0; p < mesh.placementCount; ++p) {
            format::OccurrenceRecord occurrence{};
            occurrence.transform = request.placements[mesh.firstPlacement + p];
            occurrence.definition = m;
            occurrence.node = m;
            model.occurrences.push_back(occurrence);
        }
        node.occurrenceEnd = u32(model.occurrences.size());
        node.kind = u32(format::NodeKind::Part);
        model.nodes.push_back(node);

        std::vector<format::FaceRecord> faces(packed.originalFace.size());
        std::transform(packed.originalFace.begin(), packed.originalFace.end(), faces.begin(),
                       [](u32 original) { return format::FaceRecord{original, 0}; });
        if (!stream.addDefinition(m, 0, std::move(packed), std::move(faces))) {
            error = stream.error();
            return false;
        }
    }
    // The model last, once every mesh's face count is known: the viewer shows the meshes when
    // they are all packed, so nothing is gained by sending it first.
    if (!stream.writeModel(model) || !stream.finish(hashContents(file))) {
        error = stream.error();
        return false;
    }
    result.times.pack = nowSeconds() - start - result.times.parse;
    return true;
}

} // namespace

bool isMeshRequest(std::span<const u8> file) {
    return file.size() >= format::kMeshRequestMagic.size() &&
           std::equal(format::kMeshRequestMagic.begin(), format::kMeshRequestMagic.end(),
                      file.begin(), [](char a, u8 b) { return u8(a) == b; });
}

bool importMesh(std::span<const u8> file, int outputFd, SegmentListener* listener,
                ImportResult& result, std::string& error) {
    if (isMeshRequest(file)) {
        return importMeshRequest(file, outputFd, listener, result, error);
    }
    const double start = nowSeconds();
    TriangleSoup soup;
    if (!readStl(file, soup, error)) {
        return false;
    }
    const std::array<u8, 16> hash = hashContents(file);
    const double parsed = nowSeconds() - start;
    if (!importSoup(std::move(soup), hash, outputFd, listener, result, error)) {
        return false;
    }
    result.times.parse = parsed;
    return true;
}

bool importSoup(TriangleSoup soup, const std::array<u8, 16>& sourceHash, int outputFd,
                SegmentListener* listener, ImportResult& result, std::string& error) {
    double start = nowSeconds();
    const auto lap = [&](double& stage) {
        const double now = nowSeconds();
        stage = now - start;
        start = now;
    };

    // Each stage's input is freed once the next has what it needs, so the soup and the indexed
    // mesh are never held while packing's own arrays are at their largest.
    PackedDefinition packed;
    {
        result.warnings = std::move(soup.warnings);
        IndexedMesh mesh = buildIndexedMesh(std::move(soup));
        lap(result.times.regions);
        packed = packMesh(mesh, true);
    }
    lap(result.times.pack);

    result.triangles = packed.triangles.size();
    result.faces = packed.faceCount;
    result.meshlets = packed.meshlets.size();
    result.wide = (packed.flags & kDefinitionWide) != 0;

    ModelData model = singlePartModel(packed);
    std::vector<format::FaceRecord> faces(packed.originalFace.size());
    std::transform(packed.originalFace.begin(), packed.originalFace.end(), faces.begin(),
                   [](u32 original) { return format::FaceRecord{original, 0}; });

    BlobStream stream(outputFd, listener);
    if (!stream.addDefinition(0, 0, std::move(packed), std::move(faces)) ||
        !stream.writeModel(model) || !stream.finish(sourceHash)) {
        error = stream.error();
        return false;
    }
    lap(result.times.write);
    return true;
}

} // namespace geo::import
