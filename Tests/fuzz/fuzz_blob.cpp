// Fuzzes the cache reader, which treats a cache file as untrusted: any bytes must validate or be
// rejected, and what validates must be safe to walk.
#include "annotate/address.h"
#include "format/blob.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace geo;
using namespace geo::format;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    // Copied so sections are as aligned as a mapped file's would be.
    std::vector<u64> aligned((size + 7) / 8);
    std::memcpy(aligned.data(), data, size);
    const std::span<const u8> bytes(reinterpret_cast<const u8*>(aligned.data()), size);
    std::string error;
    SegmentView view;
    if (!parseSegment(bytes, view, error)) {
        return 0;
    }
    u64 sum = 0;
    for (const DefinitionRecord& d : view.definitions) {
        for (u32 m = 0; m < d.meshletCount; ++m) {
            const Meshlet& meshlet = view.meshlets[d.firstMeshlet + m];
            sum += view.vertices[d.firstVertex + meshlet.vertexOffset].x;
        }
        for (u32 c = 0; c < d.edgeChunkCount; ++c) {
            const EdgeChunk& chunk = view.edgeChunks[d.firstEdgeChunk + c];
            if (chunk.segmentCount > 0) {
                sum += view.edgeSegments[d.firstEdgeSegment + chunk.firstSegment].a;
            }
        }
    }
    for (const NodeRecord& node : view.nodes) {
        sum += u64(
            view.strings.data()[node.nameOffset == view.strings.size() ? 0 : node.nameOffset] != 0);
    }
    // What validates must also be safe to address: every node's path back to it, every placement
    // of what the nodes and occurrences name, and their faces, read from the merged bodies' table
    // and from face records that have not arrived.
    if (view.hasModel()) {
        const annotate::Addresses addresses(view);
        const u32 nodes = std::min<u32>(u32(view.nodes.size()), 256);
        const std::vector<FaceRecord> none;
        const annotate::FaceRecords records = [&](u32) {
            return std::span<const FaceRecord>(none);
        };
        for (u32 n = 0; n < nodes; ++n) {
            annotate::Target target;
            target.path = addresses.pathOf(n);
            target.faces = {view.nodes[n].sourceId, 1};
            const annotate::Resolution found = addresses.resolve(target, false, records);
            sum += found.nodes.size() + found.faces.size();
            target.form = annotate::Target::Form::Part;
            target.part = view.nodes[n].sourceId;
            sum += addresses.resolve(target, false, records).nodes.size();
        }
        for (const BodyFaces& body : view.bodyFaces) {
            annotate::Target target;
            target.form = annotate::Target::Form::Part;
            target.part = body.solid;
            target.faces = {body.firstFaceId, body.solid};
            sum += addresses.resolve(target, true, records).faces.size();
        }
        for (const UsageRun& run : view.usages) {
            sum += addresses.productOfUsage(run.last) + addresses.productOfUsage(run.last + 1);
        }
    }
    return sum == 0xFFFFFFFFFFFFFFFFull ? 1 : 0;
}
