// Fuzzes the mesh request reader: any bytes must read or fail cleanly, and whatever reads must be
// safe to pack, every placement and every corner the importer looks up inside its arrays.
#include "format/mesh_request.h"

#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    geo::format::MeshRequest request;
    std::string error;
    if (!geo::format::readMeshRequest({data, size}, request, error)) {
        return 0;
    }
    // As importMeshRequest walks it: under the address sanitiser, any read outside traps.
    volatile float sum = 0.0f;
    for (const geo::format::MeshRequestMesh& mesh : request.meshes) {
        for (uint32_t k = 0; k < mesh.indexCount; ++k) {
            const size_t point = size_t(mesh.firstPoint) + request.indices[mesh.firstIndex + k];
            sum = sum + request.points[point * 3] + request.points[point * 3 + 2];
        }
        for (uint32_t p = 0; p < mesh.placementCount; ++p) {
            sum = sum + request.placements[mesh.firstPlacement + p][11];
        }
    }
    return 0;
}
