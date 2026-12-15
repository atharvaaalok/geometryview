// The GPU's view of a scene: definitions, placed occurrences and the batches that draw them.
#pragma once

#ifdef __OBJC__
#import <Metal/Metal.h>

#include "gpu/gpu_context.h"
#include "render/ties.h"
#include "scene/scene.h"

#include <atomic>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace geo::gpu {

/// A draw list of batches, each batch one object threadgroup: batches [first, last) of `batches`,
/// whose meshlets or edge chunks `refs` lists. A draw binds the list from its own first batch.
struct BatchRange {
    id<MTLBuffer> batches = nil, refs = nil;
    usize first = 0, last = 0;
    bool empty() const { return first == last; }
};

class SceneTables {
public:
    /// Rebuilds the tables for `scene`. Never waits for the GPU: tables a frame may still read are
    /// retired, and mapped geometry stays alive with them.
    void sync(GpuContext& context, Retirement& retirement, const scene::Scene& scene);

    bool empty() const { return surfaceBatchCount_ == 0; }

    /// Triangles and edge segments drawn for the whole scene, counting every instance.
    u64 triangles() const { return triangles_; }
    u64 edgeSegments() const { return edgeSegments_; }

    id<MTLBuffer> definitions() const { return definitions_; }
    id<MTLBuffer> occurrences() const { return occurrences_; }
    // Edge batches cover edge chunks the way surface batches cover meshlets.
    BatchRange allEdgeBatches() const { return {edgeBatches_, edgeRefs_, 0, edgeBatchCount_}; }

    /// Closed surfaces draw with back faces culled, and open ones show both sides.
    BatchRange closedBatches() const { return {batches_, meshletRefs_, 0, openBatchStart_}; }
    BatchRange openBatches() const {
        return {batches_, meshletRefs_, openBatchStart_, surfaceBatchCount_};
    }

    /// Closed parts opened by a hidden or ghosted face, drawn as open surfaces are; the closed
    /// batches leave them out. `opened()` holds a bit per occurrence saying which: it and the
    /// batches are made together and never change, so a frame always draws a matching pair.
    BatchRange openedBatches() const { return {openedBatches_, openedRefs_, 0, openedBatchCount_}; }
    id<MTLBuffer> opened() const { return opened_; }
    /// Makes the opened parts those of `candidates` (occurrences, in order) that are closed. Does
    /// nothing if they are the parts already opened.
    void syncOpened(GpuContext& context, Retirement& retirement, std::span<const u32> candidates);

private:
    /// Segments that arrived in one sync. Their buffers share a residency set of their own, made
    /// resident off the engine thread; once it is, they join the context's shared set and this one
    /// retires. A queue takes 32 residency sets at most, and a large file is hundreds of segments.
    struct Arrival {
        id<MTLResidencySet> set;
        std::vector<std::pair<const scene::Segment*, id<MTLBuffer>>> buffers;
        std::shared_ptr<std::atomic<bool>> resident;
    };
    struct SegmentResidency {
        id<MTLBuffer> buffer;
        bool shared = false; // in the context's set, rather than still in its arrival's
    };
    /// Moves arrivals made resident into the shared set, with the oldest beyond a few, and lets
    /// those whose segments have all left go. Their sets, and the buffers of segments that left
    /// the shared set, are added to `oldSets` and `oldBuffers`.
    void settleArrivals(GpuContext& context,
                        std::unordered_map<const scene::Segment*, SegmentResidency>& segments,
                        std::vector<id<MTLBuffer>>& oldBuffers,
                        std::vector<id<MTLResidencySet>>& oldSets);

    std::unordered_map<const scene::Segment*, SegmentResidency> segments_;
    std::vector<Arrival> arrivals_; // oldest first
    render::SceneTies ties_;
    id<MTLBuffer> definitions_, occurrences_, batches_, meshletRefs_;
    id<MTLBuffer> edgeBatches_, edgeRefs_;
    id<MTLBuffer> openedBatches_, openedRefs_, opened_;
    std::vector<u32> closedMeshlets_; // per occurrence; 0 for an open one or one without geometry
    std::vector<u32> openedParts_;
    usize openedBatchCount_ = 0;
    usize edgeBatchCount_ = 0;
    u64 triangles_ = 0;
    u64 edgeSegments_ = 0;
    usize surfaceBatchCount_ = 0;
    usize openBatchStart_ = 0;
};

} // namespace geo::gpu
#endif
