#include "webgpu/renderer.h"

#include "base/assert.h"
#include "base/for_size.h"
#include "render/labels.h"
#include "render/style.h"
#include "render/ties.h"
#include "render/view.h"
#include "scene/scene.h"
#include "shaders/shared/gpu_types.h"
#include "webgpu/wgsl.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace geo::webgpu {
namespace {

using U = wgpu::BufferUsage;
using Usage = wgpu::TextureUsage;
using Stage = wgpu::ShaderStage;
using Format = wgpu::TextureFormat;

// Uniform slots are this far apart: the frame's uniforms, rounded up to the 256 bytes any device
// may ask dynamic offsets to be aligned to.
constexpr u64 kUniformStride = (sizeof(FrameUniforms) + 255) & ~u64(255);
// Four jittered samples per frame, then the frame as it is, for culling, the shadow and the passes
// after, and one for classifying the shell.
constexpr u32 kFrameSlots = 6;
constexpr u32 kViewSlot = 4;
[[maybe_unused]] constexpr u32 kClassifySlot = 5; // native only: the browser cannot wait
constexpr u32 kListShadow = 6;
constexpr u32 kEdgeVertices = 192; // six per segment, for a chunk of 32

// Metal's standard 4x sample positions, from a pixel's top left. Sample 0 is drawn last, so its
// ids, tags and depth are left for the occlusion, the composite and picking, as Metal's are.
constexpr float kSamplePositions[4][2] = {
    {0.375f, 0.125f}, {0.875f, 0.375f}, {0.125f, 0.625f}, {0.625f, 0.875f}};

constexpr Format kColorFormat = Format::RGBA8Unorm;
constexpr Format kIdFormat = Format::R32Uint;
constexpr Format kDepthCopyFormat = Format::R32Float;
constexpr Format kInkFormat = Format::RGBA8Unorm;
constexpr Format kTagFormat = Format::RG8Uint;
constexpr Format kDepthFormat = Format::Depth32Float;
constexpr Format kShadowFormat = Format::R8Unorm;
constexpr Format kAccumFormat = Format::RGBA16Float;
constexpr Format kOcclusionFormat = Format::R32Float;
// Each part's count of the surfaces behind a section's cut, by bit of its tag: the total and the
// low three bits, then the high four. Half floats count exactly far past any real model's depth.
constexpr Format kParityFormat = Format::RGBA16Float;
// Annotation meshes' count, apart from the parts': the total and three bits of their tags, in
// steps of 1/255. Exact up to 255 surfaces behind a pixel, and half the parts' size.
constexpr Format kMeshParityFormat = Format::RGBA8Unorm;

// The shaders' Definition: where a definition's streams start in the geometry buffer, in words.
struct GpuDefinitionW {
    u32 meshlets, vertices, highBits, triangles;
    u32 edgeSegments, edgeChunks, vertexCount, faceCount;
    float boundsMin[3];
    float boundsStep;
    float decodeScale[3];
    u32 flags;
    float boundsScale[3];
    u32 meshletCount;
    float edgeLift;
    float pad[3];
};
static_assert(sizeof(GpuDefinitionW) == 96);

struct GpuState {
    u32 flags, facePage, look, pad;
};

struct Region {
    u32 slotBase, slotCapacity, indexBase, indexCapacity;
};

struct Lists {
    Region regions[8];
    Region edgeRegions[2];
    u32 chunks[8][4]; // per list: its first chunk draw, and how many it has
    u32 instanceCount, edgeInstanceCount, groupCount, shadowOn;
    u32 groupsBase, chunkDraws;
    u32 wide; // 32-bit indices, one draw per list, rather than 16-bit ones drawn in chunks
    u32 corners; // wide indices also carry their corner of their triangle, for triangle lines
};
static_assert(sizeof(Lists) == 320);

struct DrawIndexed {
    u32 indexCount, instanceCount, firstIndex;
    i32 baseVertex;
    u32 firstInstance;
};

struct Draw {
    u32 vertexCount, instanceCount, firstVertex, firstInstance;
};

// The shaders' Counters, before its words: every chunk's draw, then what each workgroup adds to
// each list.
struct Counters {
    Draw edges[2];
    u32 edgeSlots[2];
    u32 slots[8];
    u32 indices[8];
};
static_assert(sizeof(Counters) == 104);
static_assert(sizeof(StyleUniforms) == 432); // as WGSL lays out its Style
static_assert(sizeof(DrawIndexed) == 20);
constexpr u32 kLists = 7;
// A list is drawn in chunks of this many slots, so its indices fit 16 bits. See cull.wgsl.
constexpr u32 kChunkSlots = 512;
constexpr u32 kNoStep = ~0u; // a frame drawn whole, not one step of a still view's four
// A list longer than this many chunks, as a million one-meshlet parts make, is drawn with 32-bit
// indices instead, in one draw: each indirect draw costs the GPU about 0.7 µs, and thousands of
// them cost more than the index memory saved.
constexpr u32 kMaxChunks = 256;
// Wide indices carry a triangle corner in their top two bits while triangle lines are shown, which
// leaves room for this many slots (cull.wgsl's kCornerShift).
constexpr u64 kCornerSlots = u64(1) << (30 - 7);
constexpr u64 kEdgeDrawOffset = offsetof(Counters, edges);

// What each surface list draws with: which kind of pass, and closed or open.
enum class Kind : u32 {
    Solid,
    Ghost,
    ShellBack,
    ShellDepth,
    ShellFront,
    Shadow,
    Edges,
    Classify,
    Parity, // a section's count of the surfaces behind the cut, in a pass of its own
    Cap,    // the caps, on the plane, by the part the count finds the plane inside
};

struct PipelineKey {
    Kind kind = Kind::Solid;
    bool physical = false, section = false, closed = false, pickable = false;
    bool ghostLines = false, peel = false;
    // The lists' indices carry their corners, and whether this pass inks each triangle's sides.
    bool corners = false, lines = false;
    // The parity pass counts annotation meshes too, in a third target.
    bool meshes = false;
    // A ghost pass of the parts faded by an opacity of their own, not ghosted (kStateFaded).
    bool faded = false;

    u32 bits() const {
        return u32(kind) | u32(physical) << 4 | u32(section) << 5 | u32(closed) << 6 |
               u32(pickable) << 7 | u32(ghostLines) << 8 | u32(peel) << 9 | u32(corners) << 10 |
               u32(lines) << 11 | u32(meshes) << 12 | u32(faded) << 13;
    }
};

wgpu::ShaderModule makeModule(const wgpu::Device& device, const std::string& code,
                              const char* label) {
    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = code.c_str();
    wgpu::ShaderModuleDescriptor descriptor{};
    descriptor.nextInChain = &wgsl;
    descriptor.label = label;
    return device.CreateShaderModule(&descriptor);
}

wgpu::BindGroupLayoutEntry bufferLayout(u32 binding, wgpu::ShaderStage visibility,
                                        wgpu::BufferBindingType type, bool dynamic = false) {
    wgpu::BindGroupLayoutEntry entry{};
    entry.binding = binding;
    entry.visibility = visibility;
    entry.buffer.type = type;
    entry.buffer.hasDynamicOffset = dynamic;
    return entry;
}

wgpu::BindGroupLayoutEntry textureLayout(u32 binding, wgpu::ShaderStage visibility,
                                         wgpu::TextureSampleType type) {
    wgpu::BindGroupLayoutEntry entry{};
    entry.binding = binding;
    entry.visibility = visibility;
    entry.texture.sampleType = type;
    entry.texture.viewDimension = wgpu::TextureViewDimension::e2D;
    return entry;
}

wgpu::BindGroupLayout makeLayout(const wgpu::Device& device,
                                 std::initializer_list<wgpu::BindGroupLayoutEntry> entries) {
    const std::vector<wgpu::BindGroupLayoutEntry> list(entries);
    wgpu::BindGroupLayoutDescriptor descriptor{};
    descriptor.entryCount = list.size();
    descriptor.entries = list.data();
    return device.CreateBindGroupLayout(&descriptor);
}

wgpu::BindGroupEntry bufferEntry(u32 binding, const wgpu::Buffer& buffer, u64 size = 0) {
    wgpu::BindGroupEntry entry{};
    entry.binding = binding;
    entry.buffer = buffer;
    if (size != 0) {
        entry.size = size;
    }
    return entry;
}

wgpu::BindGroupEntry textureEntry(u32 binding, const wgpu::Texture& texture) {
    wgpu::BindGroupEntry entry{};
    entry.binding = binding;
    entry.textureView = texture.CreateView();
    return entry;
}

wgpu::BindGroup makeGroup(const wgpu::Device& device, const wgpu::BindGroupLayout& layout,
                          std::initializer_list<wgpu::BindGroupEntry> entries) {
    const std::vector<wgpu::BindGroupEntry> list(entries);
    wgpu::BindGroupDescriptor descriptor{};
    descriptor.layout = layout;
    descriptor.entryCount = list.size();
    descriptor.entries = list.data();
    return device.CreateBindGroup(&descriptor);
}

wgpu::PipelineLayout makePipelineLayout(const wgpu::Device& device,
                                        std::initializer_list<wgpu::BindGroupLayout> groups) {
    const std::vector<wgpu::BindGroupLayout> list(groups);
    wgpu::PipelineLayoutDescriptor descriptor{};
    descriptor.bindGroupLayoutCount = list.size();
    descriptor.bindGroupLayouts = list.data();
    return device.CreatePipelineLayout(&descriptor);
}

wgpu::ConstantEntry constant(const char* key, double value) {
    wgpu::ConstantEntry entry{};
    entry.key = key;
    entry.value = value;
    return entry;
}

// Groups for dispatching `count` threads in workgroups of 64, two-dimensional past the limit.
std::array<u32, 2> dispatchSize(u64 count) {
    const u64 groups = (count + 63) / 64;
    const u32 x = u32(std::min<u64>(groups, 65535));
    return {x, x == 0 ? 0 : u32((groups + x - 1) / x)};
}

// An offscreen frame on its way back: the buffer it is copied into, and its layout.
struct OffscreenCopy {
    wgpu::Buffer buffer;
    u32 width = 0, height = 0, stride = 0;
    bool swap = false; // RGBA in the buffer, BGRA wanted
};

// BGRA pixels from a mapped offscreen copy, which it unmaps.
std::vector<u8> decodeOffscreen(const OffscreenCopy& r) {
    const usize size = usize(r.buffer.GetSize());
    const auto* bytes = static_cast<const u8*>(r.buffer.GetConstMappedRange(0, size));
    std::vector<u8> pixels(usize(r.width) * r.height * 4);
    for (u32 y = 0; y < r.height; ++y) {
        for (u32 x = 0; x < r.width; ++x) {
            const u8* from = bytes + usize(y) * r.stride + usize(x) * 4;
            u8* to = pixels.data() + (usize(y) * r.width + x) * 4;
            to[0] = r.swap ? from[2] : from[0];
            to[1] = from[1];
            to[2] = r.swap ? from[0] : from[2];
            to[3] = from[3];
        }
    }
    r.buffer.Unmap();
    return pixels;
}

} // namespace

struct Renderer::State {
    wgpu::Instance instance;
    wgpu::Device device;
    wgpu::Queue queue;
    Format outputFormat = Format::BGRA8Unorm;
    wgpu::Limits limits{};

    wgpu::ShaderModule cullModule, surfaceModule, edgeModule, sheetModule, postModule;
    wgpu::ShaderModule overlayModule;
    // Annotation marks: their module and pipelines, made when the first marks arrive, by whether
    // the pass draws where they are hidden, then section planes; their strokes, and how many.
    wgpu::ShaderModule markModule;
    wgpu::RenderPipeline markPipelines[2][2];
    wgpu::RenderPipeline markOverPipeline; // those on the view, over the composited frame
    bool viewMarks = false;                // some drawn on the view
    wgpu::Buffer markBuffer;
    wgpu::BindGroup markGroup;
    u64 markCapacity = 0;
    u32 markCount = 0;
    // Drawings' meshes' outlines from this view, drawn as marks are; none while none is.
    wgpu::Buffer outlineBuffer;
    wgpu::BindGroup outlineGroup;
    u64 outlineCapacity = 0;
    u32 outlineCount = 0;
    // Triangle mode (ADR 0021), made when first used: the ray test asked for, which runs in each
    // frame until one carries its answer back on the probe's readback; the hovered mark it
    // writes, and the selected marks, drawn over the model. triangles.wgsl.
    wgpu::ShaderModule triangleModule;
    wgpu::BindGroupLayout triangleQueryLayout, triangleMarksLayout;
    wgpu::ComputePipeline triangleTest, triangleChoose, triangleFinish;
    wgpu::RenderPipeline triangleMarkPipelines[2]; // by section planes
    wgpu::Buffer triangleQueryBuffer, triangleAnswerBuffer, triangleScratch, hoverMark;
    wgpu::Buffer selectedMarks;
    wgpu::BindGroup triangleQueryGroup, hoverMarkGroup, selectedMarkGroup;
    std::optional<TriangleQuery> triangleQuery, triangleQueryRun;
    std::optional<TriangleAnswer> lastAnswer;
    u64 selectedMarkCapacity = 0;
    u32 selectedMarkCount = 0;
    bool triangleHover = false, hoverWritten = false, queriedThisFrame = false;
    wgpu::BindGroupLayout sceneLayout, cullLayout, surfaceLayout, peelLayout, edgeLayout, capLayout;
    wgpu::BindGroupLayout sheetLayout, resolveLayout, occlusionLayout, compositeLayout;
    wgpu::PipelineLayout cullPipelineLayout, surfacePipelineLayout, peelPipelineLayout,
        capPipelineLayout;
    wgpu::PipelineLayout edgePipelineLayout, sheetPipelineLayout, resolvePipelineLayout;
    wgpu::PipelineLayout occlusionPipelineLayout, compositePipelineLayout;
    wgpu::BindGroupLayout overlayLayout;
    wgpu::PipelineLayout overlayPipelineLayout;
    wgpu::RenderPipeline cube, quad;
    // The overlay: the atlas the host drew, and this frame's uniforms and quads.
    wgpu::Texture atlas;
    wgpu::Buffer overlayUniforms, overlayQuads;
    wgpu::BindGroup overlayGroup;
    float glyphAdvance = 0.0f;
    // Labels, drawn after the composite in its pass: their module and pipelines, halo then ink,
    // made with the atlas; their glyphs, and how many.
    wgpu::ShaderModule labelModule;
    wgpu::RenderPipeline labelPipelines[2];
    wgpu::Texture labelAtlas;
    wgpu::Buffer labelUniforms, labelBuffer;
    wgpu::BindGroup labelGroup;
    u64 labelCapacity = 0;
    u32 labelCount = 0;
    std::function<void()> askLabelAtlas;
    bool labelAtlasAsked = false;
    wgpu::ComputePipeline countSurfaces, scanSurfaces, writeSurfaces, chunkDraws, cullEdges;
    wgpu::ComputePipeline occlusion;
    wgpu::RenderPipeline sheet, resolve;
    // By whether the style draws outlines: without, the tag search and the fold are left out.
    std::array<std::array<wgpu::RenderPipeline, 2>, 2> composite; // [outlines][quiet]
    std::unordered_map<u32, wgpu::RenderPipeline> pipelines;
    wgpu::Sampler linearClamp;

    // The scene's tables. Geometry holds every segment's bytes, each placed once in the arena.
    wgpu::Buffer frames, styleBuffer, definitions, occurrences, geometry, instances;
    // Slots hold the surface lists' regions, then the edge lists'.
    wgpu::Buffer states, faceStates, palette, lists, counters, slots, indices;

    // Free ranges of the geometry buffer, and the end of what has ever been used. Placements hold
    // it weakly, so one outliving the renderer frees nothing.
    struct Arena {
        std::vector<std::pair<u64, u64>> free; // offset and size, in order, never touching
        u64 end = 0;

        void release(u64 offset, u64 size) {
            auto at = std::lower_bound(free.begin(), free.end(), std::pair<u64, u64>{offset, 0});
            at = free.insert(at, {offset, size});
            if (std::next(at) != free.end() && at->first + at->second == std::next(at)->first) {
                at->second += std::next(at)->second;
                free.erase(std::next(at));
            }
            if (at != free.begin() && std::prev(at)->first + std::prev(at)->second == at->first) {
                std::prev(at)->second += at->second;
                at = std::prev(free.erase(at));
            }
            if (at->first + at->second == end) {
                end = at->first;
                free.erase(at);
            }
        }
    };
    std::shared_ptr<Arena> arena = std::make_shared<Arena>();
    // A segment's range of the geometry buffer. Writes arrive in order; WebGPU writes whole words,
    // so up to three bytes wait for the next.
    struct GpuPlacement final : scene::Placement {
        std::weak_ptr<Arena> arena;
        u64 offset = 0, size = 0;
        u64 written = 0;
        std::array<u8, 4> tail{};
        u32 tailSize = 0;
        const Arena* placedBy = nullptr;
        ~GpuPlacement() override {
            if (const std::shared_ptr<Arena> a = arena.lock()) {
                a->release(offset, size);
            }
        }
        const void* owner() const override { return placedBy; }
    };
    // Segments held in memory, uploaded the first time a scene includes them.
    struct Upload {
        std::weak_ptr<const scene::Segment> segment;
        std::shared_ptr<GpuPlacement> placement;
    };
    std::unordered_map<const scene::Segment*, Upload> uploads;
    struct OccurrenceInfo {
        u32 meshlets = 0, triangles = 0, edgeChunks = 0;
        bool open = false;
    };
    std::vector<OccurrenceInfo> occurrenceInfo;
    u32 surfaceInstances = 0, edgeInstances = 0;
    u64 triangles = 0, edgeSegments = 0;
    bool annotationMeshes = false; // whether the scene holds an annotation's mesh, to count apart
    Lists listTable{};

    // What the states and looks last said, for planning the lists.
    std::vector<OccurrenceState> words;
    std::vector<u16> looks;
    u64 stateVersion = ~u64(0);
    bool hasGhosts = false, hasShells = false;
    bool hasFaded = false;     // a part faded by an opacity of its own (kStateFaded)
    bool hasQuiet = false;     // a drawing's mesh with no outline of its own (kStateNoOutline)
    bool hasSelection = false; // a part or a face, whose edges a style without creases highlights

    // Natively, map callbacks run when the renderer processes events at each frame; in the
    // browser, whenever they arrive.
#ifdef __EMSCRIPTEN__
    static constexpr wgpu::CallbackMode kCallbacks = wgpu::CallbackMode::AllowSpontaneous;
#else
    static constexpr wgpu::CallbackMode kCallbacks = wgpu::CallbackMode::AllowProcessEvents;
#endif
    struct Readback {
        wgpu::Buffer buffer;
        bool busy = false;
    };
    // The hover probe: a window of ids and depths around where the engine last asked, and a
    // grid of samples across the view for the orbit's fallback pivots, read back from each frame
    // through a ring, so asking never waits for the GPU. See readPixel.
    static constexpr u32 kProbeSize = 64;
    static constexpr u32 kProbeSamples = 9;
    static constexpr u64 kProbePlane = u64(kProbeSize) * 256;
    static constexpr u64 kProbeAnswer = 2 * kProbePlane + 2 * kProbeSamples * 256;
    static constexpr u64 kProbeBytes = kProbeAnswer + 256; // and a triangle query's answer
    struct Probe {
        u64 serial = 0; // the live frame it was copied from (ViewState::serial)
        i32 x0 = 0, y0 = 0;
        u32 width = 0, height = 0;
        std::vector<u32> ids;
        std::vector<float> depths;
        std::array<std::array<i32, 2>, kProbeSamples> samplePixels{};
        std::array<u32, kProbeSamples> sampleIds{};
        std::array<float, kProbeSamples> sampleDepths{};
        std::optional<TriangleQuery> query; // the triangle query whose answer it carries
    };
    std::array<Readback, 3> probeRing;
    Probe probe;
    // Readback callbacks hold this weakly, so one arriving after the renderer is gone, when
    // another processes the instance's events, does nothing.
    std::shared_ptr<int> lifetime = std::make_shared<int>(0);
    mutable i32 probeX = -1, probeY = -1; // where the engine last asked
    u64 drawnSerial = 0;                  // the live frame drawn last
    u64 probesArrived = 0, probesFailed = 0;
    // GPU time per frame, from timestamps around the frame's passes, where the device has them.
    wgpu::QuerySet timestamps;
    wgpu::Buffer timestampResolve;
    std::array<Readback, 3> timingRing;
    double gpuMilliseconds = 0.0;
    u64 timedFrames = 0;

    StyleUniforms style{};
    bool physical = false;
    bool reducedDetail = false;
    bool drawsEdges = std::getenv("GEOMETRYVIEW_NO_EDGES") == nullptr;
    // Triangle lines asked for, and whether the lists carry the corners they need: not past
    // kCornerSlots slots, a billion triangles and more, beyond what a browser holds.
    bool triangleLines = false;
    bool cornered = false;
    u32 samples = 1;

    // Targets for one size.
    u32 width = 0, height = 0;
    wgpu::Texture color, ids, depthCopy, ink, tags, depth, shadowMask, occlusionTexture, accum;
    wgpu::Texture parityLow, parityHigh, parityMesh;
    std::vector<u32> shellGroups; // as last written into the occurrence table
    render::SceneTies ties;
    wgpu::Texture offscreen;
    wgpu::BindGroup sceneGroup, cullGroup, surfaceGroup, edgeGroup, sheetGroup, resolveGroup;
    wgpu::BindGroup capGroup; // the surface group's slots, with the section's counts
    wgpu::BindGroup occlusionGroup, compositeGroup;

    // A focused item's detail view (ADR 0022 #7): targets for its size, swapped in for the view's
    // while its frame is drawn, made for the first frame that has one and let go with the first
    // that doesn't; its finished frame; and what copies that into the view's.
    struct Sized {
        u32 width = 0, height = 0;
        wgpu::Texture color, ids, depthCopy, ink, tags, depth, shadowMask, occlusionTexture, accum;
        wgpu::Texture parityLow, parityHigh, parityMesh, offscreen;
        wgpu::BindGroup sheetGroup, resolveGroup, capGroup, occlusionGroup, compositeGroup;
    };
    Sized detailSized;
    wgpu::Texture detailColor;
    wgpu::ShaderModule detailModule;
    wgpu::RenderPipeline detailCopy;
    wgpu::Buffer detailUniforms, detailUnread; // the latter for the group's quads, which it skips
    wgpu::BindGroup detailGroup;

    void swapSized(Sized& other) {
        using std::swap;
        swap(width, other.width);
        swap(height, other.height);
        swap(color, other.color);
        swap(ids, other.ids);
        swap(depthCopy, other.depthCopy);
        swap(ink, other.ink);
        swap(tags, other.tags);
        swap(depth, other.depth);
        swap(shadowMask, other.shadowMask);
        swap(occlusionTexture, other.occlusionTexture);
        swap(accum, other.accum);
        swap(parityLow, other.parityLow);
        swap(parityHigh, other.parityHigh);
        swap(parityMesh, other.parityMesh);
        swap(offscreen, other.offscreen);
        swap(sheetGroup, other.sheetGroup);
        swap(resolveGroup, other.resolveGroup);
        swap(capGroup, other.capGroup);
        swap(occlusionGroup, other.occlusionGroup);
        swap(compositeGroup, other.compositeGroup);
    }

    wgpu::Buffer buffer(u64 size, wgpu::BufferUsage usage, const char* label) {
        wgpu::BufferDescriptor descriptor{};
        descriptor.label = label;
        descriptor.size = std::max<u64>((size + 15) & ~u64(15), 16);
        descriptor.usage = usage;
        return device.CreateBuffer(&descriptor);
    }

    wgpu::Texture texture(u32 w, u32 h, Format format, wgpu::TextureUsage usage,
                          const char* label) {
        wgpu::TextureDescriptor descriptor{};
        descriptor.label = label;
        descriptor.size = {std::max(w, 1u), std::max(h, 1u), 1};
        descriptor.format = format;
        descriptor.usage = usage;
        return device.CreateTexture(&descriptor);
    }

    GEO_FOR_SIZE bool createModules() {
        const std::string common = wgsl::kCommon;
        cullModule = makeModule(device, common + wgsl::kCull, "cull");
        surfaceModule = makeModule(device, common + wgsl::kSurface, "surface");
        edgeModule = makeModule(device, common + wgsl::kEdges, "edges");
        sheetModule = makeModule(device, common + wgsl::kSheet, "sheet");
        postModule = makeModule(device, common + wgsl::kPost, "post");
        overlayModule = makeModule(device, common + wgsl::kOverlay, "overlay");
        return cullModule && surfaceModule && edgeModule && sheetModule && postModule &&
               overlayModule;
    }

    GEO_FOR_SIZE void createLayouts() {
        using B = wgpu::BufferBindingType;
        using TS = wgpu::TextureSampleType;
        const Stage geometryStages = Stage::Vertex | Stage::Compute;
        const Stage all = Stage::Vertex | Stage::Fragment | Stage::Compute;
        sceneLayout = makeLayout(
            device, {
                        bufferLayout(0, all, B::Uniform, true),
                        bufferLayout(1, all, B::Uniform),
                        bufferLayout(2, geometryStages, B::ReadOnlyStorage),
                        bufferLayout(3, geometryStages, B::ReadOnlyStorage),
                        bufferLayout(4, geometryStages, B::ReadOnlyStorage),
                        bufferLayout(5, geometryStages, B::ReadOnlyStorage),
                        bufferLayout(6, Stage::Vertex, B::ReadOnlyStorage),
                        // The vertex stage reads drawings' fields from it.
                        bufferLayout(7, Stage::Vertex | Stage::Fragment, B::ReadOnlyStorage),
                    });
        cullLayout = makeLayout(device, {
                                            bufferLayout(0, Stage::Compute, B::Uniform),
                                            bufferLayout(1, Stage::Compute, B::ReadOnlyStorage),
                                            bufferLayout(2, Stage::Compute, B::Storage),
                                            bufferLayout(3, Stage::Compute, B::Storage),
                                            bufferLayout(4, Stage::Compute, B::Storage),
                                        });
        surfaceLayout = makeLayout(device, {bufferLayout(0, Stage::Vertex, B::ReadOnlyStorage)});
        wgpu::BindGroupLayoutEntry frontDepths =
            textureLayout(2, Stage::Fragment, TS::UnfilterableFloat);
        peelLayout = makeLayout(device, {bufferLayout(0, Stage::Vertex, B::ReadOnlyStorage),
                                         textureLayout(1, Stage::Fragment, TS::Uint), frontDepths});
        edgeLayout = makeLayout(device, {bufferLayout(0, Stage::Vertex, B::ReadOnlyStorage)});
        capLayout = makeLayout(device, {bufferLayout(0, Stage::Vertex, B::ReadOnlyStorage),
                                        textureLayout(3, Stage::Fragment, TS::UnfilterableFloat),
                                        textureLayout(4, Stage::Fragment, TS::UnfilterableFloat),
                                        textureLayout(5, Stage::Fragment, TS::UnfilterableFloat)});
        wgpu::BindGroupLayoutEntry sampler{};
        sampler.binding = 1;
        sampler.visibility = Stage::Fragment;
        sampler.sampler.type = wgpu::SamplerBindingType::Filtering;
        sheetLayout = makeLayout(device, {textureLayout(0, Stage::Fragment, TS::Float), sampler});
        resolveLayout = makeLayout(device, {textureLayout(0, Stage::Fragment, TS::Float),
                                            textureLayout(1, Stage::Fragment, TS::Float),
                                            textureLayout(2, Stage::Fragment, TS::Uint)});
        wgpu::BindGroupLayoutEntry occlusionOut{};
        occlusionOut.binding = 5;
        occlusionOut.visibility = Stage::Compute;
        occlusionOut.storageTexture.access = wgpu::StorageTextureAccess::WriteOnly;
        occlusionOut.storageTexture.format = kOcclusionFormat;
        occlusionOut.storageTexture.viewDimension = wgpu::TextureViewDimension::e2D;
        occlusionLayout = makeLayout(
            device, {textureLayout(2, Stage::Compute, TS::Uint),
                     textureLayout(3, Stage::Compute, TS::UnfilterableFloat), occlusionOut});
        // The occlusion is read without filtering, so it can be a 32-bit float.
        compositeLayout =
            makeLayout(device, {
                                   textureLayout(0, Stage::Fragment, TS::Float),
                                   textureLayout(2, Stage::Fragment, TS::Uint),
                                   textureLayout(3, Stage::Fragment, TS::UnfilterableFloat),
                                   textureLayout(4, Stage::Fragment, TS::UnfilterableFloat),
                               });

        cullPipelineLayout = makePipelineLayout(device, {sceneLayout, cullLayout});
        surfacePipelineLayout = makePipelineLayout(device, {sceneLayout, surfaceLayout});
        peelPipelineLayout = makePipelineLayout(device, {sceneLayout, peelLayout});
        capPipelineLayout = makePipelineLayout(device, {sceneLayout, capLayout});
        edgePipelineLayout = makePipelineLayout(device, {sceneLayout, edgeLayout});
        sheetPipelineLayout = makePipelineLayout(device, {sceneLayout, sheetLayout});
        resolvePipelineLayout = makePipelineLayout(device, {sceneLayout, resolveLayout});
        occlusionPipelineLayout = makePipelineLayout(device, {sceneLayout, occlusionLayout});
        compositePipelineLayout = makePipelineLayout(device, {sceneLayout, compositeLayout});
        wgpu::BindGroupLayoutEntry atlasSampler{};
        atlasSampler.binding = 3;
        atlasSampler.visibility = Stage::Fragment;
        atlasSampler.sampler.type = wgpu::SamplerBindingType::Filtering;
        overlayLayout =
            makeLayout(device, {
                                   bufferLayout(0, Stage::Vertex | Stage::Fragment, B::Uniform),
                                   bufferLayout(1, Stage::Vertex, B::ReadOnlyStorage),
                                   textureLayout(2, Stage::Fragment, TS::Float),
                                   atlasSampler,
                               });
        overlayPipelineLayout = makePipelineLayout(device, {sceneLayout, overlayLayout});

        wgpu::SamplerDescriptor linear{};
        linear.magFilter = wgpu::FilterMode::Linear;
        linear.minFilter = wgpu::FilterMode::Linear;
        linearClamp = device.CreateSampler(&linear);
    }

    wgpu::ComputePipeline computePipeline(const wgpu::ShaderModule& module, const char* entry,
                                          const wgpu::PipelineLayout& layout,
                                          std::vector<wgpu::ConstantEntry> constants = {}) {
        wgpu::ComputePipelineDescriptor descriptor{};
        descriptor.label = entry;
        descriptor.layout = layout;
        descriptor.compute.module = module;
        descriptor.compute.entryPoint = entry;
        descriptor.compute.constantCount = constants.size();
        descriptor.compute.constants = constants.data();
        return device.CreateComputePipeline(&descriptor);
    }

    GEO_FOR_SIZE void createFixedPipelines() {
        countSurfaces = computePipeline(cullModule, "countSurfaces", cullPipelineLayout);
        scanSurfaces = computePipeline(cullModule, "scanSurfaces", cullPipelineLayout);
        writeSurfaces = computePipeline(cullModule, "writeSurfaces", cullPipelineLayout);
        chunkDraws = computePipeline(cullModule, "chunkDraws", cullPipelineLayout);
        cullEdges = computePipeline(cullModule, "cullEdges", cullPipelineLayout);
        occlusion = computePipeline(postModule, "ambientOcclusion", occlusionPipelineLayout);

        // The sheet only where nothing was drawn: at the far plane, depth 0 with reversed depth.
        wgpu::DepthStencilState farOnly{};
        farOnly.format = kDepthFormat;
        farOnly.depthWriteEnabled = wgpu::OptionalBool::False;
        farOnly.depthCompare = wgpu::CompareFunction::GreaterEqual;
        std::array<wgpu::ColorTargetState, 5> targets = mainTargets();
        for (u32 t = 1; t < 5; ++t) {
            targets[t].writeMask = wgpu::ColorWriteMask::None;
        }
        sheet = screenPipeline(sheetModule, "sheetFragment", sheetPipelineLayout, targets.data(), 5,
                               &farOnly, "sheet");

        // Each sample joins the accumulated colour as a running mean: the n-th of them, from 1,
        // weighs 1/n against what is there, so the samples can arrive in one frame or several.
        wgpu::BlendState share{};
        share.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::Constant,
                       wgpu::BlendFactor::OneMinusConstant};
        share.alpha = share.color;
        wgpu::ColorTargetState accumTarget{};
        accumTarget.format = kAccumFormat;
        accumTarget.blend = &share;
        resolve = screenPipeline(postModule, "resolveFragment", resolvePipelineLayout, &accumTarget,
                                 1, nullptr, "resolve");

        wgpu::ColorTargetState output{};
        output.format = outputFormat;
        for (const bool outlines : {false, true}) {
            for (const bool quiet : {false, true}) {
                const wgpu::ConstantEntry entries[] = {constant("kOutlines", outlines),
                                                       constant("kQuiet", quiet)};
                composite[outlines][quiet] = screenPipeline(
                    postModule, "compositeFragment", compositePipelineLayout, &output, 1, nullptr,
                    outlines ? "composite" : "composite without outlines", entries);
            }
        }

        // The overlay takes away the ink beneath it, by its alpha; the cube writes pick ids and
        // clears the tags of what is behind it, and the scale bar's quads blend.
        wgpu::BlendState clearsInk{};
        clearsInk.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::Zero,
                           wgpu::BlendFactor::OneMinusSrcAlpha};
        clearsInk.alpha = clearsInk.color;
        wgpu::BlendState alphaBlend{};
        alphaBlend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::SrcAlpha,
                            wgpu::BlendFactor::OneMinusSrcAlpha};
        alphaBlend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One,
                            wgpu::BlendFactor::OneMinusSrcAlpha};
        wgpu::DepthStencilState always{};
        always.format = kDepthFormat;
        always.depthWriteEnabled = wgpu::OptionalBool::False;
        always.depthCompare = wgpu::CompareFunction::Always;
        std::array<wgpu::ColorTargetState, 5> cubeTargets = mainTargets();
        cubeTargets[3].writeMask = wgpu::ColorWriteMask::All;
        cubeTargets[3].blend = &clearsInk;
        cubeTargets[4].writeMask = wgpu::ColorWriteMask::Red | wgpu::ColorWriteMask::Green;
        cube = overlayPipeline("cubeVertex", "cubeFragment", cubeTargets.data(), &always);
        std::array<wgpu::ColorTargetState, 5> quadTargets = mainTargets();
        quadTargets[0].blend = &alphaBlend;
        quadTargets[1].writeMask = wgpu::ColorWriteMask::None;
        quadTargets[2].writeMask = wgpu::ColorWriteMask::None;
        quadTargets[3].writeMask = wgpu::ColorWriteMask::All;
        quadTargets[3].blend = &clearsInk;
        quad = overlayPipeline("quadVertex", "quadFragment", quadTargets.data(), &always);
    }

    // Marks where hidden only blend, so the model's ink prints over them; where seen they take the
    // ink beneath away and write their item's pick id, but no depth, which would draw outlines and
    // folds along them.
    GEO_FOR_SIZE bool createMarkPipelines() {
        markModule = makeModule(device, std::string(wgsl::kCommon) + wgsl::kAnnotate, "annotate");
        if (!markModule) {
            return false;
        }
        wgpu::BlendState clearsInk{};
        clearsInk.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::Zero,
                           wgpu::BlendFactor::OneMinusSrcAlpha};
        clearsInk.alpha = clearsInk.color;
        wgpu::BlendState alphaBlend{};
        alphaBlend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::SrcAlpha,
                            wgpu::BlendFactor::OneMinusSrcAlpha};
        alphaBlend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One,
                            wgpu::BlendFactor::OneMinusSrcAlpha};
        for (const bool hidden : {false, true}) {
            std::array<wgpu::ColorTargetState, 5> targets = mainTargets();
            targets[0].blend = &alphaBlend;
            targets[1].writeMask = hidden ? wgpu::ColorWriteMask::None : wgpu::ColorWriteMask::All;
            targets[2].writeMask = wgpu::ColorWriteMask::None;
            if (!hidden) {
                targets[3].writeMask = wgpu::ColorWriteMask::All;
                targets[3].blend = &clearsInk;
            }
            wgpu::DepthStencilState against{}; // the scene's depth, not written
            against.format = kDepthFormat;
            against.depthWriteEnabled = wgpu::OptionalBool::False;
            against.depthCompare =
                hidden ? wgpu::CompareFunction::Less : wgpu::CompareFunction::Greater;
            for (const bool section : {false, true}) {
                const std::array<wgpu::ConstantEntry, 2> constants = {
                    constant("kHiddenPass", hidden ? 1.0 : 0.0),
                    constant("kSection", section ? 1.0 : 0.0)};
                wgpu::FragmentState fragment{};
                fragment.module = markModule;
                fragment.entryPoint = "markFragment";
                fragment.constantCount = constants.size();
                fragment.constants = constants.data();
                fragment.targetCount = 5;
                fragment.targets = targets.data();
                wgpu::RenderPipelineDescriptor descriptor{};
                descriptor.label = hidden ? "marks where hidden" : "marks where seen";
                descriptor.layout = edgePipelineLayout; // a storage buffer for the vertex stage
                descriptor.vertex.module = markModule;
                descriptor.vertex.entryPoint = "markVertex";
                descriptor.vertex.constantCount = constants.size();
                descriptor.vertex.constants = constants.data();
                descriptor.primitive.topology = wgpu::PrimitiveTopology::TriangleStrip;
                descriptor.depthStencil = &against;
                descriptor.fragment = &fragment;
                markPipelines[hidden][section] = device.CreateRenderPipeline(&descriptor);
                if (!markPipelines[hidden][section]) {
                    return false;
                }
            }
        }
        // Marks on the view over the composited frame, premultiplied, nothing else attached.
        wgpu::BlendState over{};
        over.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One,
                      wgpu::BlendFactor::OneMinusSrcAlpha};
        over.alpha = over.color;
        wgpu::ColorTargetState target{};
        target.format = outputFormat;
        target.blend = &over;
        const std::array<wgpu::ConstantEntry, 1> constants = {constant("kOverPass", 1.0)};
        wgpu::FragmentState fragment{};
        fragment.module = markModule;
        fragment.entryPoint = "markOverFragment";
        fragment.targetCount = 1;
        fragment.targets = &target;
        wgpu::RenderPipelineDescriptor descriptor{};
        descriptor.label = "marks on the view";
        descriptor.layout = edgePipelineLayout;
        descriptor.vertex.module = markModule;
        descriptor.vertex.entryPoint = "markVertex";
        descriptor.vertex.constantCount = constants.size();
        descriptor.vertex.constants = constants.data();
        descriptor.primitive.topology = wgpu::PrimitiveTopology::TriangleStrip;
        descriptor.fragment = &fragment;
        markOverPipeline = device.CreateRenderPipeline(&descriptor);
        return bool(markOverPipeline);
    }

    // Triangle mode's module, pipelines and buffers, made the first time it is used.
    GEO_FOR_SIZE bool makeTriangleTools() {
        if (triangleModule) {
            return true;
        }
        using B = wgpu::BufferBindingType;
        wgpu::ShaderModule module =
            makeModule(device, std::string(wgsl::kCommon) + wgsl::kTriangles, "triangles");
        if (!module) {
            return false;
        }
        triangleQueryLayout = makeLayout(device, {
                                                     bufferLayout(0, Stage::Compute, B::Uniform),
                                                     bufferLayout(1, Stage::Compute, B::Storage),
                                                     bufferLayout(2, Stage::Compute, B::Storage),
                                                     bufferLayout(3, Stage::Compute, B::Storage),
                                                 });
        triangleMarksLayout =
            makeLayout(device, {bufferLayout(4, Stage::Vertex, B::ReadOnlyStorage)});
        const wgpu::PipelineLayout queryLayout =
            makePipelineLayout(device, {sceneLayout, triangleQueryLayout});
        const wgpu::PipelineLayout marksLayout =
            makePipelineLayout(device, {sceneLayout, triangleMarksLayout});
        triangleTest = computePipeline(module, "triangleTest", queryLayout);
        triangleChoose = computePipeline(module, "triangleChoose", queryLayout);
        triangleFinish = computePipeline(module, "triangleFinish", queryLayout);

        // Colour only, blended, against the scene's depth without writing it: ids, outlines and
        // occlusion are the model's.
        wgpu::BlendState alphaBlend{};
        alphaBlend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::SrcAlpha,
                            wgpu::BlendFactor::OneMinusSrcAlpha};
        alphaBlend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One,
                            wgpu::BlendFactor::OneMinusSrcAlpha};
        std::array<wgpu::ColorTargetState, 5> targets = mainTargets();
        targets[0].blend = &alphaBlend;
        for (u32 t = 1; t < 5; ++t) {
            targets[t].writeMask = wgpu::ColorWriteMask::None;
        }
        wgpu::DepthStencilState against{};
        against.format = kDepthFormat;
        against.depthWriteEnabled = wgpu::OptionalBool::False;
        against.depthCompare = wgpu::CompareFunction::Greater; // reversed depth
        for (const bool section : {false, true}) {
            const std::array<wgpu::ConstantEntry, 1> constants = {
                constant("kSection", section ? 1.0 : 0.0)};
            wgpu::FragmentState fragment{};
            fragment.module = module;
            fragment.entryPoint = "triangleMarkFragment";
            fragment.constantCount = constants.size();
            fragment.constants = constants.data();
            fragment.targetCount = 5;
            fragment.targets = targets.data();
            wgpu::RenderPipelineDescriptor descriptor{};
            descriptor.label = "triangle marks";
            descriptor.layout = marksLayout;
            descriptor.vertex.module = module;
            descriptor.vertex.entryPoint = "triangleMarkVertex";
            descriptor.vertex.constantCount = constants.size();
            descriptor.vertex.constants = constants.data();
            descriptor.primitive.topology = wgpu::PrimitiveTopology::TriangleList;
            descriptor.depthStencil = &against;
            descriptor.fragment = &fragment;
            triangleMarkPipelines[section] = device.CreateRenderPipeline(&descriptor);
        }
        if (!triangleTest || !triangleChoose || !triangleFinish || !triangleMarkPipelines[0] ||
            !triangleMarkPipelines[1]) {
            return false;
        }
        triangleQueryBuffer = buffer(sizeof(TriangleQuery), U::Uniform | U::CopyDst, "query");
        triangleAnswerBuffer =
            buffer(sizeof(TriangleAnswer), U::Storage | U::CopyDst | U::CopySrc, "answer");
        hoverMark = buffer(sizeof(TriangleMark), U::Storage | U::CopyDst, "hover mark");
        hoverMarkGroup = makeGroup(device, triangleMarksLayout, {bufferEntry(4, hoverMark)});
        triangleModule = module;
        return true;
    }

    // Runs the ray test asked for, before the frame's passes, which draw what it finds as hovered.
    void encodeTriangleQuery(const wgpu::CommandEncoder& encoder) {
        queriedThisFrame = false;
        if (!triangleQuery || triangleQuery->meshletCount == 0 || !definitions ||
            !makeTriangleTools()) {
            return;
        }
        const TriangleQuery& query = *triangleQuery;
        const u64 scratchBytes = u64(query.meshletCount) * 8;
        if (!triangleScratch || triangleScratch.GetSize() < scratchBytes) {
            triangleScratch =
                buffer(std::max<u64>(std::bit_ceil(scratchBytes), 4096), U::Storage, "scratch");
            triangleQueryGroup = nullptr;
        }
        if (!triangleQueryGroup) {
            triangleQueryGroup = makeGroup(
                device, triangleQueryLayout,
                {bufferEntry(0, triangleQueryBuffer), bufferEntry(1, triangleAnswerBuffer),
                 bufferEntry(2, triangleScratch), bufferEntry(3, hoverMark)});
        }
        TriangleAnswer start{};
        start.best = ~0u;
        start.winner = ~0u;
        start.serial = query.serial;
        queue.WriteBuffer(triangleQueryBuffer, 0, &query, sizeof(query));
        queue.WriteBuffer(triangleAnswerBuffer, 0, &start, sizeof(start));
        wgpu::ComputePassEncoder pass = encoder.BeginComputePass();
        const u32 offset = u32(kViewSlot * kUniformStride);
        pass.SetBindGroup(0, sceneGroup, 1, &offset);
        pass.SetBindGroup(1, triangleQueryGroup);
        const u32 groups = (query.meshletCount + TRIANGLE_QUERY_GROUP - 1) / TRIANGLE_QUERY_GROUP;
        for (const wgpu::ComputePipeline* stage :
             {&triangleTest, &triangleChoose, &triangleFinish}) {
            pass.SetPipeline(*stage);
            pass.DispatchWorkgroups(groups);
        }
        pass.End();
        triangleQueryRun = query;
        queriedThisFrame = true;
        hoverWritten = true;
    }

    // The selected triangles, then the hovered one, over the opaque surfaces and ghosts.
    void encodeTriangleMarks(const wgpu::RenderPassEncoder& pass, bool section) {
        const bool hover = triangleHover && hoverWritten;
        if ((!hover && selectedMarkCount == 0) || !triangleModule || surfaceInstances == 0) {
            return;
        }
        pass.SetPipeline(triangleMarkPipelines[section]);
        if (selectedMarkCount != 0) {
            pass.SetBindGroup(1, selectedMarkGroup);
            pass.Draw(21, selectedMarkCount);
        }
        if (hover) {
            pass.SetBindGroup(1, hoverMarkGroup);
            pass.Draw(21, 1);
        }
    }

    // Labels blend premultiplied over the composited frame, nothing else attached.
    GEO_FOR_SIZE bool createLabelPipelines() {
        labelModule = makeModule(device, wgsl::kLabels, "labels");
        if (!labelModule) {
            return false;
        }
        wgpu::BlendState over{};
        over.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One,
                      wgpu::BlendFactor::OneMinusSrcAlpha};
        over.alpha = over.color;
        wgpu::ColorTargetState target{};
        target.format = outputFormat;
        target.blend = &over;
        for (const bool inked : {false, true}) {
            const wgpu::ConstantEntry constants[] = {constant("kLabelInk", inked ? 1.0 : 0.0)};
            wgpu::FragmentState fragment{};
            fragment.module = labelModule;
            fragment.entryPoint = "labelFragment";
            fragment.constantCount = 1;
            fragment.constants = constants;
            fragment.targetCount = 1;
            fragment.targets = &target;
            wgpu::RenderPipelineDescriptor descriptor{};
            descriptor.label = inked ? "label ink" : "label halos";
            descriptor.layout = overlayPipelineLayout; // the scene's group, then the labels'
            descriptor.vertex.module = labelModule;
            descriptor.vertex.entryPoint = "labelVertex";
            descriptor.vertex.constantCount = 1;
            descriptor.vertex.constants = constants;
            descriptor.primitive.topology = wgpu::PrimitiveTopology::TriangleStrip;
            descriptor.fragment = &fragment;
            labelPipelines[inked] = device.CreateRenderPipeline(&descriptor);
            if (!labelPipelines[inked]) {
                return false;
            }
        }
        return true;
    }

    // Labels over the composited frame, in its pass: every glyph's halo, then every glyph's ink.
    void encodeLabels(wgpu::RenderPassEncoder& pass, u32 targetWidth, u32 targetHeight) {
        if (labelCount == 0 || !labelGroup) {
            return;
        }
        const LabelUniforms u = render::labelUniforms(targetWidth, targetHeight, labelCount);
        queue.WriteBuffer(labelUniforms, 0, &u, sizeof(u));
        pass.SetBindGroup(1, labelGroup);
        for (const bool inked : {false, true}) {
            pass.SetPipeline(labelPipelines[inked]);
            pass.Draw(4, labelCount);
        }
    }

    void makeLabelGroup() {
        wgpu::BindGroupEntry sampler{};
        sampler.binding = 3;
        sampler.sampler = linearClamp;
        labelGroup = labelAtlas && labelBuffer
                         ? makeGroup(device, overlayLayout,
                                     {bufferEntry(0, labelUniforms), bufferEntry(1, labelBuffer),
                                      textureEntry(2, labelAtlas), sampler})
                         : nullptr;
    }

    wgpu::RenderPipeline overlayPipeline(const char* vertex, const char* fragment,
                                         const wgpu::ColorTargetState* targets,
                                         const wgpu::DepthStencilState* depthState) {
        wgpu::FragmentState fragmentState{};
        fragmentState.module = overlayModule;
        fragmentState.entryPoint = fragment;
        fragmentState.targetCount = 5;
        fragmentState.targets = targets;
        wgpu::RenderPipelineDescriptor descriptor{};
        descriptor.label = vertex;
        descriptor.layout = overlayPipelineLayout;
        descriptor.vertex.module = overlayModule;
        descriptor.vertex.entryPoint = vertex;
        descriptor.primitive.topology = wgpu::PrimitiveTopology::TriangleList;
        descriptor.depthStencil = depthState;
        descriptor.fragment = &fragmentState;
        return device.CreateRenderPipeline(&descriptor);
    }

    wgpu::RenderPipeline screenPipeline(const wgpu::ShaderModule& module, const char* entry,
                                        const wgpu::PipelineLayout& layout,
                                        const wgpu::ColorTargetState* targets, u32 targetCount,
                                        const wgpu::DepthStencilState* depthState,
                                        const char* label,
                                        std::span<const wgpu::ConstantEntry> constants = {}) {
        wgpu::FragmentState fragment{};
        fragment.module = module;
        fragment.entryPoint = entry;
        fragment.constantCount = constants.size();
        fragment.constants = constants.data();
        fragment.targetCount = targetCount;
        fragment.targets = targets;
        wgpu::RenderPipelineDescriptor descriptor{};
        descriptor.label = label;
        descriptor.layout = layout;
        descriptor.vertex.module = module;
        descriptor.vertex.entryPoint = "screenVertex";
        descriptor.primitive.topology = wgpu::PrimitiveTopology::TriangleList;
        descriptor.depthStencil = depthState;
        descriptor.fragment = &fragment;
        return device.CreateRenderPipeline(&descriptor);
    }

    // The main pass's targets, as every pipeline drawn in it must declare them, in Metal's order:
    // colour, pick id, depth at the pixel's centre, edge ink and body tags, each written or not
    // as a pipeline chooses.
    static std::array<wgpu::ColorTargetState, 5> mainTargets() {
        std::array<wgpu::ColorTargetState, 5> targets{};
        targets[0].format = kColorFormat;
        targets[1].format = kIdFormat;
        targets[2].format = kDepthCopyFormat;
        targets[3].format = kInkFormat;
        targets[3].writeMask = wgpu::ColorWriteMask::None;
        targets[4].format = kTagFormat;
        targets[4].writeMask = wgpu::ColorWriteMask::None;
        return targets;
    }

    // A surface or edge pipeline, made the first time it is drawn with. A surface's reads the
    // lists' indices as they are written now.
    const wgpu::RenderPipeline& pipeline(PipelineKey key) {
        key.corners = key.kind != Kind::Edges && cornered;
        key.lines = key.lines && key.corners;
        const auto found = pipelines.find(key.bits());
        if (found != pipelines.end()) {
            return found->second;
        }
        return pipelines.emplace(key.bits(), makePipeline(key)).first->second;
    }

    wgpu::RenderPipeline makePipeline(const PipelineKey& key) {
        using CW = wgpu::ColorWriteMask;
        const bool edges = key.kind == Kind::Edges;
        // Each stage is given only the constants it reads: Safari fails to build a stage given one
        // it does not.
        u32 layer = 0;
        if (key.kind == Kind::ShellBack) {
            layer = 1;
        } else if (key.kind == Kind::ShellDepth) {
            layer = 2;
        } else if (key.kind == Kind::ShellFront) {
            layer = 3;
        }
        std::vector<wgpu::ConstantEntry> vertexConstants, fragmentConstants;
        if (edges) {
            vertexConstants = {constant("kGhostLinePass", key.ghostLines)};
            fragmentConstants = {constant("kGhostLinePass", key.ghostLines),
                                 constant("kSection", key.section)};
        } else {
            vertexConstants = {constant("kGhostPass", key.kind == Kind::Ghost),
                               constant("kFadedPass", key.faded),
                               constant("kShadowPass", key.kind == Kind::Shadow),
                               constant("kOccurrenceIds", key.kind == Kind::Classify),
                               constant("kShellLayer", layer),
                               constant("kHoldsForLines", key.kind == Kind::Solid),
                               constant("kSection", key.section)};
            if (!key.lines) {
                vertexConstants.push_back(constant("kCorners", key.corners));
            }
            if (key.kind == Kind::Shadow || key.kind == Kind::ShellDepth ||
                key.kind == Kind::Parity) {
                fragmentConstants = {constant("kSection", key.section)};
            } else if (key.kind == Kind::Classify) {
                fragmentConstants = {constant("kPeel", key.peel)};
            } else {
                fragmentConstants = {
                    constant("kGhostPass", key.kind == Kind::Ghost),
                    constant("kFadedPass", key.faded), constant("kPhysical", key.physical),
                    constant("kSection", key.section), constant("kShellLayer", layer)};
            }
        }

        wgpu::BlendState alphaBlend{};
        alphaBlend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::SrcAlpha,
                            wgpu::BlendFactor::OneMinusSrcAlpha};
        alphaBlend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One,
                            wgpu::BlendFactor::OneMinusSrcAlpha};
        wgpu::BlendState add{};
        add.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One, wgpu::BlendFactor::One};
        add.alpha = add.color;
        wgpu::BlendState keepLarger{};
        keepLarger.color = {wgpu::BlendOperation::Max, wgpu::BlendFactor::One,
                            wgpu::BlendFactor::One};
        keepLarger.alpha = keepLarger.color;

        std::array<wgpu::ColorTargetState, 5> targets = mainTargets();
        std::array<wgpu::ColorTargetState, 3> classifyTargets{};
        std::array<wgpu::ColorTargetState, 3> parityTargets{};
        wgpu::ColorTargetState shadowTarget{};
        shadowTarget.format = kShadowFormat;
        const char* fragmentEntry = edges       ? "edgeFragment"
                                    : key.lines ? "linedFragment"
                                                : "surfaceFragment";
        u32 targetCount = 5;
        const wgpu::ColorTargetState* targetList = targets.data();

        wgpu::DepthStencilState depthTest{};
        depthTest.format = kDepthFormat;
        depthTest.depthWriteEnabled = wgpu::OptionalBool::True;
        depthTest.depthCompare = wgpu::CompareFunction::Greater;
        const wgpu::DepthStencilState* depthState = &depthTest;
        wgpu::CullMode cull = key.closed ? wgpu::CullMode::Back : wgpu::CullMode::None;

        switch (key.kind) {
        case Kind::Solid:
            targets[4].writeMask = CW::Red;
            // Back faces seen through a cut are its caps.
            cull = key.closed && !key.section ? wgpu::CullMode::Back : wgpu::CullMode::None;
            break;
        case Kind::Ghost:
            targets[0].blend = &alphaBlend;
            targets[1].writeMask = key.pickable ? CW::All : CW::None;
            targets[2].writeMask = key.pickable ? CW::All : CW::None;
            targets[4].writeMask = CW::Green;
            depthTest.depthWriteEnabled = wgpu::OptionalBool::False;
            cull = key.closed && !key.section ? wgpu::CullMode::Back : wgpu::CullMode::None;
            break;
        case Kind::ShellBack:
            cull = wgpu::CullMode::Front;
            break;
        case Kind::ShellDepth:
            targets[0].writeMask = CW::None;
            targets[1].writeMask = CW::None;
            targets[2].writeMask = CW::None;
            fragmentEntry = "depthFragment";
            break;
        case Kind::ShellFront:
            // Blended once, at the depth the shell's nearest front faces left.
            targets[0].blend = &alphaBlend;
            targets[1].writeMask = CW::None;
            targets[2].writeMask = CW::None;
            targets[4].writeMask = CW::Green;
            depthTest.depthWriteEnabled = wgpu::OptionalBool::False;
            depthTest.depthCompare = wgpu::CompareFunction::Equal;
            break;
        case Kind::Shadow:
            fragmentEntry = "shadowFragment";
            targetList = &shadowTarget;
            targetCount = 1;
            depthState = nullptr;
            cull = wgpu::CullMode::None;
            break;
        case Kind::Edges:
            targets[0].writeMask = CW::None;
            targets[1].writeMask = CW::None;
            targets[2].writeMask = CW::None;
            targets[3].writeMask = CW::All;
            targets[3].blend = &keepLarger;
            depthTest.depthWriteEnabled = wgpu::OptionalBool::False;
            cull = wgpu::CullMode::None;
            break;
        case Kind::Parity:
            // Every closed surface behind the cut, whatever its depth, counted by bit of its tag:
            // the parts' in two targets, and annotation meshes', when the scene has any, in a
            // third.
            for (wgpu::ColorTargetState& target : parityTargets) {
                target.format = kParityFormat;
                target.blend = &add;
            }
            parityTargets[2].format = kMeshParityFormat;
            targetList = parityTargets.data();
            targetCount = key.meshes ? 3 : 2;
            fragmentEntry = key.meshes ? "parityFragment" : "parityPartsFragment";
            depthState = nullptr;
            cull = wgpu::CullMode::None;
            break;
        case Kind::Cap:
            // Back faces only: a cap is where the view ray leaves the part the cut lies in.
            targets[4].writeMask = CW::Red;
            fragmentEntry = "capFragment";
            cull = wgpu::CullMode::Front;
            break;
        case Kind::Classify:
            // Ids and the depth copy only, into targets of the classifying views' own.
            classifyTargets[0].format = Format::Undefined;
            classifyTargets[1].format = kIdFormat;
            classifyTargets[2].format = kDepthCopyFormat;
            targetList = classifyTargets.data();
            targetCount = 3;
            fragmentEntry = "classifyFragment";
            break;
        }

        wgpu::FragmentState fragment{};
        fragment.module = edges ? edgeModule : surfaceModule;
        fragment.entryPoint = fragmentEntry;
        fragment.targetCount = targetCount;
        fragment.targets = targetList;
        fragment.constantCount = fragmentConstants.size();
        fragment.constants = fragmentConstants.data();
        wgpu::RenderPipelineDescriptor descriptor{};
        // The classifying passes share the peel's layout: its fragment stage names the front's
        // textures, peeling or not.
        descriptor.layout = edges                        ? edgePipelineLayout
                            : key.kind == Kind::Classify ? peelPipelineLayout
                            : key.kind == Kind::Cap      ? capPipelineLayout
                                                         : surfacePipelineLayout;
        descriptor.vertex.module = fragment.module;
        descriptor.vertex.entryPoint = edges       ? "edgeVertex"
                                       : key.lines ? "linedVertex"
                                                   : "surfaceVertex";
        descriptor.vertex.constantCount = vertexConstants.size();
        descriptor.vertex.constants = vertexConstants.data();
        descriptor.primitive.topology = wgpu::PrimitiveTopology::TriangleList;
        descriptor.primitive.frontFace = wgpu::FrontFace::CCW;
        descriptor.primitive.cullMode = cull;
        descriptor.depthStencil = depthState;
        descriptor.fragment = &fragment;
        return device.CreateRenderPipeline(&descriptor);
    }

    // ---- Geometry arena ----------------------------------------------------------------------

    // Room for `size` more bytes, growing the buffer on the GPU if needed. False if the GPU
    // cannot bind that much.
    bool ensureCapacity(u64 needed) {
        const u64 capacity = geometry ? geometry.GetSize() : 0;
        if (needed <= capacity) {
            return true;
        }
        const u64 limit = limits.maxStorageBufferBindingSize;
        if (needed > limit) {
            std::fprintf(stderr, "The scene's geometry is larger than the GPU can bind.\n");
            return false;
        }
        const u64 grown = std::min(limit, std::max(needed, capacity + capacity / 2));
        wgpu::Buffer larger = buffer(grown, U::Storage | U::CopyDst | U::CopySrc, "geometry");
        if (geometry && arena->end != 0) {
            // Writes already queued land in the old buffer before this copy runs.
            wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
            encoder.CopyBufferToBuffer(geometry, 0, larger, 0, (arena->end + 3) & ~u64(3));
            const wgpu::CommandBuffer commands = encoder.Finish();
            queue.Submit(1, &commands);
        }
        geometry = larger;
        sceneGroup = nullptr;
        return true;
    }

    std::shared_ptr<GpuPlacement> allocate(u64 size) {
        size = (size + 255) & ~u64(255);
        auto placement = std::make_shared<GpuPlacement>();
        placement->arena = arena;
        placement->placedBy = arena.get();
        placement->size = size;
        for (auto at = arena->free.begin(); at != arena->free.end(); ++at) {
            if (at->second >= size) {
                placement->offset = at->first;
                at->first += size;
                at->second -= size;
                if (at->second == 0) {
                    arena->free.erase(at);
                }
                return placement;
            }
        }
        if (!ensureCapacity(arena->end + size)) {
            placement->arena.reset();
            return nullptr;
        }
        placement->offset = arena->end;
        arena->end += size;
        return placement;
    }

    void write(GpuPlacement& p, u64 offset, std::span<const u8> bytes) {
        GEO_ASSERT(offset == p.written + p.tailSize);
        if (offset + bytes.size() > p.size) {
            return;
        }
        if (p.tailSize != 0) {
            const usize take = std::min<usize>(4 - p.tailSize, bytes.size());
            std::memcpy(p.tail.data() + p.tailSize, bytes.data(), take);
            p.tailSize += u32(take);
            bytes = bytes.subspan(take);
            if (p.tailSize < 4) {
                return;
            }
            queue.WriteBuffer(geometry, p.offset + p.written, p.tail.data(), 4);
            p.written += 4;
            p.tailSize = 0;
        }
        const usize whole = bytes.size() & ~usize(3);
        if (whole != 0) {
            queue.WriteBuffer(geometry, p.offset + p.written, bytes.data(), whole);
            p.written += whole;
        }
        p.tailSize = u32(bytes.size() - whole);
        std::memcpy(p.tail.data(), bytes.data() + whole, p.tailSize);
    }

    // Where a segment's bytes are in the geometry buffer: its own placement if it was streamed
    // here, or an upload made the first time it is seen. Null if neither can be had.
    const GpuPlacement* placementOf(const std::shared_ptr<scene::Segment>& segment) {
        if (const scene::Placement* placed = segment->placement()) {
            return placed->owner() == arena.get() ? static_cast<const GpuPlacement*>(placed)
                                                  : nullptr;
        }
        const auto found = uploads.find(segment.get());
        if (found != uploads.end() && found->second.segment.lock() == segment) {
            return found->second.placement.get();
        }
        if (segment->data() == nullptr) {
            return nullptr;
        }
        std::shared_ptr<GpuPlacement> placement = allocate(segment->gpuSize());
        if (!placement) {
            return nullptr;
        }
        queue.WriteBuffer(geometry, placement->offset, segment->data(), segment->gpuSize());
        uploads[segment.get()] = {segment, placement};
        return placement.get();
    }

    // ---- Tables -----------------------------------------------------------------------------

    void syncScene(const scene::Scene& scene) {
        // Segments new to the renderer that are uploaded from memory get room made for them all at
        // once, rather than the buffer growing, and being copied, one segment at a time.
        u64 uploading = 0;
        for (u32 d = 0; d < scene.documentCount(); ++d) {
            for (const std::shared_ptr<scene::Segment>& segment : scene.document(d).segments()) {
                const auto found = uploads.find(segment.get());
                if (segment->placement() == nullptr && segment->data() != nullptr &&
                    (found == uploads.end() || found->second.segment.lock() != segment)) {
                    uploading += (segment->gpuSize() + 255) & ~u64(255);
                }
            }
        }
        if (uploading != 0) {
            ensureCapacity(arena->end + uploading);
        }
        // Each segment's bytes are placed once, so a definition is found by word offsets.
        std::unordered_map<const scene::Segment*, u64> wordBase;
        for (u32 d = 0; d < scene.documentCount(); ++d) {
            for (const std::shared_ptr<scene::Segment>& segment : scene.document(d).segments()) {
                if (const GpuPlacement* placement = placementOf(segment)) {
                    wordBase.emplace(segment.get(), placement->offset / 4);
                }
            }
        }
        // Uploads of segments the scene no longer holds free their ranges.
        std::erase_if(uploads, [&](const auto& entry) { return !wordBase.contains(entry.first); });
        if (!geometry) {
            ensureCapacity(16);
        }

        std::vector<GpuDefinitionW> gpuDefinitions;
        std::vector<GpuOccurrence> gpuOccurrences;
        std::vector<std::array<u32, 2>> surfaceList, edgeList;
        const std::span<const u32> tied = ties.update(scene);
        occurrenceInfo.clear();
        u32 definitionBase = 0, idBase = 0;
        triangles = 0;
        edgeSegments = 0;
        annotationMeshes = false;
        for (u32 d = 0; d < scene.documentCount(); ++d) {
            const scene::Document& document = scene.document(d);
            if (!document.hasModel()) {
                continue;
            }
            const format::SegmentView& model = document.model();
            for (u32 i = 0; i < model.definitionInfos.size(); ++i) {
                GpuDefinitionW out{};
                const format::DefinitionRecord* record = document.geometry(i);
                const scene::Segment* segment = document.geometrySegment(i);
                if (record != nullptr && wordBase.contains(segment)) {
                    const format::SegmentView& view = segment->view();
                    const u64 first = wordBase.at(segment);
                    // A record's word, from its section's place, whether or not it is in memory.
                    const auto wordOf = [&](format::SectionKind kind, u64 index, u64 stride) {
                        const u64 offset = view.offset(kind) + index * stride;
                        GEO_ASSERT(offset % 4 == 0);
                        return u32(first + offset / 4);
                    };
                    using K = format::SectionKind;
                    out.meshlets = wordOf(K::Meshlets, record->firstMeshlet, sizeof(Meshlet));
                    out.vertices = wordOf(K::Vertices, record->firstVertex, sizeof(PackedVertex));
                    out.highBits = (record->flags & kDefinitionWide) != 0
                                       ? wordOf(K::HighBits, record->firstHighBits, 4)
                                       : 0;
                    out.triangles = wordOf(K::Triangles, record->firstTriangle, 4);
                    out.edgeSegments =
                        wordOf(K::EdgeSegments, record->firstEdgeSegment, sizeof(EdgeSegment));
                    out.edgeChunks =
                        wordOf(K::EdgeChunks, record->firstEdgeChunk, sizeof(EdgeChunk));
                    out.vertexCount = record->vertexCount;
                    out.faceCount = record->faceCount;
                    out.meshletCount = record->meshletCount;
                    // The renderer's own bit, cleared from what the untrusted file says.
                    out.flags = (record->flags & ~u32(kDefinitionTangentEdges)) |
                                (document.surfaceFaces() ? u32(kDefinitionTangentEdges) : 0);
                    for (int a = 0; a < 3; ++a) {
                        out.boundsMin[a] = record->boundsMin[a];
                        out.decodeScale[a] = record->decodeScale[a];
                        out.boundsScale[a] = record->boundsScale[a];
                    }
                    out.boundsStep = std::max(
                        {record->boundsScale[0], record->boundsScale[1], record->boundsScale[2]});
                    out.edgeLift = document.edgeLift(*record);
                }
                gpuDefinitions.push_back(out);
            }
            for (u32 i = 0; i < model.occurrences.size(); ++i) {
                const format::OccurrenceRecord& record = model.occurrences[i];
                const std::array<float, 12>& t = record.transform;
                const u32 global = u32(gpuOccurrences.size());
                GpuOccurrence out{};
                out.rows[0] = simd_make_float4(t[0], t[3], t[6], t[9]);
                out.rows[1] = simd_make_float4(t[1], t[4], t[7], t[10]);
                out.rows[2] = simd_make_float4(t[2], t[5], t[8], t[11]);
                out.definition = definitionBase + record.definition;
                out.idBase = idBase + document.idBase(i);
                out.flags = (document.annotation() ? kOccurrenceAnnotation : 0) | tied[global];
                annotationMeshes |= document.annotation();
                gpuOccurrences.push_back(out);
                OccurrenceInfo info;
                const format::DefinitionRecord* geometryRecord =
                    document.geometry(record.definition);
                if (geometryRecord != nullptr &&
                    wordBase.contains(document.geometrySegment(record.definition))) {
                    info.meshlets = geometryRecord->meshletCount;
                    info.triangles = geometryRecord->triangleCount;
                    info.edgeChunks = geometryRecord->edgeChunkCount;
                    info.open = (geometryRecord->flags & kDefinitionOpen) != 0;
                    triangles += geometryRecord->triangleCount;
                    edgeSegments += geometryRecord->edgeSegmentCount;
                    for (u32 m = 0; m < info.meshlets; ++m) {
                        surfaceList.push_back({global, m});
                    }
                    for (u32 c = 0; c < info.edgeChunks; ++c) {
                        edgeList.push_back({global, c});
                    }
                }
                occurrenceInfo.push_back(info);
            }
            definitionBase += u32(model.definitionInfos.size());
            idBase += document.idCount();
        }
        definitions = buffer(gpuDefinitions.size() * sizeof(GpuDefinitionW),
                             U::Storage | U::CopyDst, "definitions");
        queue.WriteBuffer(definitions, 0, gpuDefinitions.data(),
                          gpuDefinitions.size() * sizeof(GpuDefinitionW));
        occurrences = buffer(gpuOccurrences.size() * sizeof(GpuOccurrence), U::Storage | U::CopyDst,
                             "occurrences");
        shellGroups.assign(gpuOccurrences.size(), 0);
        queue.WriteBuffer(occurrences, 0, gpuOccurrences.data(),
                          gpuOccurrences.size() * sizeof(GpuOccurrence));
        surfaceInstances = u32(surfaceList.size());
        edgeInstances = u32(edgeList.size());
        surfaceList.insert(surfaceList.end(), edgeList.begin(), edgeList.end());
        instances = buffer(surfaceList.size() * 8, U::Storage | U::CopyDst, "instances");
        queue.WriteBuffer(instances, 0, surfaceList.data(), surfaceList.size() * 8);

        cullGroup = nullptr; // it binds the instances
        // States follow the scene's occurrences until synced again, which the core does each
        // frame. Looks are kept, as Metal keeps them: the core sends them again only when the
        // model changes, not as each segment of a file arrives.
        words.assign(gpuOccurrences.size(), OccurrenceState{0, 0});
        looks.resize(gpuOccurrences.size(), 0);
        faceStates = buffer(16, U::Storage | U::CopyDst, "face states");
        stateVersion = ~u64(0);
        uploadStates();
        planLists();
    }

    void uploadStates() {
        std::vector<GpuState> gpu(std::max<usize>(words.size(), 1));
        hasGhosts = false;
        hasFaded = false;
        hasQuiet = false;
        hasShells = false;
        hasSelection = false;
        for (usize o = 0; o < words.size(); ++o) {
            const u16 look = o < looks.size() ? looks[o] : 0;
            gpu[o] = {words[o].flags, words[o].facePage, look, 0};
            hasGhosts = hasGhosts || (words[o].flags & (kStateGhost | kStateFaceGhost)) != 0;
            hasFaded = hasFaded || ((words[o].flags & kStateFaded) != 0 &&
                                    (words[o].flags & kStateHidden) == 0);
            hasSelection =
                hasSelection || (words[o].flags & (kStateSelected | kStateFaceSelected)) != 0;
            hasQuiet = hasQuiet || ((words[o].flags & kStateNoOutline) != 0 &&
                                    (words[o].flags & kStateHidden) == 0);
            hasShells = hasShells || (look & kLookShell) != 0;
        }
        states = buffer(gpu.size() * sizeof(GpuState), U::Storage | U::CopyDst, "states");
        queue.WriteBuffer(states, 0, gpu.data(), gpu.size() * sizeof(GpuState));
        sceneGroup = nullptr;
    }

    // Sizes each list's region for the most it could hold given the states and looks, so a
    // frame's cull never overflows one.
    void planLists() {
        std::array<u64, 8> slotNeed{}, indexNeed{};
        std::array<u64, 2> edgeNeed{};
        const bool shadow = style.shadowOn != 0;
        for (usize o = 0; o < occurrenceInfo.size(); ++o) {
            const OccurrenceInfo& info = occurrenceInfo[o];
            const u32 flags = o < words.size() ? words[o].flags : 0;
            if ((flags & kStateHidden) != 0 || info.meshlets == 0) {
                continue;
            }
            // A closed part opened by a hidden or ghosted face joins the open lists, as cull.wgsl's
            // membership puts it: the two must agree, or a list overflows and drops meshlets.
            const u32 open = info.open || (flags & kStateOpened) != 0 ? 1 : 0;
            // A part faded by an opacity of its own is drawn from the ghosts' lists, as cull.wgsl
            // has it.
            const bool ghostWhole = (flags & (kStateGhost | kStateFaded)) != 0;
            const bool ghost = (flags & (kStateGhost | kStateFaceGhost | kStateFaded)) != 0;
            const bool shell = o < looks.size() && (looks[o] & kLookShell) != 0;
            // Each meshlet may add an empty triangle, to an even number of indices.
            const auto need = [&](u32 list) {
                slotNeed[list] += info.meshlets;
                indexNeed[list] += (u64(info.triangles) + info.meshlets) * 3;
            };
            if (!ghostWhole) {
                need(open);
            }
            if (ghost) {
                need(2 + open);
            }
            if (shell && !ghostWhole) {
                need(4 + open);
            }
            if (shadow && !ghostWhole) {
                need(kListShadow);
            }
            edgeNeed[0] += info.edgeChunks;
            if (ghost) {
                edgeNeed[1] += info.edgeChunks;
            }
        }
        Lists table{};
        u64 slotTotal = 0, indexTotal = 0, edgeTotal = 0;
        u32 chunkTotal = 0;
        u64 longest = 0;
        for (u32 list = 0; list < kLists; ++list) {
            longest = std::max(longest, slotNeed[list]);
        }
        table.wide = longest > u64(kMaxChunks) * kChunkSlots ? 1 : 0;
        // Triangle lines need each index to carry its corner, above its slot: wide indices.
        u64 slotSum = 0;
        for (u32 list = 0; list < kLists; ++list) {
            slotSum += slotNeed[list];
        }
        cornered = triangleLines && slotSum < kCornerSlots;
        if (cornered) {
            table.wide = 1;
            table.corners = 1;
        }
        for (u32 list = 0; list < 8; ++list) {
            indexNeed[list] = (indexNeed[list] + 1) & ~u64(1); // regions start on whole words
            table.regions[list] = {u32(slotTotal), u32(slotNeed[list]), u32(indexTotal),
                                   u32(indexNeed[list])};
            // Wide indices name their slot whole, so a list is one draw.
            const u32 chunks = list >= kLists || slotNeed[list] == 0 ? 0
                               : table.wide != 0
                                   ? 1
                                   : u32((slotNeed[list] + kChunkSlots - 1) / kChunkSlots);
            table.chunks[list][0] = chunkTotal;
            table.chunks[list][1] = chunks;
            chunkTotal += chunks;
            slotTotal += slotNeed[list];
            indexTotal += indexNeed[list];
        }
        table.chunkDraws = chunkTotal;
        table.groupsBase = chunkTotal * 5;
        for (u32 list = 0; list < 2; ++list) {
            table.edgeRegions[list] = {u32(slotTotal + edgeTotal), u32(edgeNeed[list]), 0, 0};
            edgeTotal += edgeNeed[list];
        }
        table.instanceCount = surfaceInstances;
        table.edgeInstanceCount = edgeInstances;
        const auto [groupsX, groupsY] = dispatchSize(surfaceInstances);
        table.groupCount = groupsX * groupsY;
        table.shadowOn = listTable.shadowOn;
        listTable = table;
        if (!lists) {
            lists = buffer(sizeof(Lists), U::Uniform | U::CopyDst, "lists");
        }
        queue.WriteBuffer(lists, 0, &table, sizeof(table));
        const auto grow = [&](wgpu::Buffer& target, u64 size, wgpu::BufferUsage usage,
                              const char* label) {
            if (!target || target.GetSize() < size) {
                target = buffer(std::max<u64>(size, 16), usage, label);
                cullGroup = nullptr;
                surfaceGroup = nullptr;
                edgeGroup = nullptr;
                peelGroup = nullptr;
                capGroup = nullptr;
            }
        };
        grow(slots, (slotTotal + edgeTotal) * 8, U::Storage, "slots");
        grow(counters,
             sizeof(Counters) + (u64(table.groupsBase) + u64(table.groupCount) * kLists * 2) * 4,
             U::Storage | U::Indirect | U::CopyDst, "counters");
        const u64 indexBytes = indexTotal * (table.wide != 0 ? 4 : 2);
        grow(indices, indexBytes, U::Storage | U::Index, "indices");
        if (indexBytes > limits.maxStorageBufferBindingSize) {
            std::fprintf(stderr, "The scene's draw lists are larger than the GPU can bind.\n");
        }
    }

    // ---- Bind groups ---------------------------------------------------------------------

    void ensureGroups() {
        if (!frames) {
            frames = buffer(kUniformStride * kFrameSlots, U::Uniform | U::CopyDst, "frames");
        }
        if (!styleBuffer) {
            styleBuffer = buffer(sizeof(StyleUniforms), U::Uniform | U::CopyDst, "style");
        }
        if (!palette) {
            const std::array<u32, 3> neutral = {0xFFF3FAFBu, 0xFFD2E0E3u, 0xFFA6B8BDu};
            palette = buffer(sizeof(neutral), U::Storage | U::CopyDst, "palette");
            queue.WriteBuffer(palette, 0, neutral.data(), sizeof(neutral));
        }
        if (!definitions) {
            definitions = buffer(80, U::Storage | U::CopyDst, "definitions");
            occurrences = buffer(64, U::Storage | U::CopyDst, "occurrences");
            ensureCapacity(16);
            instances = buffer(16, U::Storage | U::CopyDst, "instances");
            faceStates = buffer(16, U::Storage | U::CopyDst, "face states");
            uploadStates();
            planLists();
        }
        if (!sceneGroup) {
            sceneGroup = makeGroup(device, sceneLayout,
                                   {
                                       bufferEntry(0, frames, sizeof(FrameUniforms)),
                                       bufferEntry(1, styleBuffer),
                                       bufferEntry(2, definitions),
                                       bufferEntry(3, occurrences),
                                       bufferEntry(4, geometry),
                                       bufferEntry(5, states),
                                       bufferEntry(6, faceStates),
                                       bufferEntry(7, palette),
                                   });
        }
        if (!cullGroup) {
            cullGroup = makeGroup(device, cullLayout,
                                  {
                                      bufferEntry(0, lists),
                                      bufferEntry(1, instances),
                                      bufferEntry(2, slots),
                                      bufferEntry(3, indices),
                                      bufferEntry(4, counters),
                                  });
        }
        if (!surfaceGroup) {
            surfaceGroup = makeGroup(device, surfaceLayout, {bufferEntry(0, slots)});
        }
        if (!edgeGroup) {
            edgeGroup = makeGroup(device, edgeLayout, {bufferEntry(0, slots)});
        }
    }

    // ---- Targets ---------------------------------------------------------------------------

    void resize(u32 w, u32 h) {
        if (w == width && h == height && color) {
            return;
        }
        width = std::max(w, 1u);
        height = std::max(h, 1u);
        const Usage attachment = Usage::RenderAttachment | Usage::TextureBinding;
        color = texture(width, height, kColorFormat, attachment, "colour");
        ids = texture(width, height, kIdFormat, attachment | Usage::CopySrc, "ids");
        depthCopy =
            texture(width, height, kDepthCopyFormat, attachment | Usage::CopySrc, "depth copy");
        ink = texture(width, height, kInkFormat, attachment, "ink");
        tags = texture(width, height, kTagFormat, attachment, "tags");
        depth = texture(width, height, kDepthFormat, Usage::RenderAttachment, "depth");
        const u32 halfWidth = (width + 1) / 2, halfHeight = (height + 1) / 2;
        shadowMask = texture(halfWidth, halfHeight, kShadowFormat, attachment, "shadow mask");
        occlusionTexture = texture(halfWidth, halfHeight, kOcclusionFormat,
                                   Usage::StorageBinding | Usage::TextureBinding, "occlusion");
        accum = texture(width, height, kAccumFormat, attachment, "accumulated colour");
        parityLow = nullptr; // made by the first section drawn at this size
        parityHigh = nullptr;
        parityMesh = nullptr;
        capGroup = nullptr;
        offscreen = nullptr; // made by the first offscreen render at this size
        sheetGroup = makeGroup(device, sheetLayout, {textureEntry(0, shadowMask), [&] {
                                                         wgpu::BindGroupEntry entry{};
                                                         entry.binding = 1;
                                                         entry.sampler = linearClamp;
                                                         return entry;
                                                     }()});
        resolveGroup =
            makeGroup(device, resolveLayout,
                      {textureEntry(0, color), textureEntry(1, ink), textureEntry(2, tags)});
        occlusionGroup = makeGroup(
            device, occlusionLayout,
            {textureEntry(2, tags), textureEntry(3, depthCopy), textureEntry(5, occlusionTexture)});
        compositeGroup = makeGroup(device, compositeLayout,
                                   {textureEntry(0, accum), textureEntry(2, tags),
                                    textureEntry(3, depthCopy), textureEntry(4, occlusionTexture)});
    }

    // ---- Frames ----------------------------------------------------------------------------

    bool castsShadow(const render::ViewState& view) const {
        return surfaceInstances != 0 && !reducedDetail && style.shadowOn != 0 &&
               view.uniforms.shadowVisibility > 0.0f;
    }

    // This sample's frame uniforms: the view moved by a fraction of a pixel, so the pixel's
    // centre falls where Metal's sample would.
    void writeFrame(u32 slot, const FrameUniforms& base, const float* position) {
        FrameUniforms uniforms = base;
        if (position != nullptr) {
            const float dx = -2.0f * (position[0] - 0.5f) / float(width);
            const float dy = 2.0f * (position[1] - 0.5f) / float(height);
            for (int c = 0; c < 4; ++c) {
                uniforms.viewProjection.columns[c][0] += dx * uniforms.viewProjection.columns[c][3];
                uniforms.viewProjection.columns[c][1] += dy * uniforms.viewProjection.columns[c][3];
            }
            uniforms.sampleOffset = simd_make_float2(position[0] - 0.5f, position[1] - 0.5f);
            render::placeSectionDepths(uniforms); // where the planes lie in this sample's view
        }
        queue.WriteBuffer(frames, slot * kUniformStride, &uniforms, sizeof(uniforms));
    }

    // Zero counts, and each chunk's draw with its base vertex: its first slot << 7, so the
    // vertex stage sees the slot whole. The cull fills in where indices start and how many.
    void resetCounters(bool shadow) {
        Counters reset{};
        for (u32 list = 0; list < 2; ++list) {
            reset.edges[list] = {0, 1, listTable.edgeRegions[list].slotBase * kEdgeVertices, 0};
        }
        resetDraws.resize(listTable.chunkDraws);
        for (u32 list = 0; list < kLists; ++list) {
            const Region& region = listTable.regions[list];
            for (u32 k = 0; k < listTable.chunks[list][1]; ++k) {
                // A wide list's indices name their slots whole, from no base.
                resetDraws[listTable.chunks[list][0] + k] = {
                    0, 1, region.indexBase,
                    listTable.wide != 0 ? 0 : i32((region.slotBase + k * kChunkSlots) << 7), 0};
            }
        }
        queue.WriteBuffer(counters, 0, &reset, sizeof(reset));
        queue.WriteBuffer(counters, sizeof(Counters), resetDraws.data(),
                          resetDraws.size() * sizeof(DrawIndexed));
        if (listTable.shadowOn != u32(shadow)) {
            listTable.shadowOn = shadow;
            queue.WriteBuffer(lists, offsetof(Lists, shadowOn), &listTable.shadowOn, 4);
        }
    }
    std::vector<DrawIndexed> resetDraws;

    // Creases and highlights: a style without creases draws edges only for a highlight.
    bool drawsCreases(const render::ViewState& view) const {
        const bool highlighted = hasSelection || view.uniforms.hoverEnd > view.uniforms.hoverFirst;
        return surfaceInstances != 0 && drawsEdges && !reducedDetail &&
               (style.crease > 0.0f || highlighted);
    }

    bool drawsGhostLines() const {
        return surfaceInstances != 0 && (hasGhosts || hasFaded) &&
               (style.ghostStyle & kGhostLines) != 0 && style.ghostLine > 0.0f && drawsEdges &&
               !reducedDetail;
    }

    // The shadow's list fills in the same passes, when resetCounters said it is on.
    void encodeCull(const wgpu::CommandEncoder& encoder, bool edges, u32 slot = kViewSlot) {
        const u32 offset = u32(slot * kUniformStride);
        wgpu::PassTimestampWrites begin{};
        wgpu::ComputePassDescriptor descriptor{};
        if (timestamps && slot == kViewSlot) {
            // Both ends of each timed pass are written: the browser's WebGPU does not take an
            // index left undefined.
            begin.querySet = timestamps;
            begin.beginningOfPassWriteIndex = 0;
            begin.endOfPassWriteIndex = 1;
            descriptor.timestampWrites = &begin;
        }
        wgpu::ComputePassEncoder pass = encoder.BeginComputePass(&descriptor);
        pass.SetBindGroup(0, sceneGroup, 1, &offset);
        pass.SetBindGroup(1, cullGroup);
        if (surfaceInstances != 0) {
            const auto [x, y] = dispatchSize(surfaceInstances);
            pass.SetPipeline(countSurfaces);
            pass.DispatchWorkgroups(x, y);
            pass.SetPipeline(scanSurfaces);
            pass.DispatchWorkgroups(1);
            pass.SetPipeline(writeSurfaces);
            pass.DispatchWorkgroups(x, y);
            pass.SetPipeline(chunkDraws);
            pass.DispatchWorkgroups((listTable.chunkDraws + 63) / 64);
        }
        if (edges && edgeInstances != 0) {
            const auto [x, y] = dispatchSize(edgeInstances);
            pass.SetPipeline(cullEdges);
            pass.DispatchWorkgroups(x, y);
        }
        pass.End();
    }

    // A list's chunks, each its own indexed draw; a chunk the cull left empty draws nothing.
    wgpu::IndexFormat indexFormat() const {
        return listTable.wide != 0 ? wgpu::IndexFormat::Uint32 : wgpu::IndexFormat::Uint16;
    }

    void drawList(const wgpu::RenderPassEncoder& pass, u32 list) {
        const u32 first = listTable.chunks[list][0], count = listTable.chunks[list][1];
        for (u32 k = 0; k < count; ++k) {
            pass.DrawIndexedIndirect(counters,
                                     sizeof(Counters) + (first + k) * sizeof(DrawIndexed));
        }
    }

    // Closed surfaces, then open ones, of a pair of lists, with the pipelines for each.
    void drawPair(const wgpu::RenderPassEncoder& pass, PipelineKey key, u32 closedList) {
        key.closed = true;
        pass.SetPipeline(pipeline(key));
        drawList(pass, closedList);
        key.closed = false;
        pass.SetPipeline(pipeline(key));
        drawList(pass, closedList + 1);
    }

    void encodeShadow(const wgpu::CommandEncoder& encoder, bool section) {
        wgpu::RenderPassColorAttachment attachment{};
        attachment.view = shadowMask.CreateView();
        attachment.loadOp = wgpu::LoadOp::Clear;
        attachment.storeOp = wgpu::StoreOp::Store;
        attachment.clearValue = {0, 0, 0, 0};
        wgpu::RenderPassDescriptor descriptor{};
        descriptor.colorAttachmentCount = 1;
        descriptor.colorAttachments = &attachment;
        wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&descriptor);
        const u32 offset = u32(kViewSlot * kUniformStride);
        pass.SetBindGroup(0, sceneGroup, 1, &offset);
        pass.SetBindGroup(1, surfaceGroup);
        pass.SetIndexBuffer(indices, indexFormat());
        PipelineKey key{.kind = Kind::Shadow, .section = section};
        pass.SetPipeline(pipeline(key));
        drawList(pass, kListShadow);
        pass.End();
    }

    // With a section open, each part's count of the closed surfaces behind the cut, by bit of
    // its tag, for the caps of the main pass that follows: the part the plane lies inside is the
    // only one crossed an odd number of times.
    void encodeParity(const wgpu::CommandEncoder& encoder, u32 slot) {
        if (!parityLow) {
            const Usage usage = Usage::RenderAttachment | Usage::TextureBinding;
            parityLow = texture(width, height, kParityFormat, usage, "section count, low bits");
            parityHigh = texture(width, height, kParityFormat, usage, "section count, high bits");
            parityMesh = nullptr;
        }
        // The meshes' count only while the scene has an annotation's mesh: else a texel stands in
        // for the caps' binding, never read, and the pass costs what it did before meshes had one.
        const bool meshes = annotationMeshes;
        const u32 meshWidth = meshes ? width : 1, meshHeight = meshes ? height : 1;
        if (!parityMesh || parityMesh.GetWidth() != meshWidth ||
            parityMesh.GetHeight() != meshHeight) {
            const Usage usage = Usage::RenderAttachment | Usage::TextureBinding;
            parityMesh =
                texture(meshWidth, meshHeight, kMeshParityFormat, usage, "section count, meshes");
            capGroup = nullptr;
        }
        wgpu::RenderPassColorAttachment attachments[3] = {};
        const wgpu::Texture* textures[3] = {&parityLow, &parityHigh, &parityMesh};
        const u32 targets = meshes ? 3 : 2;
        for (u32 t = 0; t < targets; ++t) {
            attachments[t].view = textures[t]->CreateView();
            attachments[t].loadOp = wgpu::LoadOp::Clear;
            attachments[t].storeOp = wgpu::StoreOp::Store;
            attachments[t].clearValue = {0, 0, 0, 0};
        }
        wgpu::RenderPassDescriptor descriptor{};
        descriptor.colorAttachmentCount = targets;
        descriptor.colorAttachments = attachments;
        wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&descriptor);
        const u32 offset = u32(slot * kUniformStride);
        pass.SetBindGroup(0, sceneGroup, 1, &offset);
        pass.SetBindGroup(1, surfaceGroup);
        pass.SetIndexBuffer(indices, indexFormat());
        pass.SetPipeline(
            pipeline({.kind = Kind::Parity, .section = true, .closed = true, .meshes = meshes}));
        drawList(pass, 0);
        pass.End();
        if (!capGroup) {
            capGroup = makeGroup(device, capLayout,
                                 {bufferEntry(0, slots), textureEntry(3, parityLow),
                                  textureEntry(4, parityHigh), textureEntry(5, parityMesh)});
        }
    }

    // The main pass for one sample: opaque surfaces, the sheet behind them, creases and
    // highlights, the see-through shell, ghosts over all of it with their dashed lines.
    void encodeMain(const wgpu::CommandEncoder& encoder, u32 slot, const render::ViewState& view,
                    const render::Overlay* overlay) {
        const bool section = view.uniforms.sectionPlaneCount > 0;
        const bool caps = section && render::sectionCapsShow(view.uniforms);
        if (caps && surfaceInstances != 0) {
            encodeParity(encoder, slot);
        }
        wgpu::RenderPassColorAttachment attachments[5] = {};
        const wgpu::Texture* textures[5] = {&color, &ids, &depthCopy, &ink, &tags};
        for (u32 t = 0; t < 5; ++t) {
            attachments[t].view = textures[t]->CreateView();
            attachments[t].loadOp = wgpu::LoadOp::Clear;
            attachments[t].storeOp = wgpu::StoreOp::Store;
            attachments[t].clearValue = {0, 0, 0, 0};
        }
        wgpu::RenderPassDepthStencilAttachment depthAttachment{};
        depthAttachment.view = depth.CreateView();
        depthAttachment.depthLoadOp = wgpu::LoadOp::Clear;
        depthAttachment.depthStoreOp = wgpu::StoreOp::Store;
        depthAttachment.depthClearValue = 0.0f; // reversed depth
        wgpu::RenderPassDescriptor descriptor{};
        descriptor.colorAttachmentCount = 5;
        descriptor.colorAttachments = attachments;
        descriptor.depthStencilAttachment = &depthAttachment;
        wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&descriptor);
        const u32 offset = u32(slot * kUniformStride);
        pass.SetBindGroup(0, sceneGroup, 1, &offset);

        const bool hasScene = surfaceInstances != 0;
        if (hasScene) {
            pass.SetBindGroup(1, surfaceGroup);
            pass.SetIndexBuffer(indices, indexFormat());
            drawPair(pass,
                     {.kind = Kind::Solid,
                      .physical = physical,
                      .section = section,
                      .lines = !reducedDetail},
                     0);
            if (caps) {
                // The caps again, on the plane, where the count finds the plane inside a part.
                pass.SetBindGroup(1, capGroup);
                pass.SetPipeline(pipeline(
                    {.kind = Kind::Cap, .physical = physical, .section = true, .closed = true}));
                drawList(pass, 0);
                pass.SetBindGroup(1, surfaceGroup);
            }
        }
        const bool seeThrough = hasScene && hasShells && view.uniforms.seeThrough > 0.0f;
        if (seeThrough) {
            // The shell's far walls: back faces, held just in front of the sheet by a depth
            // range of their own, so they always lie under the mechanism.
            pass.SetViewport(0, 0, float(width), float(height), 1e-6f, 1e-4f);
            drawPair(pass, {.kind = Kind::ShellBack, .physical = physical, .section = section}, 4);
            pass.SetViewport(0, 0, float(width), float(height), 0.0f, 1.0f);
        }

        // The sheet only where nothing was drawn.
        pass.SetPipeline(sheet);
        pass.SetBindGroup(1, sheetGroup);
        pass.Draw(3);
        if (drawsCreases(view)) {
            pass.SetBindGroup(1, edgeGroup);
            pass.SetPipeline(pipeline({.kind = Kind::Edges, .section = section}));
            pass.DrawIndirect(counters, kEdgeDrawOffset);
        }
        if (hasScene) {
            pass.SetBindGroup(1, surfaceGroup);
        }
        if (seeThrough) {
            // The shell's nearest front faces, over everything opaque: into depth, then blended
            // once.
            drawPair(pass, {.kind = Kind::ShellDepth, .section = section}, 4);
            drawPair(pass,
                     {.kind = Kind::ShellFront,
                      .physical = physical,
                      .section = section,
                      .lines = !reducedDetail},
                     4);
        }
        // Ghosts last, blended over everything opaque and writing no depth; then the parts faded
        // by an opacity of their own, from the same lists, as ghosts are drawn, but picked.
        if (hasScene && (hasGhosts || hasFaded)) {
            if (hasGhosts) {
                drawPair(pass,
                         {.kind = Kind::Ghost,
                          .physical = physical,
                          .section = section,
                          .pickable = view.uniforms.ghostPickable != 0},
                         2);
            }
            if (hasFaded) {
                drawPair(pass,
                         {.kind = Kind::Ghost,
                          .physical = physical,
                          .section = section,
                          .pickable = true,
                          .faded = true},
                         2);
            }
            if (drawsGhostLines()) {
                pass.SetBindGroup(1, edgeGroup);
                pass.SetPipeline(
                    pipeline({.kind = Kind::Edges, .section = section, .ghostLines = true}));
                pass.DrawIndirect(counters, kEdgeDrawOffset + sizeof(Draw));
            }
        }
        encodeTriangleMarks(pass, section);
        // First where the model hides them, then where they are seen; drawings' meshes' outlines
        // after them, from their own buffer.
        for (const auto& [group, count] :
             {std::pair{markGroup, markCount}, std::pair{outlineGroup, outlineCount}}) {
            if (count == 0) {
                continue;
            }
            pass.SetBindGroup(1, group);
            for (const bool hidden : {true, false}) {
                pass.SetPipeline(markPipelines[hidden][section]);
                pass.Draw(4, count);
            }
        }
        if (overlay != nullptr && overlay->visible && overlayGroup) {
            pass.SetBindGroup(1, overlayGroup);
            pass.SetPipeline(cube);
            pass.Draw(36);
            if (overlay->uniforms.quadCount != 0) {
                pass.SetPipeline(quad);
                pass.Draw(6, overlay->uniforms.quadCount);
            }
        }
        pass.End();
    }

    // Inks this sample and adds its share into the accumulated colour.
    // `nth` counts the samples accumulated so far, this one included.
    void encodeResolve(const wgpu::CommandEncoder& encoder, bool first, u32 nth) {
        wgpu::RenderPassColorAttachment attachment{};
        attachment.view = accum.CreateView();
        attachment.loadOp = first ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
        attachment.storeOp = wgpu::StoreOp::Store;
        attachment.clearValue = {0, 0, 0, 0};
        wgpu::RenderPassDescriptor descriptor{};
        descriptor.colorAttachmentCount = 1;
        descriptor.colorAttachments = &attachment;
        wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&descriptor);
        const u32 offset = u32(kViewSlot * kUniformStride);
        pass.SetPipeline(resolve);
        pass.SetBindGroup(0, sceneGroup, 1, &offset);
        pass.SetBindGroup(1, resolveGroup);
        const double share = 1.0 / double(nth);
        const wgpu::Color constantColor = {share, share, share, share};
        pass.SetBlendConstant(&constantColor);
        pass.Draw(3);
        pass.End();
    }

    // What copies a detail view's frame into the view's, made with the first.
    GEO_FOR_SIZE bool ensureDetailCopy() {
        if (detailCopy) {
            return true;
        }
        detailModule = makeModule(device, wgsl::kDetail, "detail");
        if (!detailModule) {
            return false;
        }
        wgpu::ColorTargetState target{};
        target.format = outputFormat;
        wgpu::FragmentState fragment{};
        fragment.module = detailModule;
        fragment.entryPoint = "detailFragment";
        fragment.targetCount = 1;
        fragment.targets = &target;
        wgpu::RenderPipelineDescriptor descriptor{};
        descriptor.label = "detail view";
        descriptor.layout = overlayPipelineLayout; // the scene's group, unread, then the copy's
        descriptor.vertex.module = detailModule;
        descriptor.vertex.entryPoint = "detailVertex";
        descriptor.primitive.topology = wgpu::PrimitiveTopology::TriangleStrip;
        descriptor.fragment = &fragment;
        detailCopy = device.CreateRenderPipeline(&descriptor);
        detailUniforms =
            buffer(sizeof(DetailUniforms), U::Uniform | U::CopyDst, "detail view uniforms");
        detailUnread = buffer(sizeof(OverlayQuad), U::Storage, "detail view, unread");
        return bool(detailCopy);
    }

    // A detail view's whole frame, `count` samples, into detailColor, submitted before the
    // view's: with the targets of its size swapped in, and no shadow, overlay, probe or timing.
    // The queue runs it, and the writes before it, ahead of the view's own.
    void encodeDetail(const render::DetailFrame& detail, u32 count) {
        const u32 side = detail.side();
        if (!ensureDetailCopy()) {
            return;
        }
        swapSized(detailSized);
        capGroup = nullptr; // its slots may be the scene's before
        resize(side, side);
        if (!detailColor || detailColor.GetWidth() != side) {
            detailColor = texture(side, side, outputFormat,
                                  Usage::RenderAttachment | Usage::TextureBinding, "detail view");
            wgpu::BindGroupEntry sampler{};
            sampler.binding = 3;
            sampler.sampler = linearClamp;
            detailGroup = makeGroup(device, overlayLayout,
                                    {bufferEntry(0, detailUniforms), bufferEntry(1, detailUnread),
                                     textureEntry(2, detailColor), sampler});
        }
        const render::ViewState& view = detail.view;
        for (u32 s = 0; s < count; ++s) {
            writeFrame(s, view.uniforms, count > 1 ? kSamplePositions[s] : nullptr);
        }
        writeFrame(kViewSlot, view.uniforms, nullptr);
        resetCounters(false);
        wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
        encodeCull(encoder, drawsCreases(view) || drawsGhostLines());
        for (u32 n = 0; n < count; ++n) {
            const u32 s = (n + 1) % count;
            encodeMain(encoder, s, view, nullptr);
            encodeResolve(encoder, n == 0, n + 1);
        }
        encodeOcclusion(encoder);
        wgpu::RenderPassColorAttachment output{};
        output.view = detailColor.CreateView();
        output.loadOp = wgpu::LoadOp::Clear;
        output.storeOp = wgpu::StoreOp::Store;
        output.clearValue = {0, 0, 0, 1};
        wgpu::RenderPassDescriptor descriptor{};
        descriptor.colorAttachmentCount = 1;
        descriptor.colorAttachments = &output;
        wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&descriptor);
        encodeComposite(pass);
        pass.End();
        const wgpu::CommandBuffer commands = encoder.Finish();
        queue.Submit(1, &commands);
        swapSized(detailSized);
    }

    void releaseDetail() {
        detailSized = {};
        detailColor = nullptr;
        detailGroup = nullptr;
    }

    // Ambient occlusion from sample 0's depth, at half size.
    void encodeOcclusion(const wgpu::CommandEncoder& encoder) {
        if (style.ao <= 0.0f) {
            return;
        }
        wgpu::ComputePassEncoder pass = encoder.BeginComputePass();
        const u32 offset = u32(kViewSlot * kUniformStride);
        pass.SetPipeline(occlusion);
        pass.SetBindGroup(0, sceneGroup, 1, &offset);
        pass.SetBindGroup(1, occlusionGroup);
        pass.DispatchWorkgroups(((width + 1) / 2 + 7) / 8, ((height + 1) / 2 + 7) / 8);
        pass.End();
    }

    // The accumulated colour, inked, shaded and outlined, over the sheet, into the pass's target.
    void encodeComposite(wgpu::RenderPassEncoder& pass) {
        const u32 offset = u32(kViewSlot * kUniformStride);
        pass.SetPipeline(composite[render::drawsOutlines(style)][hasQuiet]);
        pass.SetBindGroup(0, sceneGroup, 1, &offset);
        pass.SetBindGroup(1, compositeGroup);
        pass.Draw(3);
    }

    // Draws `count` samples, or with a `step` from 0 to 3, the step-th of a still view's four,
    // one a frame: samples 1, 2, 3 and then 0, each joining the running mean, so the fourth step
    // leaves what four samples in one frame do. A detail view is drawn whole, with four samples
    // at the first step, which the steps after reuse, as nothing has changed.
    void encodeFrame(const wgpu::Texture& target, const render::ViewState& view, u32 count,
                     const render::Overlay* overlay, u32 step = kNoStep,
                     const render::DetailFrame* detail = nullptr) {
#ifndef __EMSCRIPTEN__
        instance.ProcessEvents(); // earlier frames' readbacks
#endif
        if (view.serial != 0) {
            drawnSerial = view.serial;
        }
        ensureGroups();
        queue.WriteBuffer(styleBuffer, 0, &style, sizeof(style));
        if (detail != nullptr && detail->side() > 0) {
            if (step == kNoStep || step == 0 || !detailColor) {
                encodeDetail(*detail, step == kNoStep ? count : 4);
            }
        } else {
            detail = nullptr;
            if (detailColor) {
                releaseDetail();
            }
        }
        queue.WriteBuffer(styleBuffer, 0, &style, sizeof(style));
        if (step != kNoStep) {
            count = 1;
            writeFrame(0, view.uniforms, kSamplePositions[(step + 1) % 4]);
        } else {
            for (u32 s = 0; s < count; ++s) {
                writeFrame(s, view.uniforms, count > 1 ? kSamplePositions[s] : nullptr);
            }
        }
        writeFrame(kViewSlot, view.uniforms, nullptr);
        if (overlay != nullptr && overlay->visible && overlayGroup) {
            OverlayUniforms uniforms = overlay->uniforms;
            uniforms.quadCount = std::min<u32>(uniforms.quadCount, kOverlayMaxQuads);
            queue.WriteBuffer(overlayUniforms, 0, &uniforms, sizeof(uniforms));
            queue.WriteBuffer(overlayQuads, 0, overlay->quads.data(),
                              uniforms.quadCount * sizeof(OverlayQuad));
        }
        const bool section = view.uniforms.sectionPlaneCount > 0;
        const bool shadow = castsShadow(view);
        resetCounters(shadow);
        wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
        // The edge counts were reset above, so a frame that draws no edges need not cull them.
        encodeCull(encoder, drawsCreases(view) || drawsGhostLines());
        // After the cull, which starts the frame's timing, and before the passes that draw what it
        // finds as hovered.
        encodeTriangleQuery(encoder);
        if (shadow) {
            encodeShadow(encoder, section);
        }
        // Sample 0 last, so its ids, tags and depth remain.
        if (step != kNoStep) {
            encodeMain(encoder, 0, view, overlay);
            encodeResolve(encoder, step == 0, step + 1);
        } else {
            for (u32 n = 0; n < count; ++n) {
                const u32 s = (n + 1) % count;
                encodeMain(encoder, s, view, overlay);
                encodeResolve(encoder, n == 0, n + 1);
            }
        }
        encodeOcclusion(encoder);
        wgpu::RenderPassColorAttachment output{};
        output.view = target.CreateView();
        output.loadOp = wgpu::LoadOp::Clear;
        output.storeOp = wgpu::StoreOp::Store;
        output.clearValue = {0, 0, 0, 1};
        wgpu::RenderPassDescriptor descriptor{};
        descriptor.colorAttachmentCount = 1;
        descriptor.colorAttachments = &output;
        wgpu::PassTimestampWrites end{};
        if (timestamps) {
            end.querySet = timestamps;
            end.beginningOfPassWriteIndex = 2;
            end.endOfPassWriteIndex = 3;
            descriptor.timestampWrites = &end;
        }
        wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&descriptor);
        encodeComposite(pass);
        if (detail != nullptr && detailGroup) {
            const DetailUniforms u{
                detail->rect, simd_make_float2(float(target.GetWidth()), float(target.GetHeight())),
                simd_make_float2(0.0f, 0.0f)};
            queue.WriteBuffer(detailUniforms, 0, &u, sizeof(u));
            pass.SetPipeline(detailCopy);
            pass.SetBindGroup(1, detailGroup);
            pass.Draw(4);
        }
        if (viewMarks && markCount != 0) {
            pass.SetBindGroup(1, markGroup);
            pass.SetPipeline(markOverPipeline);
            pass.Draw(4, markCount);
        }
        encodeLabels(pass, target.GetWidth(), target.GetHeight());
        pass.End();
        Readback* probeReadback = encodeProbe(encoder);
        Readback* timingReadback = nullptr;
        if (timestamps) {
            encoder.ResolveQuerySet(timestamps, 0, 4, timestampResolve, 0);
            timingReadback = freeReadback(timingRing, 32, "timing");
            if (timingReadback != nullptr) {
                encoder.CopyBufferToBuffer(timestampResolve, 0, timingReadback->buffer, 0, 32);
            }
        }
        const wgpu::CommandBuffer commands = encoder.Finish();
        queue.Submit(1, &commands);
        if (probeReadback != nullptr) {
            mapProbe(*probeReadback);
        }
        if (timingReadback != nullptr) {
            mapTiming(*timingReadback);
        }
    }

    // A readback of the ring not waiting on the GPU, or none if all are.
    Readback* freeReadback(std::array<Readback, 3>& ring, u64 size, const char* label) {
        for (Readback& readback : ring) {
            if (!readback.busy) {
                if (!readback.buffer) {
                    readback.buffer = buffer(size, U::MapRead | U::CopyDst, label);
                }
                readback.busy = true;
                return &readback;
            }
        }
        return nullptr;
    }

    // Copies the probe's window and samples out of sample 0's ids and depths.
    Readback* encodeProbe(const wgpu::CommandEncoder& encoder) {
        Readback* readback = freeReadback(probeRing, kProbeBytes, "probe");
        if (readback == nullptr) {
            return nullptr;
        }
        const u32 w = std::min(kProbeSize, width), h = std::min(kProbeSize, height);
        const i32 cx = probeX >= 0 ? probeX : i32(width / 2);
        const i32 cy = probeY >= 0 ? probeY : i32(height / 2);
        const u32 x0 = u32(std::clamp(cx - i32(w / 2), 0, i32(width - w)));
        const u32 y0 = u32(std::clamp(cy - i32(h / 2), 0, i32(height - h)));
        const auto copy = [&](const wgpu::Texture& texture, u32 x, u32 y, u32 cw, u32 ch,
                              u64 offset) {
            wgpu::TexelCopyTextureInfo source{};
            source.texture = texture;
            source.origin = {x, y, 0};
            wgpu::TexelCopyBufferInfo destination{};
            destination.buffer = readback->buffer;
            destination.layout.offset = offset;
            destination.layout.bytesPerRow = 256;
            destination.layout.rowsPerImage = ch;
            const wgpu::Extent3D extent = {cw, ch, 1};
            encoder.CopyTextureToBuffer(&source, &destination, &extent);
        };
        copy(ids, x0, y0, w, h, 0);
        copy(depthCopy, x0, y0, w, h, kProbePlane);
        Probe next;
        next.serial = drawnSerial;
        next.x0 = i32(x0);
        next.y0 = i32(y0);
        next.width = w;
        next.height = h;
        for (u32 k = 0; k < kProbeSamples; ++k) {
            const u32 x = width * (1 + 2 * (k % 3)) / 6, y = height * (1 + 2 * (k / 3)) / 6;
            next.samplePixels[k] = {i32(x), i32(y)};
            copy(ids, x, y, 1, 1, 2 * kProbePlane + k * 256);
            copy(depthCopy, x, y, 1, 1, 2 * kProbePlane + (kProbeSamples + k) * 256);
        }
        if (queriedThisFrame) {
            encoder.CopyBufferToBuffer(triangleAnswerBuffer, 0, readback->buffer, kProbeAnswer,
                                       sizeof(TriangleAnswer));
            next.query = triangleQueryRun;
            if (triangleQuery && triangleQuery->serial == triangleQueryRun->serial) {
                triangleQuery.reset(); // answered once this readback arrives
            }
        }
        pendingProbes.push_back({readback, std::move(next)});
        return readback;
    }
    std::vector<std::pair<Readback*, Probe>> pendingProbes;

    void mapProbe(Readback& readback) {
        readback.buffer.MapAsync(
            wgpu::MapMode::Read, 0, usize(kProbeBytes), kCallbacks,
            [this, &readback, alive = std::weak_ptr<int>(lifetime)](wgpu::MapAsyncStatus status,
                                                                    wgpu::StringView) {
                if (alive.expired()) {
                    return;
                }
                const auto found =
                    std::find_if(pendingProbes.begin(), pendingProbes.end(),
                                 [&](const auto& p) { return p.first == &readback; });
                if (status == wgpu::MapAsyncStatus::Success && found != pendingProbes.end()) {
                    Probe& next = found->second;
                    const auto* bytes = static_cast<const u8*>(
                        readback.buffer.GetConstMappedRange(0, usize(kProbeBytes)));
                    next.ids.resize(usize(kProbeSize) * next.height);
                    next.depths.resize(next.ids.size());
                    std::memcpy(next.ids.data(), bytes, next.ids.size() * 4);
                    std::memcpy(next.depths.data(), bytes + kProbePlane, next.depths.size() * 4);
                    for (u32 k = 0; k < kProbeSamples; ++k) {
                        std::memcpy(&next.sampleIds[k], bytes + 2 * kProbePlane + k * 256, 4);
                        std::memcpy(&next.sampleDepths[k],
                                    bytes + 2 * kProbePlane + (kProbeSamples + k) * 256, 4);
                    }
                    if (next.query) {
                        TriangleAnswer answer;
                        std::memcpy(&answer, bytes + kProbeAnswer, sizeof(answer));
                        lastAnswer = answer;
                    }
                    probe = std::move(next);
                    readback.buffer.Unmap();
                    ++probesArrived;
                } else {
                    ++probesFailed;
                    // Its triangle query is asked again, unless a newer one is waiting.
                    if (found != pendingProbes.end() && found->second.query && !triangleQuery) {
                        triangleQuery = found->second.query;
                    }
                }
                if (found != pendingProbes.end()) {
                    pendingProbes.erase(found);
                }
                readback.busy = false;
            });
    }

    // Whether the newest probe answers at a point. A point off the view always does: there is
    // nothing there to read.
    bool probeCovers(i32 x, i32 y) const {
        if (x < 0 || y < 0 || u32(x) >= width || u32(y) >= height) {
            return true;
        }
        const Probe& p = probe;
        return !p.ids.empty() && x >= p.x0 && y >= p.y0 && x < p.x0 + i32(p.width) &&
               y < p.y0 + i32(p.height);
    }

    // A probe at the pointer copied out of the frame already drawn, for a pointer that has moved
    // past the newest one while nothing moves, when no frame will take one. True while one is on
    // its way.
    bool refreshProbe(i32 x, i32 y) {
        probeX = x;
        probeY = y;
        if (!pendingProbes.empty()) {
            return true;
        }
        if (!ids || probeCovers(x, y)) {
            return false;
        }
        const wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
        Readback* readback = encodeProbe(encoder);
        if (readback == nullptr) {
            return false;
        }
        const wgpu::CommandBuffer commands = encoder.Finish();
        queue.Submit(1, &commands);
        mapProbe(*readback);
        return true;
    }

    void mapTiming(Readback& readback) {
        readback.buffer.MapAsync(
            wgpu::MapMode::Read, 0, 32, kCallbacks,
            [this, &readback, alive = std::weak_ptr<int>(lifetime)](wgpu::MapAsyncStatus status,
                                                                    wgpu::StringView) {
                if (alive.expired()) {
                    return;
                }
                if (status == wgpu::MapAsyncStatus::Success) {
                    u64 ticks[4];
                    std::memcpy(ticks, readback.buffer.GetConstMappedRange(0, 32), 32);
                    if (ticks[3] > ticks[0]) {
                        gpuMilliseconds = double(ticks[3] - ticks[0]) * 1e-6;
                        ++timedFrames;
                    }
                    readback.buffer.Unmap();
                }
                readback.busy = false;
            });
    }

    // ---- Classifying the shell -------------------------------------------------------------

    u32 classifySize = 0;
    wgpu::Texture classifyFrontIds, classifyBehindIds, classifyFrontDepths, classifyScratch;
    wgpu::Texture classifyDepth;
    wgpu::BindGroup peelGroup, frontGroup; // the front pass binds stand-ins for what it writes

    void ensureClassify(u32 size) {
        if (size == classifySize && peelGroup) {
            return;
        }
        classifySize = size;
        const Usage target = Usage::RenderAttachment;
        classifyFrontIds = texture(size, size, kIdFormat,
                                   target | Usage::TextureBinding | Usage::CopySrc, "front ids");
        classifyBehindIds = texture(size, size, kIdFormat, target | Usage::CopySrc, "behind ids");
        classifyFrontDepths =
            texture(size, size, kDepthCopyFormat, target | Usage::TextureBinding, "front depths");
        classifyScratch = texture(size, size, kDepthCopyFormat, target, "behind depths");
        classifyDepth = texture(size, size, kDepthFormat, target, "classify depth");
        peelGroup = makeGroup(device, peelLayout,
                              {bufferEntry(0, slots), textureEntry(1, classifyFrontIds),
                               textureEntry(2, classifyFrontDepths)});
        frontGroup = makeGroup(
            device, peelLayout,
            {bufferEntry(0, slots),
             textureEntry(1, texture(1, 1, kIdFormat, Usage::TextureBinding, "no ids")),
             textureEntry(2, texture(1, 1, kDepthCopyFormat, Usage::TextureBinding, "no depths"))});
    }

    // Each pixel's nearest occurrence, and the nearest other occurrence behind it, in a square
    // view: the front pass, then a peel that keeps only what lies behind the front, as Metal's.
    // Submits the passes and a copy of both id planes into a buffer to map, which it returns.
    // Requests can overlap: each has its own buffer, and the queue orders the rest.
    wgpu::Buffer encodeClassify(const render::ViewState& view, u32 size) {
        ensureGroups();
        ensureClassify(size);
        writeFrame(kClassifySlot, view.uniforms, nullptr);
        resetCounters(false);
        wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
        encodeCull(encoder, false, kClassifySlot);
        for (const bool peel : {false, true}) {
            wgpu::RenderPassColorAttachment attachments[3] = {};
            const wgpu::Texture* textures[2] = {peel ? &classifyBehindIds : &classifyFrontIds,
                                                peel ? &classifyScratch : &classifyFrontDepths};
            for (u32 t = 0; t < 2; ++t) {
                attachments[t + 1].view = textures[t]->CreateView();
                attachments[t + 1].loadOp = wgpu::LoadOp::Clear;
                attachments[t + 1].storeOp = wgpu::StoreOp::Store;
                attachments[t + 1].clearValue = {0, 0, 0, 0};
            }
            wgpu::RenderPassDepthStencilAttachment depthAttachment{};
            depthAttachment.view = classifyDepth.CreateView();
            depthAttachment.depthLoadOp = wgpu::LoadOp::Clear;
            depthAttachment.depthStoreOp = wgpu::StoreOp::Discard;
            depthAttachment.depthClearValue = 0.0f;
            wgpu::RenderPassDescriptor descriptor{};
            descriptor.colorAttachmentCount = 3;
            descriptor.colorAttachments = attachments;
            descriptor.depthStencilAttachment = &depthAttachment;
            wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&descriptor);
            const u32 offset = u32(kClassifySlot * kUniformStride);
            pass.SetBindGroup(0, sceneGroup, 1, &offset);
            pass.SetBindGroup(1, peel ? peelGroup : frontGroup);
            pass.SetIndexBuffer(indices, indexFormat());
            drawPair(pass, {.kind = Kind::Classify, .peel = peel}, 0);
            pass.End();
        }
        const u32 stride = (size * 4 + 255) & ~255u;
        const u64 plane = u64(stride) * size;
        wgpu::Buffer readback = buffer(plane * 2, U::MapRead | U::CopyDst, "classify readback");
        for (u32 t = 0; t < 2; ++t) {
            wgpu::TexelCopyTextureInfo source{};
            source.texture = t == 0 ? classifyFrontIds : classifyBehindIds;
            wgpu::TexelCopyBufferInfo destination{};
            destination.buffer = readback;
            destination.layout.offset = t * plane;
            destination.layout.bytesPerRow = stride;
            destination.layout.rowsPerImage = size;
            const wgpu::Extent3D extent = {size, size, 1};
            encoder.CopyTextureToBuffer(&source, &destination, &extent);
        }
        const wgpu::CommandBuffer commands = encoder.Finish();
        queue.Submit(1, &commands);
        return readback;
    }

    static u64 classifyBytes(u32 size) { return u64((size * 4 + 255) & ~255u) * size * 2; }

    // The mapped planes, unpadded, after which the buffer is unmapped.
    static render::OccurrenceIds decodeClassify(wgpu::Buffer& readback, u32 size) {
        const u32 stride = (size * 4 + 255) & ~255u;
        const u64 plane = u64(stride) * size;
        const auto* bytes =
            static_cast<const u8*>(readback.GetConstMappedRange(0, usize(plane * 2)));
        render::OccurrenceIds result;
        result.front.resize(usize(size) * size);
        result.behind.resize(usize(size) * size);
        for (u32 y = 0; y < size; ++y) {
            std::memcpy(result.front.data() + usize(y) * size, bytes + usize(y) * stride, size * 4);
            std::memcpy(result.behind.data() + usize(y) * size, bytes + plane + usize(y) * stride,
                        size * 4);
        }
        readback.Unmap();
        return result;
    }

    render::OccurrenceIds classify(const render::ViewState& view, u32 size) {
        if (surfaceInstances == 0 || size == 0) {
            return {};
        }
#ifdef __EMSCRIPTEN__
        // The browser cannot wait for the GPU: requestOccurrenceIds is the way there.
        (void)view;
        return {};
#else
        wgpu::Buffer readback = encodeClassify(view, size);
        wait(readback.MapAsync(wgpu::MapMode::Read, 0, usize(classifyBytes(size)),
                               wgpu::CallbackMode::WaitAnyOnly,
                               [](wgpu::MapAsyncStatus, wgpu::StringView) {}));
        return decodeClassify(readback, size);
#endif
    }

    void classifyLater(const render::ViewState& view, u32 size,
                       std::function<void(render::OccurrenceIds)> done) {
        if (surfaceInstances == 0 || size == 0) {
            done({});
            return;
        }
        wgpu::Buffer readback = encodeClassify(view, size);
        readback.MapAsync(wgpu::MapMode::Read, 0, usize(classifyBytes(size)), kCallbacks,
                          [readback, size, done = std::move(done),
                           alive = std::weak_ptr<int>(lifetime)](wgpu::MapAsyncStatus status,
                                                                 wgpu::StringView) mutable {
                              if (!alive.lock()) {
                                  return;
                              }
                              if (status != wgpu::MapAsyncStatus::Success) {
                                  done({});
                                  return;
                              }
                              done(decodeClassify(readback, size));
                          });
    }

    // Draws the offscreen frame and copies it into a buffer to map.
    OffscreenCopy encodeOffscreen(const render::ViewState& view, const render::Overlay* overlay,
                                  bool inSteps, const render::DetailFrame* detail = nullptr) {
        if (!offscreen) {
            offscreen = texture(width, height, outputFormat,
                                Usage::RenderAttachment | Usage::CopySrc, "offscreen");
        }
        if (inSteps) {
            for (u32 step = 0; step < 4; ++step) {
                encodeFrame(offscreen, view, 1, overlay, step, detail);
            }
        } else {
            encodeFrame(offscreen, view, 4, overlay, kNoStep, detail);
        }
        OffscreenCopy r;
        r.width = width;
        r.height = height;
        r.stride = (width * 4 + 255) & ~255u;
        r.swap = outputFormat == Format::RGBA8Unorm;
        r.buffer = buffer(u64(r.stride) * height, U::MapRead | U::CopyDst, "readback");
        wgpu::TexelCopyTextureInfo source{};
        source.texture = offscreen;
        wgpu::TexelCopyBufferInfo destination{};
        destination.buffer = r.buffer;
        destination.layout.bytesPerRow = r.stride;
        const wgpu::Extent3D extent = {width, height, 1};
        wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
        encoder.CopyTextureToBuffer(&source, &destination, &extent);
        const wgpu::CommandBuffer commands = encoder.Finish();
        queue.Submit(1, &commands);
        return r;
    }

    // Blocks until `future` completes. Only native hosts may.
    void wait(const wgpu::Future& future) { instance.WaitAny(future, UINT64_MAX); }

    // The timing queries, used only once the GPU has made them: Metal allows a few counter
    // buffers across the whole system, so making one can fail, as when many pages time their
    // frames at once. Until then, or if it failed, frames go untimed rather than failing too.
    GEO_FOR_SIZE void createTimestamps() {
        static constexpr wgpu::ErrorFilter kFilters[] = {wgpu::ErrorFilter::Validation,
                                                         wgpu::ErrorFilter::OutOfMemory,
                                                         wgpu::ErrorFilter::Internal};
        for (const wgpu::ErrorFilter filter : kFilters) {
            device.PushErrorScope(filter);
        }
        wgpu::QuerySetDescriptor descriptor{};
        descriptor.type = wgpu::QueryType::Timestamp;
        descriptor.count = 4;
        const wgpu::QuerySet queries = device.CreateQuerySet(&descriptor);
        const wgpu::Buffer resolved = buffer(32, U::QueryResolve | U::CopySrc, "timestamps");
        struct Check {
            u32 answered = 0;
            bool failed = false;
        };
        auto check = std::make_shared<Check>();
        for (usize i = 0; i < std::size(kFilters); ++i) {
            const auto answered =
                [this, check, queries, resolved, alive = std::weak_ptr<int>(lifetime)](
                    wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView) {
                    if (!alive.lock()) {
                        return;
                    }
                    check->failed = check->failed || status != wgpu::PopErrorScopeStatus::Success ||
                                    type != wgpu::ErrorType::NoError;
                    if (++check->answered == std::size(kFilters) && !check->failed) {
                        timestamps = queries;
                        timestampResolve = resolved;
                    }
                };
#ifdef __EMSCRIPTEN__
            device.PopErrorScope(wgpu::CallbackMode::AllowSpontaneous, answered);
#else
            wait(device.PopErrorScope(wgpu::CallbackMode::WaitAnyOnly, answered));
#endif
        }
    }
};

GEO_FOR_SIZE Renderer::Renderer() : state_(std::make_unique<State>()) {}
GEO_FOR_SIZE Renderer::~Renderer() = default;

GEO_FOR_SIZE std::unique_ptr<Renderer> Renderer::create(wgpu::Instance instance,
                                                        wgpu::Device device,
                                                        wgpu::TextureFormat outputFormat,
                                                        std::string& error) {
    std::unique_ptr<Renderer> renderer(new Renderer);
    State& s = *renderer->state_;
    s.instance = instance;
    s.device = device;
    s.queue = device.GetQueue();
    s.outputFormat = outputFormat;
    device.GetLimits(&s.limits);
    if (!s.createModules()) {
        error = "The WebGPU shaders could not be compiled.";
        return nullptr;
    }
    s.createLayouts();
    s.createFixedPipelines();
    if (device.HasFeature(wgpu::FeatureName::TimestampQuery)) {
        s.createTimestamps();
    }
    s.style =
        render::makeStyleUniforms(render::styleNamed(render::StyleName::Illustration), {}, 2.0f);
    return renderer;
}

void Renderer::syncScene(const scene::Scene& scene) {
    state_->syncScene(scene);
}

std::shared_ptr<scene::Placement> Renderer::place(u64 size) {
    return state_->allocate(size);
}

void Renderer::write(scene::Placement& placement, u64 offset, std::span<const u8> bytes) {
    state_->write(static_cast<State::GpuPlacement&>(placement), offset, bytes);
}

void Renderer::expect(u64 bytes) {
    State& s = *state_;
    s.ensureCapacity(s.arena->end + ((bytes + 255) & ~u64(255)));
}

void Renderer::syncState(const model::FaceState& state) {
    State& s = *state_;
    if (state.version() == s.stateVersion) {
        return;
    }
    s.stateVersion = state.version();
    const std::span<const OccurrenceState> words = state.occurrenceWords();
    s.words.assign(words.begin(), words.end());
    s.words.resize(s.occurrenceInfo.size(), OccurrenceState{0, 0});
    const std::span<const u8> faces = state.faceBytes();
    std::vector<u8> padded(std::max<usize>((faces.size() + 3) & ~usize(3), 4), 0);
    std::copy(faces.begin(), faces.end(), padded.begin());
    if (!s.faceStates || s.faceStates.GetSize() < padded.size()) {
        s.faceStates = s.buffer(padded.size(), U::Storage | U::CopyDst, "face states");
    }
    s.queue.WriteBuffer(s.faceStates, 0, padded.data(), padded.size());
    s.uploadStates();
    s.planLists();
}

void Renderer::setStyle(const StyleUniforms& style, bool physical) {
    State& s = *state_;
    const bool shadowChanged = (style.shadowOn != 0) != (s.style.shadowOn != 0);
    s.style = style;
    s.physical = physical;
    if (shadowChanged) {
        s.planLists();
    }
}

// Only the groups that changed are written, four bytes each, into the occurrence table.
void Renderer::setShellGroups(std::span<const u32> groupOfOccurrence) {
    State& s = *state_;
    const usize count = std::min(s.shellGroups.size(), groupOfOccurrence.size());
    for (usize i = 0; i < count; ++i) {
        if (s.shellGroups[i] != groupOfOccurrence[i]) {
            s.shellGroups[i] = groupOfOccurrence[i];
            s.queue.WriteBuffer(s.occurrences,
                                i * sizeof(GpuOccurrence) + offsetof(GpuOccurrence, shellGroup),
                                &s.shellGroups[i], sizeof(u32));
        }
    }
}

void Renderer::syncMarks(std::span<const MarkSegment> segments) {
    State& s = *state_;
    if (segments.empty()) {
        s.markBuffer = nullptr; // its memory back once no frame reads it
        s.markGroup = nullptr;
        s.markCapacity = 0;
        s.markCount = 0;
        s.viewMarks = false;
        return;
    }
    if (!s.markModule && !s.createMarkPipelines()) {
        std::fprintf(stderr, "Could not create the annotation marks' pipelines.\n");
        return;
    }
    if (segments.size_bytes() > s.markCapacity) {
        s.markCapacity = std::bit_ceil(u64(segments.size_bytes()));
        s.markBuffer = s.buffer(s.markCapacity, U::Storage | U::CopyDst, "marks");
        s.markGroup = makeGroup(s.device, s.edgeLayout, {bufferEntry(0, s.markBuffer)});
    }
    s.queue.WriteBuffer(s.markBuffer, 0, segments.data(), segments.size_bytes());
    s.markCount = u32(segments.size());
    s.viewMarks = std::any_of(segments.begin(), segments.end(), [](const MarkSegment& m) {
        return (m.flags & kMarkOwn) != 0 && (m.flags & kMarkView) != 0;
    });
}

void Renderer::syncOutlines(std::span<const MarkSegment> segments) {
    State& s = *state_;
    if (segments.empty()) {
        s.outlineBuffer = nullptr;
        s.outlineGroup = nullptr;
        s.outlineCapacity = 0;
        s.outlineCount = 0;
        return;
    }
    if (!s.markModule && !s.createMarkPipelines()) {
        std::fprintf(stderr, "Could not create the annotation marks' pipelines.\n");
        return;
    }
    if (segments.size_bytes() > s.outlineCapacity) {
        s.outlineCapacity = std::bit_ceil(u64(segments.size_bytes()));
        s.outlineBuffer = s.buffer(s.outlineCapacity, U::Storage | U::CopyDst, "outlines");
        s.outlineGroup = makeGroup(s.device, s.edgeLayout, {bufferEntry(0, s.outlineBuffer)});
    }
    s.queue.WriteBuffer(s.outlineBuffer, 0, segments.data(), segments.size_bytes());
    s.outlineCount = u32(segments.size());
}

void Renderer::queryTriangle(const TriangleQuery& query) {
    state_->triangleQuery = query;
}

std::optional<TriangleAnswer> Renderer::triangleAnswer() const {
    const State& s = *state_;
#ifndef __EMSCRIPTEN__
    s.instance.ProcessEvents(); // a readback that has arrived
#endif
    return s.lastAnswer;
}

void Renderer::syncTriangleMarks(std::span<const TriangleMark> selected, bool hovered) {
    State& s = *state_;
    s.triangleHover = hovered;
    if (selected.empty()) {
        s.selectedMarks = nullptr; // its memory back once no frame reads it
        s.selectedMarkGroup = nullptr;
        s.selectedMarkCapacity = 0;
        s.selectedMarkCount = 0;
        return;
    }
    if (!s.makeTriangleTools()) {
        std::fprintf(stderr, "Could not create triangle mode's pipelines.\n");
        return;
    }
    if (selected.size_bytes() > s.selectedMarkCapacity) {
        s.selectedMarkCapacity = std::bit_ceil(u64(selected.size_bytes()));
        s.selectedMarks = s.buffer(s.selectedMarkCapacity, U::Storage | U::CopyDst, "selected");
        s.selectedMarkGroup =
            makeGroup(s.device, s.triangleMarksLayout, {bufferEntry(4, s.selectedMarks)});
    }
    s.queue.WriteBuffer(s.selectedMarks, 0, selected.data(), selected.size_bytes());
    s.selectedMarkCount = u32(selected.size());
}

void Renderer::syncLabels(std::span<const LabelGlyph> glyphs) {
    State& s = *state_;
    s.labelCount = u32(glyphs.size());
    if (glyphs.empty()) {
        return; // the buffer kept, for the next view's
    }
    if (!s.labelAtlas && !s.labelAtlasAsked && s.askLabelAtlas) {
        s.labelAtlasAsked = true;
        s.askLabelAtlas();
    }
    if (glyphs.size_bytes() > s.labelCapacity) {
        s.labelCapacity =
            std::bit_ceil(u64(std::max<usize>(glyphs.size(), 256)) * sizeof(LabelGlyph));
        s.labelBuffer = s.buffer(s.labelCapacity, U::Storage | U::CopyDst, "labels");
        s.makeLabelGroup();
    }
    s.queue.WriteBuffer(s.labelBuffer, 0, glyphs.data(), glyphs.size_bytes());
}

void Renderer::onLabelAtlasNeeded(std::function<void()> ask) {
    state_->askLabelAtlas = std::move(ask);
}

void Renderer::setLabelAtlas(std::span<const u8> pixels) {
    State& s = *state_;
    const usize size = usize(render::kLabelAtlasWidth) * render::kLabelAtlasHeight;
    if (pixels.size() < size || s.labelAtlas) {
        return;
    }
    if (!s.labelModule && !s.createLabelPipelines()) {
        std::fprintf(stderr, "Could not create the labels' pipelines.\n");
        return;
    }
    s.labelAtlas = s.texture(render::kLabelAtlasWidth, render::kLabelAtlasHeight, Format::R8Unorm,
                             Usage::TextureBinding | Usage::CopyDst, "label atlas");
    wgpu::TexelCopyTextureInfo destination{};
    destination.texture = s.labelAtlas;
    wgpu::TexelCopyBufferLayout layout{};
    layout.bytesPerRow = render::kLabelAtlasWidth;
    layout.rowsPerImage = render::kLabelAtlasHeight;
    const wgpu::Extent3D extent = {render::kLabelAtlasWidth, render::kLabelAtlasHeight, 1};
    s.queue.WriteTexture(&destination, pixels.data(), size, &layout, &extent);
    s.labelUniforms = s.buffer(sizeof(LabelUniforms), U::Uniform | U::CopyDst, "label uniforms");
    s.makeLabelGroup();
}

void Renderer::syncLooks(std::span<const u16> lookOfOccurrence, std::span<const u32> palette) {
    State& s = *state_;
    s.looks.assign(lookOfOccurrence.begin(), lookOfOccurrence.end());
    s.palette =
        s.buffer(std::max<usize>(palette.size_bytes(), 12), U::Storage | U::CopyDst, "palette");
    s.queue.WriteBuffer(s.palette, 0, palette.data(), palette.size_bytes());
    s.uploadStates();
    s.planLists();
}

void Renderer::setReducedDetail(bool reduced) {
    state_->reducedDetail = reduced;
}
void Renderer::setTriangleLines(bool shown) {
    State& s = *state_;
    if (s.triangleLines != shown) {
        s.triangleLines = shown;
        s.planLists(); // the lists' indices carry corners while lines are shown
    }
}
u64 Renderer::sceneTriangles() const {
    return state_->triangles;
}
u64 Renderer::sceneEdgeSegments() const {
    return state_->edgeSegments;
}
void Renderer::resize(u32 width, u32 height) {
    state_->resize(width, height);
}
float Renderer::glyphAdvance() const {
    return state_->glyphAdvance;
}

void Renderer::setOverlayAtlas(std::span<const u8> pixels, float glyphAdvance) {
    State& s = *state_;
    if (pixels.size() < usize(kAtlasWidth) * kAtlasHeight) {
        return;
    }
    s.glyphAdvance = glyphAdvance;
    s.atlas = s.texture(kAtlasWidth, kAtlasHeight, Format::R8Unorm,
                        Usage::TextureBinding | Usage::CopyDst, "overlay atlas");
    wgpu::TexelCopyTextureInfo destination{};
    destination.texture = s.atlas;
    wgpu::TexelCopyBufferLayout layout{};
    layout.bytesPerRow = kAtlasWidth;
    layout.rowsPerImage = kAtlasHeight;
    const wgpu::Extent3D extent = {kAtlasWidth, kAtlasHeight, 1};
    s.queue.WriteTexture(&destination, pixels.data(), usize(kAtlasWidth) * kAtlasHeight, &layout,
                         &extent);
    s.overlayUniforms = s.buffer(sizeof(OverlayUniforms), U::Uniform | U::CopyDst, "overlay");
    s.overlayQuads =
        s.buffer(sizeof(OverlayQuad) * kOverlayMaxQuads, U::Storage | U::CopyDst, "overlay quads");
    wgpu::BindGroupEntry sampler{};
    sampler.binding = 3;
    sampler.sampler = s.linearClamp;
    s.overlayGroup = makeGroup(s.device, s.overlayLayout,
                               {bufferEntry(0, s.overlayUniforms), bufferEntry(1, s.overlayQuads),
                                textureEntry(2, s.atlas), sampler});
}
void Renderer::setSamples(u32 samples) {
    state_->samples = std::clamp(samples, 1u, 4u);
}

// From the newest probe that has come back: what the frame before last or so drew. Asking also
// moves the next frames' window here, so a pointer that stops is answered exactly.
std::optional<render::PixelHit> Renderer::readPixel(int x, int y,
                                                    const render::DepthDecoder& depth) const {
    const State& s = *state_;
    s.probeX = x;
    s.probeY = y;
    const State::Probe& p = s.probe;
    u32 id = 0;
    float value = 0.0f;
    bool found = false;
    if (x >= p.x0 && y >= p.y0 && x < p.x0 + i32(p.width) && y < p.y0 + i32(p.height) &&
        !p.ids.empty()) {
        const usize at = usize(y - p.y0) * State::kProbeSize + usize(x - p.x0);
        id = p.ids[at];
        value = p.depths[at];
        found = true;
    }
    for (u32 k = 0; k < State::kProbeSamples && !found; ++k) {
        if (p.samplePixels[k][0] == x && p.samplePixels[k][1] == y) {
            id = p.sampleIds[k];
            value = p.sampleDepths[k];
            found = true;
        }
    }
    if (!found || id == 0) {
        return std::nullopt;
    }
    return render::PixelHit{id, depth.viewDepth(value)};
}

double Renderer::gpuMilliseconds() const {
    return state_->gpuMilliseconds;
}

std::array<u64, 2> Renderer::memoryBytes() const {
    const State& s = *state_;
    u64 buffers = 0, targets = 0;
    for (const wgpu::Buffer* b :
         {&s.frames, &s.styleBuffer, &s.definitions, &s.occurrences, &s.geometry, &s.instances,
          &s.states, &s.faceStates, &s.palette, &s.lists, &s.counters, &s.slots, &s.indices}) {
        buffers += *b ? b->GetSize() : 0;
    }
    const auto texel = [](wgpu::TextureFormat format) -> u64 {
        switch (format) {
        case Format::R8Unorm:
            return 1;
        case Format::RG8Uint:
            return 2;
        case Format::RGBA16Float:
            return 8;
        default:
            return 4;
        }
    };
    for (const wgpu::Texture* t : {&s.color, &s.ids, &s.depthCopy, &s.ink, &s.tags, &s.depth,
                                   &s.shadowMask, &s.occlusionTexture, &s.accum, &s.offscreen}) {
        if (*t) {
            targets += u64(t->GetWidth()) * t->GetHeight() * texel(t->GetFormat());
        }
    }
    return {buffers, targets};
}
bool Renderer::probeCovers(int x, int y) const {
    return state_->probeCovers(x, y);
}
bool Renderer::canRead(int x, int y, u64 since) const {
    const State& s = *state_;
    if (x < 0 || y < 0 || u32(x) >= s.width || u32(y) >= s.height) {
        return true;
    }
    return s.probe.serial >= since && s.probeCovers(x, y);
}
bool Renderer::refreshProbe(int x, int y) {
    return state_->refreshProbe(x, y);
}
std::array<u64, 2> Renderer::probeCounts() const {
    return {state_->probesArrived, state_->probesFailed};
}
std::array<u64, 2> Renderer::probeContents() const {
    const State::Probe& p = state_->probe;
    u64 ids = 0, depths = 0;
    for (usize i = 0; i < p.ids.size(); ++i) {
        ids += p.ids[i] != 0 ? 1 : 0;
        depths += p.depths[i] != 0.0f ? 1 : 0;
    }
    return {ids, depths};
}
u64 Renderer::timedFrames() const {
    return state_->timedFrames;
}

render::OccurrenceIds Renderer::renderOccurrenceIds(const render::ViewState& view, u32 size) {
    return state_->classify(view, size);
}

void Renderer::requestOccurrenceIds(const render::ViewState& view, u32 size,
                                    std::function<void(render::OccurrenceIds)> done) {
#ifdef __EMSCRIPTEN__
    state_->classifyLater(view, size, std::move(done));
#else
    done(state_->classify(view, size));
#endif
}

void Renderer::render(const wgpu::Texture& target, const render::ViewState& view,
                      const render::Overlay* overlay, const render::DetailFrame* detail) {
    state_->encodeFrame(target, view, state_->samples, overlay, kNoStep, detail);
}

void Renderer::renderStep(const wgpu::Texture& target, const render::ViewState& view,
                          const render::Overlay* overlay, u32 step,
                          const render::DetailFrame* detail) {
    state_->encodeFrame(target, view, 1, overlay, std::min(step, 3u), detail);
}

std::vector<u8> Renderer::renderOffscreen(const render::ViewState& view,
                                          const render::Overlay* overlay,
                                          const render::DetailFrame* detail) {
    return renderOffscreen(view, overlay, false, detail);
}

std::vector<u8> Renderer::renderOffscreen(const render::ViewState& view,
                                          const render::Overlay* overlay, bool inSteps,
                                          const render::DetailFrame* detail) {
    State& s = *state_;
    const OffscreenCopy r = s.encodeOffscreen(view, overlay, inSteps, detail);
    s.wait(r.buffer.MapAsync(wgpu::MapMode::Read, 0, usize(r.buffer.GetSize()),
                             wgpu::CallbackMode::WaitAnyOnly,
                             [](wgpu::MapAsyncStatus, wgpu::StringView) {}));
    return decodeOffscreen(r);
}

void Renderer::renderOffscreenAsync(const render::ViewState& view, const render::Overlay* overlay,
                                    std::function<void(std::vector<u8>)> done,
                                    const render::DetailFrame* detail) {
    State& s = *state_;
    OffscreenCopy r = s.encodeOffscreen(view, overlay, false, detail);
    const usize size = usize(r.buffer.GetSize());
    wgpu::Buffer buffer = r.buffer;
    buffer.MapAsync(
        wgpu::MapMode::Read, 0, size, State::kCallbacks,
        [r = std::move(r), done = std::move(done), alive = std::weak_ptr<int>(s.lifetime)](
            wgpu::MapAsyncStatus status, wgpu::StringView) mutable {
            if (!alive.lock()) {
                return;
            }
            done(status == wgpu::MapAsyncStatus::Success ? decodeOffscreen(r) : std::vector<u8>{});
        });
}

} // namespace geo::webgpu
