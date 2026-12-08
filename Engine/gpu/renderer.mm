#include "gpu/renderer.h"

#include "base/assert.h"
#include "base/trace.h"
#include "gpu/gpu_context.h"
#include "gpu/label_atlas.h"
#include "gpu/overlay_atlas.h"
#include "gpu/pipelines.h"
#include "gpu/scene_tables.h"
#include "gpu/targets.h"
#include "render/labels.h"
#include "render/style.h"
#include "render/view.h"
#include "shaders/shared/gpu_types.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace geo::gpu {
namespace {

// With two drawables, a third frame cannot start until an earlier one finishes, so two allocators
// are enough: reusing one only waits for the frame that last used it.
constexpr usize kFramesInFlight = 2;
constexpr u64 kFrameTimeoutMs = 2000;

void reportFailure(const char* what, NSError* error) {
    std::fprintf(stderr, "%s: %s\n", what,
                 error ? error.localizedDescription.UTF8String : "unknown error");
}

// A small buffer with one slot per frame in flight, written by the CPU each frame.
template <typename T> struct FrameRing {
    id<MTLBuffer> buffer;
    usize count = 1; // records per slot

    void create(const GpuContext& context, usize records = 1) {
        count = records;
        buffer = context.makeShared(sizeof(T) * count * kFramesInFlight);
        [context.residency addAllocation:buffer];
    }
    // Copies `n` records into this frame's slot and returns its GPU address.
    u64 write(u64 frame, const T* records, usize n = 1) {
        const usize offset = (frame % kFramesInFlight) * sizeof(T) * count;
        std::memcpy(static_cast<u8*>(buffer.contents) + offset, records, sizeof(T) * n);
        return buffer.gpuAddress + offset;
    }
    // Copies one record into place `index` of this frame's slot and returns its GPU address.
    u64 writeAt(u64 frame, usize index, const T& record) {
        const usize offset = ((frame % kFramesInFlight) * count + index) * sizeof(T);
        std::memcpy(static_cast<u8*>(buffer.contents) + offset, &record, sizeof(T));
        return buffer.gpuAddress + offset;
    }
};

} // namespace

struct Renderer::State {
    GpuContext context;
    Retirement retirement;
    Pipelines pipelines;
    Targets targets;
    SceneTables tables;
    OverlayAtlas atlas;
    // The live frame drawn last (ViewState::serial), and the GPU frame that draws it: its pick
    // ids can be read once that has finished.
    u64 drawnSerial = 0, drawnFrame = 0;

    id<MTLLibrary> library;
    id<MTL4CommandBuffer> commandBuffer;
    std::array<id<MTL4CommandAllocator>, kFramesInFlight> allocators;
    id<MTL4ArgumentTable> surfaceTable, tileTable, overlayTable, compositeTable, markTable,
        outlineTable, labelTable;

    // A focused item's detail view (ADR 0022 #7): its own targets, made for the first frame that
    // has one and let go with the first that doesn't, and its copy into the frame.
    Targets detailTargets;
    id<MTL4ArgumentTable> detailTable;
    FrameRing<DetailUniforms> detailUniforms;

    FrameRing<FrameUniforms> frameUniforms; // the view's, then a detail view's
    FrameRing<StyleUniforms> styleUniforms;
    FrameRing<OverlayUniforms> overlayUniforms;
    FrameRing<OverlayQuad> overlayQuads;

    StyleUniforms style{};
    bool physical = false;
    bool section = false; // this frame has section planes

    // Hidden, ghosted and selected flags. Uploaded only when they change.
    id<MTLBuffer> occurrenceStates, faceStates;
    u64 stateVersion = ~u64(0);
    bool hasGhosts = false;
    bool hasFaded = false;     // a part faded by an opacity of its own (kStateFaded)
    bool hasQuiet = false;     // a drawing's mesh with no outline of its own (kStateNoOutline)
    bool hasSelection = false; // a part or a face, whose edges a style without creases highlights

    // Each occurrence's look, and three palette texels per look.
    id<MTLBuffer> looks, palette;
    // Annotation marks' strokes, none while no layer draws any.
    id<MTLBuffer> marks;
    u32 markCount = 0;
    // Drawings' meshes' outlines from this view, drawn as marks are; none while none is.
    id<MTLBuffer> outlines;
    u32 outlineCount = 0;
    bool viewMarks = false; // some drawn on the view, whose colour comes after the outlines
    // Labels, written into this frame's slot as it is encoded; the atlas read on the first.
    std::vector<LabelGlyph> labels;
    FrameRing<LabelUniforms> labelUniforms;
    FrameRing<LabelGlyph> labelGlyphs; // none until there are labels; grows to hold them
    id<MTLTexture> labelAtlas;
    bool labelAtlasRead = false;
    bool hasShells = false; // some occurrence's look marks it as shell

    // Triangle mode (ADR 0021), all made on first use. The ray test asked for, run with the next
    // frame; its answers, a slot per frame in flight, read once that frame has finished; scratch
    // for its meshlets; the hovered mark the test writes; the selected marks.
    std::optional<TriangleQuery> triangleQuery;
    FrameRing<TriangleQuery> triangleQueries;
    FrameRing<TriangleAnswer> triangleAnswers;
    u64 answerFrame = 0; // the frame the newest test ran in, or 0
    u32 answerSerial = 0;
    mutable std::optional<TriangleAnswer> lastAnswer;
    id<MTLBuffer> triangleScratch, hoverMark, selectedMarks;
    u32 selectedMarkCount = 0;
    bool triangleHover = false;
    bool queriedThisFrame = false;
    u64 frameAddress = 0, styleAddress = 0; // this frame's uniforms
    id<MTL4ArgumentTable> triangleQueryTable, hoverMarkTable, selectedMarkTable;

    // The square views that classify the shell, with their own targets and argument table.
    id<MTL4ArgumentTable> classifyTable;
    u32 classifySize = 0;
    id<MTLTexture> classifyFrontIds, classifyBehindIds, classifyFrontDepths;
    id<MTLTexture> classifyColor, classifyDepthCopy, classifyInk, classifyTags, classifyParity,
        classifyDepth;

    // GPU time, from commit feedback while tracing.
    std::atomic<double> gpuSeconds{0.0};
    std::atomic<u64> gpuFrames{0};
    std::array<std::atomic<float>, 2048> gpuRecent{}; // the latest frames' times, for percentiles

    // GEOMETRYVIEW_NO_EDGES leaves feature edges out, to measure what they cost.
    bool drawsEdges = std::getenv("GEOMETRYVIEW_NO_EDGES") == nullptr;
    bool reducedDetail = false; // a heavy scene in motion: no edges or shadow
    bool triangleLines = false; // each triangle's sides inked, unless detail is reduced

    bool drawsTriangleLines() const { return triangleLines && !reducedDetail; }

    bool createTables() {
        NSError* error = nil;
        MTL4ArgumentTableDescriptor* surface = [MTL4ArgumentTableDescriptor new];
        surface.maxBufferBindCount = kBufferCount;
        surfaceTable = [context.device newArgumentTableWithDescriptor:surface error:&error];

        MTL4ArgumentTableDescriptor* tile = [MTL4ArgumentTableDescriptor new];
        tile.maxTextureBindCount = 3;
        tile.maxBufferBindCount = kBufferCount;
        tileTable = [context.device newArgumentTableWithDescriptor:tile error:&error];

        MTL4ArgumentTableDescriptor* composite = [MTL4ArgumentTableDescriptor new];
        composite.maxBufferBindCount = kBufferCount;
        composite.maxTextureBindCount = 5;
        compositeTable = [context.device newArgumentTableWithDescriptor:composite error:&error];

        MTL4ArgumentTableDescriptor* overlay = [MTL4ArgumentTableDescriptor new];
        overlay.maxBufferBindCount = 2;
        overlay.maxTextureBindCount = 1;
        overlayTable = [context.device newArgumentTableWithDescriptor:overlay error:&error];
        MTL4ArgumentTableDescriptor* classify = [MTL4ArgumentTableDescriptor new];
        classify.maxBufferBindCount = kBufferCount;
        classify.maxTextureBindCount = 2;
        classifyTable = [context.device newArgumentTableWithDescriptor:classify error:&error];
        markTable = [context.device newArgumentTableWithDescriptor:surface error:&error];
        outlineTable = [context.device newArgumentTableWithDescriptor:surface error:&error];
        labelTable = [context.device newArgumentTableWithDescriptor:overlay error:&error];
        detailTable = [context.device newArgumentTableWithDescriptor:overlay error:&error];
        if (!surfaceTable || !tileTable || !overlayTable || !compositeTable || !classifyTable ||
            !markTable || !outlineTable || !labelTable || !detailTable) {
            reportFailure("Could not create argument tables", error);
            return false;
        }

        MTLResidencySetDescriptor* set = [MTLResidencySetDescriptor new];
        context.residency = [context.device newResidencySetWithDescriptor:set error:&error];
        if (!context.residency) {
            reportFailure("Could not create a residency set", error);
            return false;
        }
        [context.queue addResidencySet:context.residency];
        return true;
    }

    // Replaces a buffer with one holding `bytes`, retiring the old one once no frame reads it.
    void replace(id<MTLBuffer> __strong& buffer, const void* bytes, usize size) {
        id<MTLBuffer> fresh = context.makeShared(size);
        if (size != 0) {
            std::memcpy(fresh.contents, bytes, size);
        }
        if (buffer != nil) {
            retirement.retire(context.frameCount, {buffer});
        }
        buffer = fresh;
        [context.residency addAllocation:buffer];
        [context.residency commit];
    }

    // Triangle mode's buffers and tables, the first time it asks or draws anything.
    bool makeTriangleTools() {
        if (triangleQueryTable != nil) {
            return true;
        }
        NSError* error = nil;
        MTL4ArgumentTableDescriptor* query = [MTL4ArgumentTableDescriptor new];
        query.maxBufferBindCount = 5;
        MTL4ArgumentTableDescriptor* marksDescriptor = [MTL4ArgumentTableDescriptor new];
        marksDescriptor.maxBufferBindCount = kBufferCount;
        triangleQueryTable = [context.device newArgumentTableWithDescriptor:query error:&error];
        hoverMarkTable = [context.device newArgumentTableWithDescriptor:marksDescriptor
                                                                  error:&error];
        selectedMarkTable = [context.device newArgumentTableWithDescriptor:marksDescriptor
                                                                     error:&error];
        if (!triangleQueryTable || !hoverMarkTable || !selectedMarkTable) {
            reportFailure("Could not create triangle mode's argument tables", error);
            triangleQueryTable = nil;
            return false;
        }
        triangleQueries.create(context);
        triangleAnswers.create(context);
        hoverMark = context.makeShared(sizeof(TriangleMark));
        [context.residency addAllocation:hoverMark];
        [context.residency commit];
        return true;
    }

    // Runs the ray test asked for, before the frame's passes, which draw what it finds as hovered.
    void encodeTriangleQuery() {
        queriedThisFrame = false;
        if (!triangleQuery) {
            return;
        }
        const TriangleQuery query = *triangleQuery;
        triangleQuery.reset();
        if (query.meshletCount == 0 || tables.empty() || !makeTriangleTools()) {
            return;
        }
        const usize scratchBytes = usize(query.meshletCount) * sizeof(simd_uint2);
        if (triangleScratch == nil || triangleScratch.length < scratchBytes) {
            if (triangleScratch != nil) {
                retirement.retire(context.frameCount, {triangleScratch});
            }
            triangleScratch = context.makeShared(std::max<usize>(scratchBytes, 4096));
            [context.residency addAllocation:triangleScratch];
            [context.residency commit];
        }
        const u64 frame = context.frameCount;
        TriangleAnswer start{};
        start.best = ~0u;
        start.winner = ~0u;
        start.serial = query.serial;
        [triangleQueryTable setAddress:triangleQueries.write(frame, &query) atIndex:0];
        [triangleQueryTable setAddress:tables.definitions().gpuAddress atIndex:1];
        [triangleQueryTable setAddress:triangleAnswers.write(frame, &start) atIndex:2];
        [triangleQueryTable setAddress:triangleScratch.gpuAddress atIndex:3];
        [triangleQueryTable setAddress:hoverMark.gpuAddress atIndex:4];
        id<MTL4ComputeCommandEncoder> compute = [commandBuffer computeCommandEncoder];
        // The frame before may still draw the hovered mark this writes.
        [compute barrierAfterQueueStages:MTLStageVertex
                            beforeStages:MTLStageDispatch
                       visibilityOptions:MTL4VisibilityOptionDevice];
        [compute setArgumentTable:triangleQueryTable];
        const MTLSize grid = MTLSizeMake(query.meshletCount, 1, 1);
        const MTLSize group = MTLSizeMake(TRIANGLE_QUERY_GROUP, 1, 1);
        bool first = true;
        for (id<MTLComputePipelineState> stage :
             {pipelines.triangleTest, pipelines.triangleChoose, pipelines.triangleFinish}) {
            if (!first) {
                [compute barrierAfterEncoderStages:MTLStageDispatch
                               beforeEncoderStages:MTLStageDispatch
                                 visibilityOptions:MTL4VisibilityOptionDevice];
            }
            first = false;
            [compute setComputePipelineState:stage];
            [compute dispatchThreads:grid threadsPerThreadgroup:group];
        }
        [compute endEncoding];
        answerFrame = frame;
        answerSerial = query.serial;
        queriedThisFrame = true;
    }

    // The selected triangles, then the hovered one, over the opaque surfaces and ghosts.
    void encodeTriangleMarks(id<MTL4RenderCommandEncoder> encoder) {
        const bool hover = triangleHover && hoverMark != nil && answerFrame != 0;
        if ((!hover && selectedMarkCount == 0) || tables.empty()) {
            return;
        }
        [encoder setRenderPipelineState:pipelines.triangleMarks[section]];
        [encoder setDepthStencilState:pipelines.depthTest];
        [encoder setCullMode:MTLCullModeNone];
        const auto draw = [&](id<MTL4ArgumentTable> table, id<MTLBuffer> buffer, u32 count) {
            [table setAddress:frameAddress atIndex:kBufferFrame];
            [table setAddress:styleAddress atIndex:kBufferStyle];
            [table setAddress:tables.occurrences().gpuAddress atIndex:kBufferOccurrences];
            [table setAddress:buffer.gpuAddress atIndex:kBufferMarks];
            [encoder setArgumentTable:table atStages:MTLRenderStageVertex | MTLRenderStageFragment];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle
                        vertexStart:0
                        vertexCount:21
                      instanceCount:count];
        };
        if (selectedMarkCount != 0) {
            draw(selectedMarkTable, selectedMarks, selectedMarkCount);
        }
        if (hover) {
            draw(hoverMarkTable, hoverMark, 1);
        }
    }

    // Annotation marks, six vertices a stroke: first where the model hides them, then where seen.
    // Drawings' meshes' outlines after them, from their own buffer, through a table of its own.
    void encodeMarks(id<MTL4RenderCommandEncoder> encoder) {
        [encoder setCullMode:MTLCullModeNone];
        const auto draw = [&](id<MTL4ArgumentTable> table, id<MTLBuffer> buffer, u32 count) {
            [table setAddress:buffer.gpuAddress atIndex:kBufferMarks];
            [encoder setArgumentTable:table atStages:MTLRenderStageVertex | MTLRenderStageFragment];
            for (const bool hidden : {true, false}) {
                [encoder setRenderPipelineState:pipelines.marks[hidden][section]];
                [encoder setDepthStencilState:hidden ? pipelines.depthBehind : pipelines.depthTest];
                [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip
                            vertexStart:0
                            vertexCount:4
                          instanceCount:count];
            }
        };
        if (markCount != 0) {
            draw(markTable, marks, markCount);
        }
        if (outlineCount != 0) {
            draw(outlineTable, outlines, outlineCount);
        }
    }

    void encodeOverlay(id<MTL4RenderCommandEncoder> encoder, const render::Overlay& overlay) {
        const u64 frame = context.frameCount;
        [overlayTable setAddress:overlayUniforms.write(frame, &overlay.uniforms)
                         atIndex:kOverlayUniforms];
        [overlayTable
            setAddress:overlayQuads.write(frame, overlay.quads.data(), overlay.uniforms.quadCount)
               atIndex:kOverlayQuads];
        [encoder setArgumentTable:overlayTable
                         atStages:MTLRenderStageVertex | MTLRenderStageFragment];
        [encoder setDepthStencilState:pipelines.depthAlways];
        [encoder setCullMode:MTLCullModeNone];
        [encoder setRenderPipelineState:pipelines.cube];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:36];
        if (overlay.uniforms.quadCount != 0) {
            [encoder setRenderPipelineState:pipelines.quad];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle
                        vertexStart:0
                        vertexCount:6
                      instanceCount:overlay.uniforms.quadCount];
        }
    }

    // Marks on the view over the composited frame, its outlines included, under the labels.
    void encodeMarksOver(id<MTL4RenderCommandEncoder> encoder) {
        [markTable setAddress:marks.gpuAddress atIndex:kBufferMarks];
        [encoder setArgumentTable:markTable atStages:MTLRenderStageVertex | MTLRenderStageFragment];
        [encoder setCullMode:MTLCullModeNone];
        [encoder setRenderPipelineState:pipelines.marksOver];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip
                    vertexStart:0
                    vertexCount:4
                  instanceCount:markCount];
    }

    // Labels over the composited frame: every glyph's halo, then every glyph's ink, so no halo
    // covers a neighbour's ink.
    void encodeLabels(id<MTL4RenderCommandEncoder> encoder) {
        if (labels.empty()) {
            return;
        }
        if (!labelAtlasRead) {
            labelAtlasRead = true;
            const double started = nowSeconds();
            labelAtlas = makeLabelAtlas(context.device);
            if (traceEnabled()) {
                std::fprintf(stderr, "trace: label atlas read in %.1f ms\n",
                             (nowSeconds() - started) * 1000.0);
            }
            if (labelAtlas == nil) {
                std::fprintf(stderr, "Could not read the labels' atlas.\n");
                return;
            }
            [context.residency addAllocation:labelAtlas];
            [context.residency commit];
            [labelTable setTexture:labelAtlas.gpuResourceID atIndex:0];
        }
        if (labelAtlas == nil) {
            return;
        }
        if (labelGlyphs.buffer == nil || labelGlyphs.count < labels.size()) {
            if (labelGlyphs.buffer != nil) {
                retirement.retire(context.frameCount, {labelGlyphs.buffer});
            }
            labelGlyphs.create(context, std::bit_ceil(std::max<usize>(labels.size(), 256)));
            [context.residency commit];
        }
        const u64 frame = context.frameCount;
        const LabelUniforms u =
            render::labelUniforms(targets.width, targets.height, u32(labels.size()));
        [labelTable setAddress:labelUniforms.write(frame, &u) atIndex:kLabelUniforms];
        [labelTable setAddress:labelGlyphs.write(frame, labels.data(), labels.size())
                       atIndex:kLabelGlyphs];
        [encoder setArgumentTable:labelTable
                         atStages:MTLRenderStageVertex | MTLRenderStageFragment];
        for (const bool ink : {false, true}) {
            [encoder setRenderPipelineState:pipelines.label[ink]];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip
                        vertexStart:0
                        vertexCount:4
                      instanceCount:labels.size()];
        }
    }

    // Draws up to kMaxBatchesPerDraw batches at a time, each draw from its own first batch: the
    // batch list is bound there, so object threadgroup g draws batch first + g.
    void drawBatches(id<MTL4RenderCommandEncoder> encoder, BatchRange range,
                     NSUInteger meshThreads = kMeshletMaxTriangles,
                     id<MTL4ArgumentTable> table = nil) {
        table = table != nil ? table : surfaceTable;
        if (range.empty()) {
            return;
        }
        [table setAddress:range.refs.gpuAddress atIndex:kBufferMeshletRefs];
        for (usize start = range.first; start < range.last; start += kMaxBatchesPerDraw) {
            const usize groups = std::min<usize>(kMaxBatchesPerDraw, range.last - start);
            [table setAddress:range.batches.gpuAddress + start * sizeof(Batch)
                      atIndex:kBufferBatches];
            [encoder setArgumentTable:table
                             atStages:MTLRenderStageObject | MTLRenderStageMesh |
                                      MTLRenderStageFragment];
            [encoder drawMeshThreadgroups:MTLSizeMake(groups, 1, 1)
                threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1)
                  threadsPerMeshThreadgroup:MTLSizeMake(meshThreads, 1, 1)];
        }
    }

    // Edges into the ink attachment. The tile resolve inks the colour from it.
    void drawEdges(id<MTL4RenderCommandEncoder> encoder, bool ghostLines) {
        [encoder setRenderPipelineState:pipelines.edges[ghostLines][section]];
        [encoder setDepthStencilState:pipelines.depthTest];
        [encoder setCullMode:MTLCullModeNone];
        drawBatches(encoder, tables.allEdgeBatches(), kEdgeChunkSegments);
    }

    // What draws both sides: open surfaces, and closed parts opened by a hidden or ghosted face,
    // whose inside shows through the gap. The closed batches leave those parts out.
    void drawTwoSided(id<MTL4RenderCommandEncoder> encoder,
                      NSUInteger meshThreads = kMeshletMaxTriangles,
                      id<MTL4ArgumentTable> table = nil) {
        drawBatches(encoder, tables.openBatches(), meshThreads, table);
        drawBatches(encoder, tables.openedBatches(), meshThreads, table);
    }

    // Closed surfaces cull back faces, except while a section is open: the back faces seen
    // through a cut are its caps.
    void drawSurfaces(id<MTL4RenderCommandEncoder> encoder) {
        [encoder setCullMode:section ? MTLCullModeNone : MTLCullModeBack];
        drawBatches(encoder, tables.closedBatches());
        [encoder setCullMode:MTLCullModeNone];
        drawTwoSided(encoder);
    }

    // Caps where the cut plane lies inside a closed part, found by counting the closed surfaces
    // behind it, each part's apart, rather than by which is nearest: a part touching another from
    // behind then cannot show through its cut, nor claim it. They are drawn on the plane. Where no
    // part's count is odd, as where two parts overlap, the opaque pass's own caps stay. Annotation
    // meshes are counted apart from parts, so one drawn into a part has its cap, over the part's.
    void drawCaps(id<MTL4RenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:pipelines.parity];
        [encoder setDepthStencilState:pipelines.depthAlways];
        [encoder setCullMode:MTLCullModeNone];
        drawBatches(encoder, tables.closedBatches());
        [encoder setRenderPipelineState:pipelines.cap[physical]];
        [encoder setDepthStencilState:pipelines.depthWrite];
        [encoder setCullMode:MTLCullModeFront];
        drawBatches(encoder, tables.closedBatches());
    }

    // The main pass: opaque surfaces, the sheet behind them, creases and highlights, ghosts over
    // all of it with their dashed lines, then the overlay.
    // It ends by copying sample 0 of the ids and depths out of tile memory for picking.
    // Points every table at this frame's uniforms and the current scene.
    // The textures the tile and composite stages read: the view's targets, or a detail view's.
    void bindTargets(const Targets& t) {
        [tileTable setTexture:t.pickIds.gpuResourceID atIndex:kTexturePickIds];
        [tileTable setTexture:t.pickDepths.gpuResourceID atIndex:kTexturePickDepths];
        [tileTable setTexture:t.tags.gpuResourceID atIndex:kTextureTags];
        [compositeTable setTexture:t.pickDepths.gpuResourceID atIndex:kTexturePickDepths];
        [compositeTable setTexture:t.tags.gpuResourceID atIndex:kTextureTags];
        [compositeTable setTexture:t.occlusion.gpuResourceID atIndex:kTextureAo];
        [compositeTable setTexture:t.shadowMask.gpuResourceID atIndex:kTextureShadow];
    }

    // Waits for every frame committed before this one, so targets they read can be replaced.
    void settle() {
        if (context.frameCount > 1) {
            const bool finished =
                [context.frameFinished waitUntilSignaledValue:context.frameCount - 1
                                                    timeoutMS:kFrameTimeoutMs];
            GEO_ASSERT(finished);
        }
    }

    // `record` 0 for the view's uniforms, 1 for a detail view's, in this frame's slot.
    void bindFrame(const render::ViewState& view, usize record = 0) {
        section = view.uniforms.sectionPlaneCount > 0;
        const u64 frame = context.frameCount;
        frameAddress = frameUniforms.writeAt(frame, record, view.uniforms);
        styleAddress = styleUniforms.write(frame, &style);
        for (id<MTL4ArgumentTable> table :
             {surfaceTable, compositeTable, tileTable, classifyTable, markTable, outlineTable}) {
            [table setAddress:frameAddress atIndex:kBufferFrame];
            [table setAddress:styleAddress atIndex:kBufferStyle];
        }
        if (!tables.empty()) {
            for (id<MTL4ArgumentTable> table : {surfaceTable, classifyTable}) {
                [table setAddress:tables.definitions().gpuAddress atIndex:kBufferDefinitions];
                [table setAddress:tables.occurrences().gpuAddress atIndex:kBufferOccurrences];
                // Each draw binds its own batches and their refs (drawBatches).
                [table setAddress:tables.opened().gpuAddress atIndex:kBufferOpened];
                [table setAddress:occurrenceStates.gpuAddress atIndex:kBufferOccurrenceState];
                [table setAddress:faceStates.gpuAddress atIndex:kBufferFaceState];
                [table setAddress:palette.gpuAddress atIndex:kBufferPalette];
                [table setAddress:looks.gpuAddress atIndex:kBufferLooks];
            }
        }
    }

    bool castsShadow(const render::ViewState& view) const {
        return !tables.empty() && !reducedDetail && style.shadowOn != 0 &&
               view.uniforms.shadowVisibility > 0.0f;
    }

    // Solid surfaces flattened onto the ground, into the shadow mask the sheet reads.
    void encodeShadow() {
        id<MTL4RenderCommandEncoder> encoder =
            [commandBuffer renderCommandEncoderWithDescriptor:targets.shadowPass()];
        // The previous frame's sheet may still read the mask.
        [encoder barrierAfterQueueStages:MTLStageFragment
                            beforeStages:MTLStageFragment
                       visibilityOptions:MTL4VisibilityOptionNone];
        [encoder setRenderPipelineState:pipelines.shadow[section]];
        [encoder setCullMode:MTLCullModeNone];
        drawBatches(encoder, tables.closedBatches());
        drawTwoSided(encoder);
        [encoder endEncoding];
    }

    void encodeMain(id<MTL4RenderCommandEncoder> encoder, const render::ViewState& view,
                    const render::Overlay* overlay, const Targets& t) {
        // The previous frame's composite may still read what this pass's tiles write, and the
        // sheet reads the shadow mask just drawn.
        [encoder barrierAfterQueueStages:MTLStageFragment
                            beforeStages:MTLStageTile | MTLStageFragment
                       visibilityOptions:MTL4VisibilityOptionDevice];
        if (queriedThisFrame) {
            // The hovered mark this frame's ray test wrote.
            [encoder barrierAfterQueueStages:MTLStageDispatch
                                beforeStages:MTLStageVertex
                           visibilityOptions:MTL4VisibilityOptionDevice];
        }
        [encoder setFrontFacingWinding:MTLWindingCounterClockwise];

        const bool hasScene = !tables.empty();
        if (hasScene) {
            [encoder
                setRenderPipelineState:pipelines.surface[drawsTriangleLines()][physical][section]];
            [encoder setDepthStencilState:pipelines.depthWrite];
            drawSurfaces(encoder);
            if (section && render::sectionCapsShow(view.uniforms)) {
                drawCaps(encoder);
            }
        }
        const bool seeThrough = hasScene && hasShells && view.uniforms.seeThrough > 0.0f;
        if (seeThrough) {
            // The shell's far walls: back faces, held just in front of the sheet by a depth
            // range of their own, so they always lie under the mechanism.
            [encoder setRenderPipelineState:pipelines.shellBack[physical][section]];
            [encoder setDepthStencilState:pipelines.depthWrite];
            [encoder setViewport:MTLViewport{0, 0, double(t.width), double(t.height), 1e-6, 1e-4}];
            [encoder setCullMode:MTLCullModeFront];
            drawBatches(encoder, tables.closedBatches());
            drawTwoSided(encoder);
            [encoder setViewport:MTLViewport{0, 0, double(t.width), double(t.height), 0, 1}];
        }

        // The sheet only where nothing was drawn, so hidden-surface removal skips it elsewhere.
        [encoder setRenderPipelineState:pipelines.sheet];
        [encoder setDepthStencilState:pipelines.farOnly];
        [encoder setCullMode:MTLCullModeNone];
        [encoder setArgumentTable:compositeTable
                         atStages:MTLRenderStageVertex | MTLRenderStageFragment];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        // A style without creases draws edges only for a highlight.
        const bool highlighted = hasSelection || view.uniforms.hoverEnd > view.uniforms.hoverFirst;
        if (hasScene && drawsEdges && !reducedDetail && (style.crease > 0.0f || highlighted)) {
            drawEdges(encoder, false);
        }
        if (seeThrough) {
            // The shell's nearest front faces, over everything opaque: into depth, then blended
            // once per sample.
            [encoder setRenderPipelineState:pipelines.shellDepth[section]];
            [encoder setDepthStencilState:pipelines.depthWrite];
            [encoder setCullMode:MTLCullModeBack];
            drawBatches(encoder, tables.closedBatches());
            [encoder setCullMode:MTLCullModeNone];
            drawTwoSided(encoder);
            const bool lines = drawsTriangleLines();
            [encoder setRenderPipelineState:pipelines.shellFront[lines][physical][section]];
            [encoder setDepthStencilState:pipelines.blendOnce];
            [encoder setStencilReferenceValue:0];
            [encoder setCullMode:MTLCullModeBack];
            drawBatches(encoder, tables.closedBatches());
            [encoder setCullMode:MTLCullModeNone];
            drawTwoSided(encoder);
        }

        // Ghosts last, blended over everything opaque and writing no depth; then the parts faded
        // by an opacity of their own, as ghosts are drawn, but picked.
        if (hasScene && (hasGhosts || hasFaded)) {
            [encoder setDepthStencilState:pipelines.depthTest];
            if (hasGhosts) {
                [encoder
                    setRenderPipelineState:pipelines.ghost[physical][view.uniforms.ghostPickable]
                                                          [section]];
                drawSurfaces(encoder);
            }
            if (hasFaded) {
                [encoder setRenderPipelineState:pipelines.faded[physical][section]];
                drawSurfaces(encoder);
            }
            if ((style.ghostStyle & kGhostLines) != 0 && style.ghostLine > 0.0f && drawsEdges &&
                !reducedDetail) {
                drawEdges(encoder, true);
            }
        }

        encodeTriangleMarks(encoder);
        if (markCount != 0 || outlineCount != 0) {
            encodeMarks(encoder);
        }
        if (overlay != nullptr && overlay->visible) {
            encodeOverlay(encoder, *overlay);
        }

        [encoder setRenderPipelineState:pipelines.resolveTile];
        [encoder setArgumentTable:tileTable atStages:MTLRenderStageTile];
        [encoder dispatchThreadsPerTile:MTLSizeMake(kTileSize, kTileSize, 1)];
    }

    void beginFrame() {
        // Reusing an allocator requires the frame that last used it to have finished.
        const u64 frame = ++context.frameCount;
        if (frame > kFramesInFlight) {
            const bool finished =
                [context.frameFinished waitUntilSignaledValue:frame - kFramesInFlight
                                                    timeoutMS:kFrameTimeoutMs];
            GEO_ASSERT(finished);
        }
        retirement.releaseFinished(context);
        id<MTL4CommandAllocator> allocator = allocators[frame % kFramesInFlight];
        [allocator reset];
        [commandBuffer beginCommandBufferWithAllocator:allocator];
    }

    // Ambient occlusion from the tiles' depth, into `t`'s half-size texture.
    void encodeOcclusion(const Targets& t) {
        if (style.ao <= 0.0f) {
            return;
        }
        // Reads the tiles' depth, and writes what the previous frame's composite read.
        id<MTL4ComputeCommandEncoder> compute = [commandBuffer computeCommandEncoder];
        [compute barrierAfterQueueStages:MTLStageTile | MTLStageFragment
                            beforeStages:MTLStageDispatch
                       visibilityOptions:MTL4VisibilityOptionDevice];
        [compute setComputePipelineState:pipelines.ambientOcclusion];
        [compute setArgumentTable:compositeTable];
        [compute dispatchThreads:MTLSizeMake(t.occlusion.width, t.occlusion.height, 1)
            threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        [compute endEncoding];
    }

    // The composite pass into `target`, its outlines, occlusion and shadow over the main pass.
    id<MTL4RenderCommandEncoder> beginComposite(Targets& t, id<MTLTexture> target) {
        id<MTL4RenderCommandEncoder> composite =
            [commandBuffer renderCommandEncoderWithDescriptor:t.compositePass(target)];
        [composite barrierAfterQueueStages:MTLStageTile | MTLStageFragment | MTLStageDispatch
                              beforeStages:MTLStageFragment
                         visibilityOptions:MTL4VisibilityOptionDevice];
        [composite
            setRenderPipelineState:pipelines.composite[render::drawsOutlines(style)][hasQuiet]];
        [composite setArgumentTable:compositeTable
                           atStages:MTLRenderStageVertex | MTLRenderStageFragment];
        [composite drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        return composite;
    }

    // A detail view's whole frame into its own targets, before the view's: no shadow, overlay,
    // labels or triangle test of its own. Its targets are made, or remade at a new size, once
    // the frames before have finished with them.
    void encodeDetail(const render::DetailFrame& detail) {
        const u32 side = detail.side();
        if (detailTargets.width != side) {
            settle();
            detailTargets.resize(context, side, side);
        }
        bindTargets(detailTargets);
        bindFrame(detail.view, 1);
        id<MTLTexture> finished = detailTargets.offscreenColor;
        id<MTL4RenderCommandEncoder> encoder =
            [commandBuffer renderCommandEncoderWithDescriptor:detailTargets.mainPass(finished)];
        encodeMain(encoder, detail.view, nullptr, detailTargets);
        [encoder endEncoding];
        encodeOcclusion(detailTargets);
        [beginComposite(detailTargets, finished) endEncoding];
        bindTargets(targets);
    }

    // The detail view's frame, copied into its square of the view.
    void encodeDetailCopy(id<MTL4RenderCommandEncoder> encoder, const render::DetailFrame& d) {
        const DetailUniforms u{d.rect,
                               simd_make_float2(float(targets.width), float(targets.height)),
                               simd_make_float2(0.0f, 0.0f)};
        [detailTable setAddress:detailUniforms.write(context.frameCount, &u) atIndex:0];
        [detailTable setTexture:detailTargets.offscreenColor.gpuResourceID atIndex:0];
        [encoder setArgumentTable:detailTable
                         atStages:MTLRenderStageVertex | MTLRenderStageFragment];
        [encoder setRenderPipelineState:pipelines.detail];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    }

    void encodeFrame(id<MTLTexture> target, const render::ViewState& view,
                     const render::Overlay* overlay, const render::DetailFrame* detail) {
        beginFrame();
        if (detail != nullptr && detail->side() > 0) {
            encodeDetail(*detail);
        } else {
            detail = nullptr;
            if (detailTargets.width != 0) {
                settle();
                detailTargets.release(context);
            }
        }
        bindFrame(view);
        encodeTriangleQuery();
        if (castsShadow(view)) {
            encodeShadow();
        }
        id<MTL4RenderCommandEncoder> encoder =
            [commandBuffer renderCommandEncoderWithDescriptor:targets.mainPass(target)];
        encodeMain(encoder, view, overlay, targets);
        [encoder endEncoding];
        encodeOcclusion(targets);
        id<MTL4RenderCommandEncoder> composite = beginComposite(targets, target);
        if (detail != nullptr) {
            encodeDetailCopy(composite, *detail);
        }
        if (viewMarks && markCount != 0) {
            encodeMarksOver(composite);
        }
        encodeLabels(composite);
        [composite endEncoding];
        [commandBuffer endCommandBuffer];
    }

    void commitAndSignal() {
        id<MTL4CommandBuffer> buffers[] = {commandBuffer};
        if (!traceEnabled()) {
            [context.queue commit:buffers count:1];
            return;
        }
        // Feedback allocates per frame, so it runs only when tracing.
        MTL4CommitOptions* options = [MTL4CommitOptions new];
        [options addFeedbackHandler:^(id<MTL4CommitFeedback> feedback) {
            if (feedback.error) {
                std::fprintf(stderr, "GPU error: %s\n",
                             feedback.error.localizedDescription.UTF8String);
                return;
            }
            const double seconds = feedback.GPUEndTime - feedback.GPUStartTime;
            gpuSeconds.store(gpuSeconds.load(std::memory_order_relaxed) + seconds,
                             std::memory_order_relaxed);
            const u64 index = gpuFrames.fetch_add(1, std::memory_order_relaxed);
            gpuRecent[index % gpuRecent.size()].store(float(seconds), std::memory_order_relaxed);
        }];
        [context.queue commit:buffers count:1 options:options];
    }
};

Renderer::Renderer() : state_(std::make_unique<State>()) {}
Renderer::~Renderer() = default;

std::unique_ptr<Renderer> Renderer::create(id<MTLDevice> device, const char* libraryPath) {
    if (![device supportsFamily:MTLGPUFamilyMetal4]) {
        std::fprintf(stderr, "GeometryView needs a GPU that supports Metal 4.\n");
        return nullptr;
    }
    std::unique_ptr<Renderer> renderer(new Renderer);
    State& s = *renderer->state_;
    s.context.device = device;

    NSError* error = nil;
    s.library = [device newLibraryWithURL:[NSURL fileURLWithPath:@(libraryPath)] error:&error];
    if (!s.library) {
        reportFailure("Could not load the shader library", error);
        return nullptr;
    }

    s.context.queue = [device newMTL4CommandQueue];
    s.context.frameFinished = [device newSharedEvent];
    s.commandBuffer = [device newCommandBuffer];
    for (usize i = 0; i < kFramesInFlight; ++i) {
        s.allocators[i] = [device newCommandAllocator];
    }
    if (!s.pipelines.create(device, s.library) || !s.createTables()) {
        return nullptr;
    }
    if (!makeOverlayAtlas(device, s.atlas)) {
        std::fprintf(stderr, "Could not draw the overlay's text.\n");
        return nullptr;
    }
    [s.overlayTable setTexture:s.atlas.texture.gpuResourceID atIndex:0];
    [s.context.residency addAllocation:s.atlas.texture];

    s.style =
        render::makeStyleUniforms(render::styleNamed(render::StyleName::Illustration), {}, 2.0f);
    s.frameUniforms.create(s.context, 2);
    s.detailUniforms.create(s.context);
    s.styleUniforms.create(s.context);
    s.overlayUniforms.create(s.context);
    s.overlayQuads.create(s.context, kOverlayMaxQuads);
    s.labelUniforms.create(s.context);
    s.occurrenceStates = s.context.makeShared(sizeof(OccurrenceState));
    s.faceStates = s.context.makeShared(16);
    [s.context.residency addAllocation:s.occurrenceStates];
    [s.context.residency addAllocation:s.faceStates];
    const u16 noLooks = 0;
    const std::array<u32, 3> neutral = {0xFFF3FAFBu, 0xFFD2E0E3u, 0xFFA6B8BDu};
    s.replace(s.looks, &noLooks, sizeof(noLooks));
    s.replace(s.palette, neutral.data(), sizeof(neutral));
    [s.context.residency commit];
    return renderer;
}

void Renderer::attachLayer(CAMetalLayer* layer) {
    [state_->context.queue addResidencySet:layer.residencySet];
}

void Renderer::syncScene(const scene::Scene& scene) {
    state_->tables.sync(state_->context, state_->retirement, scene);
    // The state uploaded next is the new scene's, whatever its version, as WebGPU's is.
    state_->stateVersion = ~u64(0);
}

void Renderer::setStyle(const StyleUniforms& style, bool physical) {
    state_->style = style;
    state_->physical = physical;
}

// The occurrence table is shared memory: the groups are written into it where it lies.
void Renderer::setShellGroups(std::span<const u32> groupOfOccurrence) {
    id<MTLBuffer> table = state_->tables.occurrences();
    if (table == nil) {
        return;
    }
    auto* records = static_cast<GpuOccurrence*>(table.contents);
    const usize count =
        std::min<usize>(table.length / sizeof(GpuOccurrence), groupOfOccurrence.size());
    for (usize i = 0; i < count; ++i) {
        records[i].shellGroup = groupOfOccurrence[i];
    }
}

void Renderer::syncMarks(std::span<const MarkSegment> segments) {
    State& s = *state_;
    if (segments.empty()) {
        if (s.marks != nil) {
            s.retirement.retire(s.context.frameCount, {s.marks});
            s.marks = nil;
        }
        s.markCount = 0;
        s.viewMarks = false;
        return;
    }
    s.replace(s.marks, segments.data(), segments.size_bytes());
    s.markCount = u32(segments.size());
    s.viewMarks = std::any_of(segments.begin(), segments.end(), [](const MarkSegment& m) {
        return (m.flags & kMarkOwn) != 0 && (m.flags & kMarkView) != 0;
    });
}

void Renderer::syncOutlines(std::span<const MarkSegment> segments) {
    State& s = *state_;
    if (segments.empty()) {
        if (s.outlines != nil) {
            s.retirement.retire(s.context.frameCount, {s.outlines});
            s.outlines = nil;
        }
        s.outlineCount = 0;
        return;
    }
    s.replace(s.outlines, segments.data(), segments.size_bytes());
    s.outlineCount = u32(segments.size());
}

void Renderer::syncLabels(std::span<const LabelGlyph> glyphs) {
    state_->labels.assign(glyphs.begin(), glyphs.end());
}

void Renderer::syncLooks(std::span<const u16> lookOfOccurrence, std::span<const u32> palette) {
    State& s = *state_;
    s.replace(s.looks, lookOfOccurrence.data(), lookOfOccurrence.size_bytes());
    s.replace(s.palette, palette.data(), palette.size_bytes());
    s.hasShells = std::any_of(lookOfOccurrence.begin(), lookOfOccurrence.end(),
                              [](u16 look) { return (look & kLookShell) != 0; });
}

OccurrenceIds Renderer::renderOccurrenceIds(const render::ViewState& view, u32 size) {
    State& s = *state_;
    OccurrenceIds result;
    if (s.tables.empty()) {
        return result;
    }
    id<MTLDevice> device = s.context.device;
    if (s.classifySize != size) {
        const auto make = [&](MTLPixelFormat format, MTLStorageMode storage,
                              MTLTextureUsage usage) {
            MTLTextureDescriptor* d =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                   width:size
                                                                  height:size
                                                               mipmapped:NO];
            d.storageMode = storage;
            d.usage = usage;
            id<MTLTexture> texture = [device newTextureWithDescriptor:d];
            if (storage != MTLStorageModeMemoryless) {
                [s.context.residency addAllocation:texture];
            }
            return texture;
        };
        const MTLTextureUsage target = MTLTextureUsageRenderTarget;
        const MTLTextureUsage read = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        s.classifyFrontIds = make(kIdFormat, MTLStorageModeShared, read);
        s.classifyBehindIds = make(kIdFormat, MTLStorageModeShared, target);
        s.classifyFrontDepths = make(kDepthCopyFormat, MTLStorageModePrivate, read);
        s.classifyColor = make(kColorFormat, MTLStorageModeMemoryless, target);
        s.classifyDepthCopy = make(kDepthCopyFormat, MTLStorageModeMemoryless, target);
        s.classifyInk = make(kInkFormat, MTLStorageModeMemoryless, target);
        s.classifyTags = make(kTagFormat, MTLStorageModeMemoryless, target);
        s.classifyParity = make(kParityFormat, MTLStorageModeMemoryless, target);
        s.classifyDepth = make(kDepthFormat, MTLStorageModeMemoryless, target);
        [s.context.residency commit];
        [s.classifyTable setTexture:s.classifyFrontIds.gpuResourceID atIndex:kTexturePickIds];
        [s.classifyTable setTexture:s.classifyFrontDepths.gpuResourceID atIndex:kTexturePickDepths];
        s.classifySize = size;
    }

    s.beginFrame();
    s.bindFrame(view);
    for (const bool peel : {false, true}) {
        MTL4RenderPassDescriptor* pass = [MTL4RenderPassDescriptor new];
        const auto attach = [&](NSUInteger index, id<MTLTexture> texture, bool store) {
            pass.colorAttachments[index].texture = texture;
            pass.colorAttachments[index].loadAction = MTLLoadActionClear;
            pass.colorAttachments[index].storeAction =
                store ? MTLStoreActionStore : MTLStoreActionDontCare;
            pass.colorAttachments[index].clearColor = MTLClearColorMake(0, 0, 0, 0);
        };
        attach(kAttachmentColor, s.classifyColor, false);
        attach(kAttachmentId, peel ? s.classifyBehindIds : s.classifyFrontIds, true);
        attach(kAttachmentDepth, peel ? s.classifyDepthCopy : s.classifyFrontDepths, !peel);
        attach(kAttachmentInk, s.classifyInk, false);
        attach(kAttachmentTags, s.classifyTags, false);
        attach(kAttachmentParity, s.classifyParity, false);
        pass.depthAttachment.texture = s.classifyDepth;
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.storeAction = MTLStoreActionDontCare;
        pass.depthAttachment.clearDepth = 0.0;
        id<MTL4RenderCommandEncoder> encoder =
            [s.commandBuffer renderCommandEncoderWithDescriptor:pass];
        if (peel) {
            [encoder barrierAfterQueueStages:MTLStageFragment
                                beforeStages:MTLStageFragment
                           visibilityOptions:MTL4VisibilityOptionDevice];
        }
        [encoder setFrontFacingWinding:MTLWindingCounterClockwise];
        [encoder setRenderPipelineState:s.pipelines.classify[peel]];
        [encoder setDepthStencilState:s.pipelines.depthWrite];
        [encoder setCullMode:MTLCullModeBack];
        s.drawBatches(encoder, s.tables.closedBatches(), kMeshletMaxTriangles, s.classifyTable);
        [encoder setCullMode:MTLCullModeNone];
        s.drawTwoSided(encoder, kMeshletMaxTriangles, s.classifyTable);
        [encoder endEncoding];
    }
    [s.commandBuffer endCommandBuffer];
    s.commitAndSignal();
    [s.context.queue signalEvent:s.context.frameFinished value:s.context.frameCount];
    const bool finished = [s.context.frameFinished waitUntilSignaledValue:s.context.frameCount
                                                                timeoutMS:kFrameTimeoutMs * 10];
    GEO_ASSERT(finished);

    result.front.resize(usize(size) * size);
    result.behind.resize(usize(size) * size);
    const MTLRegion region = MTLRegionMake2D(0, 0, size, size);
    [s.classifyFrontIds getBytes:result.front.data()
                     bytesPerRow:size * 4
                      fromRegion:region
                     mipmapLevel:0];
    [s.classifyBehindIds getBytes:result.behind.data()
                      bytesPerRow:size * 4
                       fromRegion:region
                      mipmapLevel:0];
    return result;
}

float Renderer::glyphAdvance() const { return state_->atlas.glyphAdvance; }

void Renderer::setReducedDetail(bool reduced) { state_->reducedDetail = reduced; }
void Renderer::setTriangleLines(bool shown) { state_->triangleLines = shown; }
u64 Renderer::sceneTriangles() const { return state_->tables.triangles(); }
u64 Renderer::sceneEdgeSegments() const { return state_->tables.edgeSegments(); }

double Renderer::gpuPercentileSeconds(double fraction) const {
    const State& s = *state_;
    const usize count =
        std::min<usize>(s.gpuFrames.load(std::memory_order_relaxed), s.gpuRecent.size());
    if (count == 0) {
        return 0.0;
    }
    std::vector<float> times(count);
    for (usize i = 0; i < count; ++i) {
        times[i] = s.gpuRecent[i].load(std::memory_order_relaxed);
    }
    const usize at = std::min(count - 1, usize(fraction * double(count)));
    std::nth_element(times.begin(), times.begin() + std::ptrdiff_t(at), times.end());
    return times[at];
}

double Renderer::meanGpuSeconds() const {
    const u64 frames = state_->gpuFrames.load(std::memory_order_relaxed);
    return frames == 0 ? 0.0 : state_->gpuSeconds.load(std::memory_order_relaxed) / double(frames);
}

void Renderer::syncState(const model::FaceState& state) {
    State& s = *state_;
    if (state.version() == s.stateVersion) {
        return;
    }
    s.stateVersion = state.version();
    const std::span<const OccurrenceState> words = state.occurrenceWords();
    const std::span<const u8> faces = state.faceBytes();

    // Grown buffers replace the old ones, which a frame in flight may still read, so those retire.
    std::vector<id<MTLBuffer>> retired;
    const auto ensure = [&](id<MTLBuffer> __strong& buffer, usize bytes) {
        if (buffer.length >= bytes) {
            return;
        }
        retired.push_back(buffer);
        buffer = s.context.makeShared(std::max<usize>(bytes, buffer.length * 2));
        [s.context.residency addAllocation:buffer];
    };
    ensure(s.occurrenceStates, words.size_bytes());
    ensure(s.faceStates, faces.size_bytes());
    if (!retired.empty()) {
        s.retirement.retire(s.context.frameCount, std::move(retired));
        [s.context.residency commit];
    }
    std::memcpy(s.occurrenceStates.contents, words.data(), words.size_bytes());
    std::memcpy(s.faceStates.contents, faces.data(), faces.size_bytes());

    // One sweep for what the passes need to know, and the parts a hidden or ghosted face opens.
    s.hasGhosts = false;
    s.hasFaded = false;
    s.hasQuiet = false;
    s.hasSelection = false;
    std::vector<u32> opened;
    for (u32 i = 0; i < words.size(); ++i) {
        const u32 flags = words[i].flags;
        s.hasGhosts = s.hasGhosts || (flags & (kStateGhost | kStateFaceGhost)) != 0;
        s.hasFaded = s.hasFaded || ((flags & kStateFaded) != 0 && (flags & kStateHidden) == 0);
        s.hasQuiet = s.hasQuiet || ((flags & kStateNoOutline) != 0 && (flags & kStateHidden) == 0);
        s.hasSelection = s.hasSelection || (flags & (kStateSelected | kStateFaceSelected)) != 0;
        if ((flags & kStateOpened) != 0 && (flags & kStateHidden) == 0) {
            opened.push_back(i);
        }
    }
    s.tables.syncOpened(s.context, s.retirement, opened);
}

void Renderer::resize(u32 width, u32 height) {
    State& s = *state_;
    s.targets.resize(s.context, width, height);
    s.bindTargets(s.targets);
}

void Renderer::render(id<CAMetalDrawable> drawable, const render::ViewState& view,
                      const render::Overlay* overlay, const render::DetailFrame* detail) {
    State& s = *state_;
    s.encodeFrame(drawable.texture, view, overlay, detail);
    if (view.serial != 0) {
        s.drawnSerial = view.serial;
        s.drawnFrame = s.context.frameCount;
    }
    [s.context.queue waitForDrawable:drawable];
    s.commitAndSignal();
    [s.context.queue signalDrawable:drawable];
    [s.context.queue signalEvent:s.context.frameFinished value:s.context.frameCount];
    [drawable present];
}

std::vector<u8> Renderer::renderOffscreen(const render::ViewState& view,
                                          const render::Overlay* overlay,
                                          const render::DetailFrame* detail) {
    State& s = *state_;
    s.encodeFrame(s.targets.offscreenColor, view, overlay, detail);
    s.commitAndSignal();
    [s.context.queue signalEvent:s.context.frameFinished value:s.context.frameCount];
    const bool finished = [s.context.frameFinished waitUntilSignaledValue:s.context.frameCount
                                                                timeoutMS:kFrameTimeoutMs * 10];
    GEO_ASSERT(finished);

    const Targets& t = s.targets;
    std::vector<u8> pixels(usize(t.width) * t.height * 4);
    [t.offscreenColor getBytes:pixels.data()
                   bytesPerRow:NSUInteger(t.width) * 4
                    fromRegion:MTLRegionMake2D(0, 0, t.width, t.height)
                   mipmapLevel:0];
    return pixels;
}

std::optional<std::array<u32, 4>> Renderer::drawnBounds() const {
    const Targets& t = state_->targets;
    if (!t.pickIdBuffer) {
        return std::nullopt;
    }
    const auto* rows = static_cast<const u8*>(t.pickIdBuffer.contents);
    u32 left = t.width, top = t.height, right = 0, bottom = 0;
    for (u32 y = 0; y < t.height; ++y) {
        const auto* ids = reinterpret_cast<const u32*>(rows + usize(y) * t.pickIdRowBytes);
        for (u32 x = 0; x < t.width; ++x) {
            if (ids[x] != 0) {
                left = std::min(left, x);
                right = std::max(right, x + 1);
                top = std::min(top, y);
                bottom = y + 1;
            }
        }
    }
    if (right <= left) {
        return std::nullopt;
    }
    return std::array<u32, 4>{left, top, right - left, bottom - top};
}

std::vector<u32> Renderer::drawnIds() const {
    const Targets& t = state_->targets;
    if (!t.pickIdBuffer) {
        return {};
    }
    std::vector<u32> ids(usize(t.width) * t.height);
    const auto* rows = static_cast<const u8*>(t.pickIdBuffer.contents);
    for (u32 y = 0; y < t.height; ++y) {
        std::memcpy(ids.data() + usize(y) * t.width, rows + usize(y) * t.pickIdRowBytes,
                    usize(t.width) * sizeof(u32));
    }
    return ids;
}

void Renderer::releaseScene() {
    State& s = *state_;
    s.tables.sync(s.context, s.retirement, scene::Scene{});
    // What the last frame read retires with it.
    const bool finished = [s.context.frameFinished waitUntilSignaledValue:s.context.frameCount
                                                                timeoutMS:kFrameTimeoutMs * 10];
    GEO_ASSERT(finished);
    s.retirement.releaseFinished(s.context);
}

std::optional<PixelHit> Renderer::readPixel(int x, int y, const render::DepthDecoder& depth) const {
    const Targets& t = state_->targets;
    if (x < 0 || y < 0 || u32(x) >= t.width || u32(y) >= t.height || !t.pickIdBuffer) {
        return std::nullopt;
    }
    const auto* ids = static_cast<const u8*>(t.pickIdBuffer.contents);
    const auto* depths = static_cast<const u8*>(t.pickDepthBuffer.contents);
    u32 id = 0;
    float value = 0.0f;
    std::memcpy(&id, ids + usize(y) * t.pickIdRowBytes + usize(x) * 4, sizeof(id));
    std::memcpy(&value, depths + usize(y) * t.pickDepthRowBytes + usize(x) * 4, sizeof(value));
    if (id == 0) {
        return std::nullopt;
    }
    return PixelHit{id, depth.viewDepth(value)};
}

void Renderer::queryTriangle(const TriangleQuery& query) { state_->triangleQuery = query; }

std::optional<TriangleAnswer> Renderer::triangleAnswer() const {
    const State& s = *state_;
    if (s.answerFrame != 0 && s.context.frameFinished.signaledValue >= s.answerFrame &&
        (!s.lastAnswer || s.lastAnswer->serial != s.answerSerial)) {
        TriangleAnswer answer;
        std::memcpy(&answer,
                    static_cast<const u8*>(s.triangleAnswers.buffer.contents) +
                        (s.answerFrame % kFramesInFlight) * sizeof(TriangleAnswer),
                    sizeof(answer));
        if (answer.serial == s.answerSerial) {
            s.lastAnswer = answer;
        }
    }
    return s.lastAnswer;
}

void Renderer::syncTriangleMarks(std::span<const TriangleMark> selected, bool hovered) {
    State& s = *state_;
    s.triangleHover = hovered;
    if (selected.empty() && s.selectedMarkCount == 0) {
        return;
    }
    if (!s.makeTriangleTools()) {
        return;
    }
    s.replace(s.selectedMarks, selected.data(), selected.size_bytes());
    s.selectedMarkCount = u32(selected.size());
}

bool Renderer::canRead(int x, int y, u64 since) const {
    const State& s = *state_;
    if (x < 0 || y < 0 || u32(x) >= s.targets.width || u32(y) >= s.targets.height) {
        return true;
    }
    return s.targets.pickIdBuffer != nil && s.drawnSerial >= since &&
           s.context.frameFinished.signaledValue >= s.drawnFrame;
}

} // namespace geo::gpu
