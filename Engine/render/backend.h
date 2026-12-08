// What the engine asks of a GPU renderer, whatever API it draws with: Metal on the Mac, WebGPU in
// the universal viewer. Drawing a frame to the screen is not here, since each platform hands the
// renderer its own kind of drawable; everything the engine's logic needs is.
#pragma once

#include "base/types.h"
#include "model/face_state.h"
#include "render/overlay.h"
#include "render/view.h"
#include "scene/scene.h"
#include "shaders/shared/gpu_types.h"

#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace geo::render {

/// The rendered surface at one pixel.
struct PixelHit {
    u32 id;
    double viewDepth;
};

/// For classifying the shell: per pixel of a square view, the nearest occurrence and the nearest
/// other occurrence behind it, as global index plus one, or zero for none.
struct OccurrenceIds {
    std::vector<u32> front, behind;
};

class Backend {
public:
    virtual ~Backend() = default;

    /// Brings GPU tables up to date with `scene`, without waiting for the GPU.
    virtual void syncScene(const scene::Scene& scene) = 0;

    /// Uploads hidden, ghosted and selected flags if they changed since the last call.
    virtual void syncState(const model::FaceState& state) = 0;

    /// Sets the style for the frames that follow. `physical` chooses the studio light over flat
    /// bands.
    virtual void setStyle(const StyleUniforms& style, bool physical) = 0;

    /// Sets each occurrence's look, in global order, and the palette: three texels per look.
    virtual void syncLooks(std::span<const u16> lookOfOccurrence, std::span<const u32> palette) = 0;

    /// Sets the annotation marks drawn, replacing those set before; none draws none and holds no
    /// memory for them.
    virtual void syncMarks(std::span<const MarkSegment> segments) = 0;

    /// Sets the outlines of drawings' meshes seen from this view, drawn as the marks are, their
    /// patterns first as the marks' are, replacing those set before; none draws none.
    virtual void syncOutlines(std::span<const MarkSegment> segments) = 0;

    /// Sets the labels drawn over the frames that follow, in pixels of the view, replacing those
    /// set before; none draws none. The labels' atlas is read the first time there are any.
    virtual void syncLabels(std::span<const LabelGlyph> glyphs) = 0;

    /// Sets which separate assembly each occurrence is classified with for see-through, in global
    /// order, 0 for none. Views with FrameUniforms.classifyGroup set draw only that group. Syncing
    /// the scene sets every occurrence back to 0.
    virtual void setShellGroups(std::span<const u32> groupOfOccurrence) = 0;

    /// Triangle mode (ADR 0021): runs a ray test for the triangle under the pointer with the next
    /// frame drawn, replacing one not yet run. Its answer comes back as the frame's ids do.
    virtual void queryTriangle(const TriangleQuery& query) = 0;
    /// The answer to the newest ray test that has come back, if any.
    virtual std::optional<TriangleAnswer> triangleAnswer() const = 0;
    /// The selected triangles to draw, and whether the newest test's triangle is drawn as hovered.
    /// With none of either, nothing is bound or drawn.
    virtual void syncTriangleMarks(std::span<const TriangleMark> selected, bool hovered) = 0;

    /// While set, frames leave out feature edges and the cast shadow, for heavy scenes in motion.
    virtual void setReducedDetail(bool reduced) = 0;

    /// While set, frames ink each triangle's sides on the faces they draw, to show how surfaces
    /// are tessellated; reduced detail leaves them out too. Off at first.
    virtual void setTriangleLines(bool shown) = 0;

    /// Triangles and edge segments drawn for the scene, counting every instance.
    virtual u64 sceneTriangles() const = 0;
    virtual u64 sceneEdgeSegments() const = 0;

    /// Allocates targets for this size, if it changed. Sizes are in pixels.
    virtual void resize(u32 width, u32 height) = 0;

    /// A glyph's advance in the overlay atlas, in atlas pixels.
    virtual float glyphAdvance() const = 0;

    /// The ids and depth the most recent frame drew at a pixel, or nothing outside the viewport or
    /// where nothing was drawn. The Metal renderer reads its own CPU-visible copy; a renderer that
    /// can only read back asynchronously answers with what its latest probe found.
    virtual std::optional<PixelHit> readPixel(int x, int y, const DepthDecoder& depth) const = 0;

    /// Whether `readPixel` at a point answers from the live frame numbered `since` or a later one
    /// (ViewState::serial), so that nothing there means nothing drawn there: once that frame has
    /// finished, for a renderer that reads its own copy; once a probe taken from it covers the
    /// point, for one that reads back. A point off the view always does.
    virtual bool canRead(int x, int y, u64 since) const = 0;

    /// Renders the occurrence ids of a square view, `size` pixels wide, and waits for them.
    virtual OccurrenceIds renderOccurrenceIds(const ViewState& view, u32 size) = 0;

    /// The same ids, handed to `done`: at once by a renderer that can wait for the GPU, or once
    /// they are read back, a frame or more later, by one that cannot. `done` is never called
    /// after the renderer is gone.
    virtual void requestOccurrenceIds(const ViewState& view, u32 size,
                                      std::function<void(OccurrenceIds)> done) {
        done(renderOccurrenceIds(view, size));
    }

    /// Renders and returns BGRA pixels, for snapshots and tests, with a detail view in its square
    /// if one is given. Blocks until done.
    virtual std::vector<u8> renderOffscreen(const ViewState& view, const Overlay* overlay = nullptr,
                                            const DetailFrame* detail = nullptr) = 0;
};

} // namespace geo::render
