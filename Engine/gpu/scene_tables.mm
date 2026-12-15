#include "gpu/scene_tables.h"

#include "base/assert.h"
#include "shaders/shared/gpu_types.h"

#include <algorithm>

namespace geo::gpu {
namespace {

// Definitions with fewer meshlets than this share packed batches with others.
constexpr u32 kPackedMeshletLimit = kBatchMeshlets / 2;

// Arrivals still being made resident, at most. With the sets that retire within the frames in
// flight, the context's own and the layer's, it keeps the queue well inside its 32.
constexpr usize kMaxArrivals = 8;

// Batches for one kind of draw. Small definitions' meshlets wait in `refs` until a whole packed
// batch of them is ready.
struct BatchList {
    std::vector<Batch> batches;
    std::vector<MeshletRef> refs;

    void flushPacked(std::vector<MeshletRef>& allRefs, bool all) {
        while (refs.size() >= kBatchMeshlets || (all && !refs.empty())) {
            const u32 count = u32(std::min<usize>(kBatchMeshlets, refs.size()));
            batches.push_back({kBatchPacked, 0, u32(allRefs.size()), count});
            allRefs.insert(allRefs.end(), refs.begin(), refs.begin() + count);
            refs.erase(refs.begin(), refs.begin() + count);
        }
    }

    void add(u32 occurrence, u32 meshletCount, std::vector<MeshletRef>& allRefs) {
        if (meshletCount < kPackedMeshletLimit) {
            for (u32 m = 0; m < meshletCount; ++m) {
                refs.push_back({occurrence, m});
            }
            flushPacked(allRefs, false);
            return;
        }
        for (u32 first = 0; first < meshletCount; first += kBatchMeshlets) {
            batches.push_back({kBatchRun, occurrence, first,
                               std::min<u32>(kBatchMeshlets, meshletCount - first)});
        }
    }
};

} // namespace

void SceneTables::sync(GpuContext& context, Retirement& retirement, const scene::Scene& scene) {
    // Geometry stays in the mapped file: each buffer wraps its segment without copying. See ADR
    // 0002. The deallocator holds the mapping for as long as Metal holds the buffer.
    std::unordered_map<const scene::Segment*, SegmentResidency> segments;
    Arrival arrival;
    for (u32 d = 0; d < scene.documentCount(); ++d) {
        for (const std::shared_ptr<scene::Segment>& segment : scene.document(d).segments()) {
            if (const auto it = segments_.find(segment.get()); it != segments_.end()) {
                segments.emplace(it->first, it->second);
                continue;
            }
            std::shared_ptr<scene::Segment> owner = segment;
            id<MTLBuffer> buffer =
                [context.device newBufferWithBytesNoCopy:segment->data()
                                                  length:segment->gpuSize()
                                                 options:MTLResourceStorageModeShared |
                                                         MTLResourceHazardTrackingModeUntracked
                                             deallocator:^(void*, NSUInteger) {
                                                 (void)owner;
                                             }];
            GEO_ASSERT(buffer != nil);
            arrival.buffers.emplace_back(segment.get(), buffer);
            segments.emplace(segment.get(), SegmentResidency{buffer, false});
        }
    }
    if (!arrival.buffers.empty()) {
        NSError* error = nil;
        id<MTLResidencySet> set =
            [context.device newResidencySetWithDescriptor:[MTLResidencySetDescriptor new]
                                                    error:&error];
        GEO_ASSERT(set != nil);
        for (const auto& [segment, buffer] : arrival.buffers) {
            [set addAllocation:buffer];
        }
        [set commit];
        [context.queue addResidencySet:set];
        // Wiring takes tens of milliseconds for a large segment, and must not stall the engine
        // thread. A frame arriving first simply waits for the pages it needs.
        auto resident = std::make_shared<std::atomic<bool>>(false);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            [set requestResidency];
            resident->store(true, std::memory_order_release);
        });
        arrival.set = set;
        arrival.resident = std::move(resident);
        arrivals_.push_back(std::move(arrival));
    }
    // Segments that left go with the last frame that may read them, as the old tables do.
    std::vector<id<MTLBuffer>> oldBuffers;
    std::vector<id<MTLResidencySet>> oldSets;
    settleArrivals(context, segments, oldBuffers, oldSets);

    usize definitionCount = 0, occurrenceCount = 0;
    for (u32 d = 0; d < scene.documentCount(); ++d) {
        if (scene.document(d).hasModel()) {
            definitionCount += scene.document(d).model().definitionInfos.size();
            occurrenceCount += scene.document(d).model().occurrences.size();
        }
    }

    id<MTLBuffer> definitions = context.makeShared(definitionCount * sizeof(GpuDefinition));
    id<MTLBuffer> occurrences = context.makeShared(occurrenceCount * sizeof(GpuOccurrence));
    auto* gpuDefinitions = static_cast<GpuDefinition*>(definitions.contents);
    auto* gpuOccurrences = static_cast<GpuOccurrence*>(occurrences.contents);
    BatchList closed, open, edges;
    std::vector<MeshletRef> allRefs, edgeRefs;
    std::vector<u32> closedMeshlets(occurrenceCount, 0);
    const std::span<const u32> ties = ties_.update(scene);

    u32 definitionBase = 0, occurrenceBase = 0, idBase = 0;
    u64 triangles = 0, edgeSegments = 0;
    for (u32 d = 0; d < scene.documentCount(); ++d) {
        const scene::Document& document = scene.document(d);
        if (!document.hasModel()) {
            continue;
        }
        const format::SegmentView& model = document.model();
        for (u32 i = 0; i < model.definitionInfos.size(); ++i) {
            const format::DefinitionRecord* record = document.geometry(i);
            GpuDefinition& out = gpuDefinitions[definitionBase + i];
            if (record == nullptr) {
                out = {};
                continue;
            }
            const scene::Segment* segment = document.geometrySegment(i);
            id<MTLBuffer> buffer = segments.at(segment).buffer;
            const format::SegmentView& view = segment->view();
            const auto* base = static_cast<const u8*>(segment->data());
            const auto addressOf = [&](const void* pointer) -> u64 {
                return buffer.gpuAddress + u64(static_cast<const u8*>(pointer) - base);
            };
            out.meshlets = addressOf(view.meshlets.data() + record->firstMeshlet);
            out.vertices = addressOf(view.vertices.data() + record->firstVertex);
            out.highBits = (record->flags & kDefinitionWide) != 0
                               ? addressOf(view.highBits.data() + record->firstHighBits)
                               : 0;
            out.triangles = addressOf(view.triangles.data() + record->firstTriangle);
            out.edgeSegments = addressOf(view.edgeSegments.data() + record->firstEdgeSegment);
            out.edgeChunks = addressOf(view.edgeChunks.data() + record->firstEdgeChunk);
            out.vertexCount = record->vertexCount;
            out.faceCount = record->faceCount;
            out.boundsMin =
                simd_make_float3(record->boundsMin[0], record->boundsMin[1], record->boundsMin[2]);
            out.decodeScale = simd_make_float3(record->decodeScale[0], record->decodeScale[1],
                                               record->decodeScale[2]);
            out.boundsScale = simd_make_float3(record->boundsScale[0], record->boundsScale[1],
                                               record->boundsScale[2]);
            out.boundsStep = simd_reduce_max(out.boundsScale);
            // The renderer's own bit, cleared from what the untrusted cache file says.
            out.flags = (record->flags & ~u32(kDefinitionTangentEdges)) |
                        (document.surfaceFaces() ? u32(kDefinitionTangentEdges) : 0);
            out.edgeLift = document.edgeLift(*record);
        }

        for (u32 i = 0; i < model.occurrences.size(); ++i) {
            const format::OccurrenceRecord& record = model.occurrences[i];
            const std::array<float, 12>& t = record.transform;
            const u32 global = occurrenceBase + i;
            GpuOccurrence& out = gpuOccurrences[global];
            out.rows[0] = simd_make_float4(t[0], t[3], t[6], t[9]);
            out.rows[1] = simd_make_float4(t[1], t[4], t[7], t[10]);
            out.rows[2] = simd_make_float4(t[2], t[5], t[8], t[11]);
            out.definition = definitionBase + record.definition;
            out.idBase = idBase + document.idBase(i);
            out.shellGroup = 0;
            out.flags = (document.annotation() ? kOccurrenceAnnotation : 0) | ties[global];

            const format::DefinitionRecord* geometry = document.geometry(record.definition);
            if (geometry == nullptr) {
                continue;
            }
            triangles += geometry->triangleCount;
            edgeSegments += geometry->edgeSegmentCount;
            const bool isOpen = (geometry->flags & kDefinitionOpen) != 0;
            BatchList& target = isOpen ? open : closed;
            target.add(global, geometry->meshletCount, allRefs);
            closedMeshlets[global] = isOpen ? 0 : geometry->meshletCount;
            edges.add(global, geometry->edgeChunkCount, edgeRefs);
        }
        definitionBase += u32(model.definitionInfos.size());
        occurrenceBase += u32(model.occurrences.size());
        idBase += document.idCount();
    }

    closed.flushPacked(allRefs, true);
    open.flushPacked(allRefs, true);
    edges.flushPacked(edgeRefs, true);
    const usize batchCount = closed.batches.size() + open.batches.size();
    id<MTLBuffer> batches = context.makeShared(batchCount * sizeof(Batch));
    auto* gpuBatches = static_cast<Batch*>(batches.contents);
    std::copy(closed.batches.begin(), closed.batches.end(), gpuBatches);
    std::copy(open.batches.begin(), open.batches.end(), gpuBatches + closed.batches.size());
    id<MTLBuffer> meshletRefs = context.makeShared(allRefs.size() * sizeof(MeshletRef));
    std::copy(allRefs.begin(), allRefs.end(), static_cast<MeshletRef*>(meshletRefs.contents));

    id<MTLBuffer> edgeBatches = context.makeShared(edges.batches.size() * sizeof(Batch));
    std::copy(edges.batches.begin(), edges.batches.end(),
              static_cast<Batch*>(edgeBatches.contents));
    id<MTLBuffer> edgeChunkRefs = context.makeShared(edgeRefs.size() * sizeof(MeshletRef));
    std::copy(edgeRefs.begin(), edgeRefs.end(), static_cast<MeshletRef*>(edgeChunkRefs.contents));

    // The last frame may still read the old tables, so they go when it finishes.
    for (id<MTLBuffer> old :
         {definitions_, occurrences_, batches_, meshletRefs_, edgeBatches_, edgeRefs_}) {
        if (old != nil) {
            oldBuffers.push_back(old);
        }
    }
    retirement.retire(context.frameCount, std::move(oldBuffers), std::move(oldSets));

    segments_ = std::move(segments);
    definitions_ = definitions;
    occurrences_ = occurrences;
    batches_ = batches;
    meshletRefs_ = meshletRefs;
    edgeBatches_ = edgeBatches;
    edgeRefs_ = edgeChunkRefs;
    surfaceBatchCount_ = batchCount;
    openBatchStart_ = closed.batches.size();
    edgeBatchCount_ = edges.batches.size();
    triangles_ = triangles;
    edgeSegments_ = edgeSegments;
    for (id<MTLBuffer> resource :
         {definitions, occurrences, batches, meshletRefs, edgeBatches, edgeChunkRefs}) {
        [context.residency addAllocation:resource];
    }
    // Occurrences are numbered afresh: no part is opened until the next state says so.
    closedMeshlets_ = std::move(closedMeshlets);
    openedParts_.assign(1, ~u32(0)); // differs from any set, so the empty one is made next
    syncOpened(context, retirement, {});
    [context.residency commit];
}

void SceneTables::settleArrivals(
    GpuContext& context, std::unordered_map<const scene::Segment*, SegmentResidency>& segments,
    std::vector<id<MTLBuffer>>& oldBuffers, std::vector<id<MTLResidencySet>>& oldSets) {
    for (const auto& [segment, residency] : segments_) {
        if (residency.shared && !segments.contains(segment)) {
            oldBuffers.push_back(residency.buffer);
        }
    }
    // A segment that left while still in its arrival is held by the arrival's set until it goes.
    const auto live = [&](const scene::Segment* segment, id<MTLBuffer> buffer) {
        const auto it = segments.find(segment);
        return it != segments.end() && it->second.buffer == buffer ? &it->second : nullptr;
    };
    std::vector<Arrival> waiting;
    for (usize i = 0; i < arrivals_.size(); ++i) {
        Arrival& arrival = arrivals_[i];
        const bool anyLive =
            std::any_of(arrival.buffers.begin(), arrival.buffers.end(), [&](const auto& entry) {
                return live(entry.first, entry.second) != nullptr;
            });
        const bool settle = !anyLive || arrival.resident->load(std::memory_order_acquire) ||
                            arrivals_.size() - i > kMaxArrivals;
        if (!settle) {
            waiting.push_back(std::move(arrival));
            continue;
        }
        for (const auto& [segment, buffer] : arrival.buffers) {
            if (SegmentResidency* residency = live(segment, buffer)) {
                [context.residency addAllocation:buffer];
                residency->shared = true;
            }
        }
        // The shared set holds what stays before this one leaves the queue, which it does once
        // the frames that may read the rest have finished.
        oldSets.push_back(arrival.set);
    }
    arrivals_ = std::move(waiting);
}

void SceneTables::syncOpened(GpuContext& context, Retirement& retirement,
                             std::span<const u32> candidates) {
    std::vector<u32> parts;
    for (const u32 occurrence : candidates) {
        if (occurrence < closedMeshlets_.size() && closedMeshlets_[occurrence] != 0) {
            parts.push_back(occurrence);
        }
    }
    if (parts == openedParts_) {
        return;
    }
    BatchList list;
    std::vector<MeshletRef> refs;
    for (const u32 occurrence : parts) {
        list.add(occurrence, closedMeshlets_[occurrence], refs);
    }
    list.flushPacked(refs, true);
    for (Batch& batch : list.batches) {
        batch.kind |= kBatchOpened;
    }
    // A bit per occurrence, at least one word so the shaders always have it.
    std::vector<u32> bits(std::max<usize>(1, (closedMeshlets_.size() + 31) / 32), 0);
    for (const u32 occurrence : parts) {
        bits[occurrence / 32] |= 1u << (occurrence % 32);
    }

    id<MTLBuffer> batches =
        list.batches.empty() ? nil : context.makeShared(list.batches.size() * sizeof(Batch));
    if (batches != nil) {
        std::copy(list.batches.begin(), list.batches.end(), static_cast<Batch*>(batches.contents));
    }
    id<MTLBuffer> meshletRefs =
        refs.empty() ? nil : context.makeShared(refs.size() * sizeof(MeshletRef));
    if (meshletRefs != nil) {
        std::copy(refs.begin(), refs.end(), static_cast<MeshletRef*>(meshletRefs.contents));
    }
    id<MTLBuffer> opened = context.makeShared(bits.size() * sizeof(u32));
    std::copy(bits.begin(), bits.end(), static_cast<u32*>(opened.contents));

    // A frame in flight may still draw with the old ones.
    std::vector<id<MTLBuffer>> oldBuffers;
    for (id<MTLBuffer> old : {openedBatches_, openedRefs_, opened_}) {
        if (old != nil) {
            oldBuffers.push_back(old);
        }
    }
    retirement.retire(context.frameCount, std::move(oldBuffers));
    for (id<MTLBuffer> resource : {batches, meshletRefs, opened}) {
        if (resource != nil) {
            [context.residency addAllocation:resource];
        }
    }
    [context.residency commit];
    openedBatches_ = batches;
    openedRefs_ = meshletRefs;
    opened_ = opened;
    openedBatchCount_ = list.batches.size();
    openedParts_ = std::move(parts);
}

} // namespace geo::gpu
