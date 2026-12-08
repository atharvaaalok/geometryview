// The WebGPU renderer: the Metal renderer's frames, drawn from WGSL ports of its shaders, for the
// universal viewer. It runs natively on Dawn, which tests it against Metal, and in the browser.
//
// Where Metal has mesh shaders, a compute pass culls meshlets and writes the visible ones' indices,
// and one indexed draw per list pulls their vertices from the cache's own records. Where Metal has
// four samples in tile memory, the main pass has one, and antialiasing comes from jittered passes
// at the same four sample positions, accumulated. See ADR 0014.
#pragma once

#include "render/backend.h"
#include "scene/segment.h"

#include <webgpu/webgpu_cpp.h>

#include <array>
#include <memory>
#include <string>

namespace geo::webgpu {

/// Also a SegmentSink: a cache file streamed into it keeps its segments' bytes on the GPU only.
class Renderer final : public render::Backend, public scene::SegmentSink {
public:
    /// Frames are drawn into textures of `outputFormat`. `instance` is waited on by the calls that
    /// block (offscreen renders and classifying the shell), which only native hosts may make. The
    /// device should be created with the adapter's buffer size limits.
    static std::unique_ptr<Renderer> create(wgpu::Instance instance, wgpu::Device device,
                                            wgpu::TextureFormat outputFormat, std::string& error);
    ~Renderer() override;
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void syncScene(const scene::Scene& scene) override;
    void syncState(const model::FaceState& state) override;
    void setStyle(const StyleUniforms& style, bool physical) override;
    void syncLooks(std::span<const u16> lookOfOccurrence, std::span<const u32> palette) override;
    void syncMarks(std::span<const MarkSegment> segments) override;
    void syncOutlines(std::span<const MarkSegment> segments) override;
    void queryTriangle(const TriangleQuery& query) override;
    std::optional<TriangleAnswer> triangleAnswer() const override;
    void syncTriangleMarks(std::span<const TriangleMark> selected, bool hovered) override;
    void syncLabels(std::span<const LabelGlyph> glyphs) override;
    void setShellGroups(std::span<const u32> groupOfOccurrence) override;
    void setReducedDetail(bool reduced) override;
    void setTriangleLines(bool shown) override;
    u64 sceneTriangles() const override;
    u64 sceneEdgeSegments() const override;
    void resize(u32 width, u32 height) override;
    float glyphAdvance() const override;
    std::optional<render::PixelHit> readPixel(int x, int y,
                                              const render::DepthDecoder& depth) const override;
    bool canRead(int x, int y, u64 since) const override;
    render::OccurrenceIds renderOccurrenceIds(const render::ViewState& view, u32 size) override;
    void requestOccurrenceIds(const render::ViewState& view, u32 size,
                              std::function<void(render::OccurrenceIds)> done) override;
    std::vector<u8> renderOffscreen(const render::ViewState& view,
                                    const render::Overlay* overlay = nullptr,
                                    const render::DetailFrame* detail = nullptr) override;

    std::shared_ptr<scene::Placement> place(u64 size) override;
    void write(scene::Placement& placement, u64 offset, std::span<const u8> bytes) override;
    /// Makes room for a streamed file's geometry at once, so the buffer is not grown, and
    /// copied, segment by segment.
    void expect(u64 size) override;

    /// Draws a frame into `target`, which must be the size last given to `resize`, with a detail
    /// view in its square if one is given.
    void render(const wgpu::Texture& target, const render::ViewState& view,
                const render::Overlay* overlay = nullptr,
                const render::DetailFrame* detail = nullptr);

    /// Jittered samples per frame, from 1 to 4. Offscreen renders always take 4.
    void setSamples(u32 samples);

    /// Draws step `step`, from 0 to 3, of a still view's four samples, one a frame, so a frame
    /// costs one sample: after step 3, `target` holds what `render` with four samples draws.
    void renderStep(const wgpu::Texture& target, const render::ViewState& view,
                    const render::Overlay* overlay, u32 step,
                    const render::DetailFrame* detail = nullptr);
    /// An offscreen render drawn in those four steps rather than at once, for tests.
    std::vector<u8> renderOffscreen(const render::ViewState& view, const render::Overlay* overlay,
                                    bool inSteps, const render::DetailFrame* detail = nullptr);

    /// Renders as renderOffscreen does but hands the pixels to `done` once the GPU has drawn
    /// them, rather than waiting: the browser cannot wait. `done` gets no pixels if the readback
    /// failed, and is never called once the renderer is gone. Natively it runs from
    /// Instance::ProcessEvents.
    void renderOffscreenAsync(const render::ViewState& view, const render::Overlay* overlay,
                              std::function<void(std::vector<u8>)> done,
                              const render::DetailFrame* detail = nullptr);

    /// The overlay's text: coverage, one byte per pixel, kAtlasWidth by kAtlasHeight, as the
    /// host draws it, and a glyph's advance in atlas pixels. Until it is given, no overlay draws.
    void setOverlayAtlas(std::span<const u8> pixels, float glyphAdvance);

    /// The labels' atlas (render/label_glyphs.h): kLabelAtlasWidth by kLabelAtlasHeight bytes of
    /// its field, decoded from label_atlas.png by the host. `ask` is called once, the first time
    /// there are labels to draw, to have the host read it; until it is given, no labels draw.
    void onLabelAtlasNeeded(std::function<void()> ask);
    void setLabelAtlas(std::span<const u8> pixels);

    /// The GPU time of the latest frame timed, from timestamps, where the device has them, and
    /// how many frames have been timed so far.
    double gpuMilliseconds() const;
    u64 timedFrames() const;
    /// GPU memory the renderer holds, in bytes: buffers, then render targets.
    std::array<u64, 2> memoryBytes() const;
    /// Whether the newest probe answers `readPixel` at a point. Each frame drawn takes one where
    /// `readPixel` last asked; while nothing is drawn, `refreshProbe` copies one out of the frame
    /// already drawn, so hover and clicks follow a pointer over a still view.
    bool probeCovers(int x, int y) const;
    /// Moves the probe to a point and, unless the newest answers there, copies one around it out
    /// of the frame already drawn; true while one is on its way.
    bool refreshProbe(int x, int y);
    /// Hover probes that have come back, and those whose readback failed.
    std::array<u64, 2> probeCounts() const;
    /// Pixels of the newest probe window with an id, and with a depth, for diagnosing readbacks.
    std::array<u64, 2> probeContents() const;

private:
    Renderer();
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace geo::webgpu
