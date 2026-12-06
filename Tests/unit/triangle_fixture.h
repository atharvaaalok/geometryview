// Triangle mode's ray test, the same on both renderers: a sheet of a mesh file's triangles, seen
// from above, each found by a ray through its middle (triangles_test.mm, webgpu_test.mm).
#pragma once

#include "core/offscreen_view.h"
#include "engine.h"
#include "import.h"
#include "nav/camera.h"
#include "render/backend.h"
#include "render/view.h"
#include "scene/scene.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <doctest/doctest.h>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace geo::test {

/// A wavy sheet of `n` by `n` squares from x, y = 0 to n, each two triangles, as a binary STL
/// file. Waves keep its faces from merging into flat ones the mesh import would join.
struct TriangleSheet {
    static constexpr int kSquares = 40;
    std::vector<std::array<simd_float3, 3>> triangles; // in the file's order

    static float height(int x, int y) {
        return 0.15f * std::sin(0.7f * float(x) + 0.4f * float(y));
    }

    TriangleSheet() {
        const auto at = [](int x, int y) {
            return simd_make_float3(float(x), float(y), height(x, y));
        };
        for (int y = 0; y < kSquares; ++y) {
            for (int x = 0; x < kSquares; ++x) {
                triangles.push_back({at(x, y), at(x + 1, y), at(x + 1, y + 1)});
                triangles.push_back({at(x, y), at(x + 1, y + 1), at(x, y + 1)});
            }
        }
    }

    std::vector<u8> stl() const {
        std::vector<u8> bytes(84 + triangles.size() * 50, 0);
        const u32 count = u32(triangles.size());
        std::memcpy(bytes.data() + 80, &count, 4);
        for (usize t = 0; t < triangles.size(); ++t) {
            u8* facet = bytes.data() + 84 + t * 50;
            for (usize k = 0; k < 3; ++k) {
                const float xyz[3] = {triangles[t][k].x, triangles[t][k].y, triangles[t][k].z};
                std::memcpy(facet + 12 + k * 12, xyz, 12);
            }
        }
        return bytes;
    }

    simd_float3 middle(usize t) const {
        return (triangles[t][0] + triangles[t][1] + triangles[t][2]) / 3.0f;
    }
};

/// How the sheet is drawn: in Technical from straight above by default, flat and still.
struct TriangleLook {
    GeoStyle style = GeoStyleTechnical;
    Vec3 from = simd_make_double3(0, 0, 1); // the direction the camera looks from
    GeoSection section{};
    float span = TriangleSheet::kSquares; // how much of the sheet, about its middle, fills the view
};

/// The sheet imported and drawn, as the engine draws it offscreen.
struct TriangleView {
    static constexpr u32 kWidth = 640, kHeight = 640;
    engine::OffscreenView frame;
    nav::Camera camera;
    nav::Viewport viewport{double(kWidth), double(kHeight)};

    explicit TriangleView(render::Backend& backend, const TriangleSheet& sheet,
                          const TriangleLook& look = {}) {
        char path[] = "/tmp/geotrianglesXXXXXX";
        const int out = mkstemp(path);
        REQUIRE(out >= 0);
        const std::vector<u8> file = sheet.stl();
        import::ImportResult result;
        std::string error;
        REQUIRE_MESSAGE(import::importMesh(file, out, nullptr, result, error), error);
        lseek(out, 0, SEEK_SET);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        REQUIRE_MESSAGE(scene::openCacheFile(out, segments, error), error);
        close(out);
        unlink(path);
        GeoRenderOptions o = geo_default_render_options();
        o.width = kWidth;
        o.height = kHeight;
        o.overlay = false;
        o.look.style = look.style;
        o.look.cast_shadow = false;
        o.look.grain = 0.0f;
        o.look.wobble = 0.0f;
        o.section = look.section;
        REQUIRE_MESSAGE(engine::prepareOffscreen(backend, segments, o, frame, error), error);
        const double middle = 0.5 * TriangleSheet::kSquares, half = 0.5 * look.span;
        const Aabb box{simd_make_double3(middle - half, middle - half, -0.2),
                       simd_make_double3(middle + half, middle + half, 0.2)};
        camera.perspective = false;
        camera.lookAt(box.center() + look.from, box.center(),
                      look.from.z > 0.99 ? simd_make_double3(0, 1, 0) : simd_make_double3(0, 0, 1));
        nav::fit(camera, box, viewport, 1.05);
        // The prepared view's section and lighting kept, seen from this camera.
        render::ViewState view = render::makeView(camera, viewport, frame.scene.bounds().value());
        view.uniforms.edgeFloor = frame.view.uniforms.edgeFloor;
        view.uniforms.aoRadius = frame.view.uniforms.aoRadius;
        view.uniforms.aoSamples = frame.view.uniforms.aoSamples;
        view.uniforms.sectionPlaneCount = frame.view.uniforms.sectionPlaneCount;
        std::copy(std::begin(frame.view.uniforms.sectionPlanes),
                  std::end(frame.view.uniforms.sectionPlanes),
                  std::begin(view.uniforms.sectionPlanes));
        frame.view = view;
    }

    std::array<int, 2> pixelOf(simd_float3 p) const {
        const nav::NdcPoint ndc = camera.project(simd_make_double3(p.x, p.y, p.z), viewport);
        return {int((ndc.x + 1.0) * 0.5 * kWidth), int((1.0 - ndc.y) * 0.5 * kHeight)};
    }

    /// The query for the triangle drawn at `p`, as the core makes it: the line through the point
    /// along the view, among the triangles of the face the frame drew there.
    std::optional<TriangleQuery> queryAt(render::Backend& backend, simd_float3 p,
                                         u32 serial) const {
        const auto [x, y] = pixelOf(p);
        const std::optional<render::PixelHit> hit = backend.readPixel(x, y, frame.view.depth);
        if (!hit) {
            return std::nullopt;
        }
        const std::optional<scene::PickTarget> pick = frame.scene.resolve(hit->id);
        if (!pick) {
            return std::nullopt;
        }
        const scene::Document& document = frame.scene.document(pick->document);
        const format::DefinitionRecord* geometry = document.geometry(0);
        REQUIRE(geometry != nullptr);
        const Vec3 drawn =
            camera.unproject(2.0 * (x + 0.5) / kWidth - 1.0, 1.0 - 2.0 * (y + 0.5) / kHeight,
                             hit->viewDepth, viewport);
        const Vec3 forward = camera.forward();
        TriangleQuery query{};
        query.origin = simd_make_float4(float(drawn.x), float(drawn.y), float(drawn.z), 0.0f);
        query.direction =
            simd_make_float4(float(forward.x), float(forward.y), float(forward.z), 0.0f);
        query.face = pick->face;
        query.occurrence = pick->globalOccurrence;
        query.definition = 0;
        query.meshletCount = geometry->meshletCount;
        query.serial = serial;
        return query;
    }
};

/// Whether the answer's corners are the triangle's, as drawn: within a grid step of the file's.
inline bool sameCorners(const TriangleAnswer& answer, const std::array<simd_float3, 3>& file) {
    const simd_float3 found[3] = {answer.mark.a.xyz, answer.mark.b.xyz, answer.mark.c.xyz};
    for (const simd_float3& corner : file) {
        bool matched = false;
        for (const simd_float3& f : found) {
            matched = matched || simd_distance(f, corner) < 1e-3f;
        }
        if (!matched) {
            return false;
        }
    }
    return true;
}

/// How far a frame's pixel at `p` moved from `before`, summed over its colour channels.
inline int changeAt(const std::vector<u8>& before, const std::vector<u8>& after,
                    std::array<int, 2> p) {
    const usize at = (usize(p[1]) * TriangleView::kWidth + usize(p[0])) * 4;
    int change = 0;
    for (usize c = 0; c < 3; ++c) {
        change += std::abs(int(after[at + c]) - int(before[at + c]));
    }
    return change;
}

} // namespace geo::test
