// Tangent edges on a STEP model, in Metal: drawn all along, thinner and lighter than creases, at a
// crease's weight where they border a hidden or ghosted face, and never dashed as a ghost's lines.
// See tangent_fixture.h; webgpu_test.mm draws the same views on WebGPU and compares them.

#if defined(GEO_TEST_WORKER_PATH)

#include "core/look_state.h"
#include "gpu/renderer.h"
#include "model/face_state.h"
#include "tangent_fixture.h"

#import <Metal/Metal.h>

#include <doctest/doctest.h>
#include <unistd.h>

using namespace geo;

TEST_CASE("tangent edges are drawn all along, lighter than creases, at full weight as a rim") {
    @autoreleasepool {
        const std::string blob = test::importTangentBlock(GEO_TEST_WORKER_PATH);
        std::unique_ptr<gpu::Renderer> renderer =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(renderer != nullptr);
        // Technical: black ink on white faces, so a line's darkness is its ink.
        test::TangentView view(*renderer, blob, GeoStyleTechnical);
        unlink(blob.c_str());
        model::FaceState state;
        state.resize(view.frame.scene.faceCounts());
        renderer->syncState(state);
        const auto draw = [&] { return renderer->renderOffscreen(view.frame.view, nullptr); };
        const auto marked = [&](const std::vector<u8>& bgra, const double (&line)[2], int below) {
            return view.darker(bgra, line[0], line[1], below);
        };

        // Before, a tangent edge drew nothing unless its face was highlighted.
        const std::vector<u8> plain = draw();
        for (const auto* line : {&test::kTopTangent, &test::kFrontTangent}) {
            CHECK(marked(plain, *line, 200) > 0.9); // drawn all along
            CHECK(marked(plain, *line, 40) < 0.1);  // and lighter than a crease
        }
        CHECK(marked(plain, test::kBottomCrease, 40) > 0.9);

        // The top fillet hidden or ghosted: its borders are the rims of what it opened, inked
        // as creases are.
        const auto [fx, fy] = view.pixelOf(test::frontFillet());
        const auto hit = renderer->readPixel(fx, fy, view.frame.view.depth);
        REQUIRE(hit.has_value());
        const auto fillet = view.frame.scene.resolve(hit->id);
        REQUIRE(fillet.has_value());
        const model::Target target{fillet->globalOccurrence, fillet->face};
        for (const u8 flag : {u8(kStateHidden), u8(kStateGhost)}) {
            CAPTURE(flag);
            state.set(target, flag, true);
            renderer->syncState(state);
            const std::vector<u8> opened = draw();
            CHECK(marked(opened, test::kTopTangent, 40) > 0.9);
            CHECK(marked(opened, test::kFrontTangent, 40) > 0.9);
            state.set(target, flag, false);
        }

        // The block a ghost of dashed lines only: its crease is dashed, its tangents are not.
        engine::LookState looks;
        GeoLook look = test::TangentView::options(GeoStyleTechnical).look;
        look.ghost_style = GeoGhostLines;
        looks.set(engine::lookSettings(look));
        looks.apply(*renderer, view.frame.scene);
        state.set({fillet->globalOccurrence, model::Target::kWholeOccurrence}, kStateGhost, true);
        renderer->syncState(state);
        const std::vector<u8> ghost = draw();
        CHECK(marked(ghost, test::kBottomCrease, 200) > 0.3); // 0.6: the dashes and gaps
        CHECK(marked(ghost, test::kTopTangent, 200) < 0.05);
        CHECK(marked(ghost, test::kFrontTangent, 200) < 0.05);
    }
}

// A body meshed in slices meets itself along the slices' shared edges: they must pair as a body
// meshed whole does, or a tangent edge would show as a crease where slices meet.
TEST_CASE("a body meshed in slices draws its tangent edges as one meshed whole") {
    @autoreleasepool {
        const std::string whole = test::importTangentBlock(GEO_TEST_WORKER_PATH);
        const std::string sliced = test::importTangentBlock(GEO_TEST_WORKER_PATH, 1);
        std::unique_ptr<gpu::Renderer> renderer =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(renderer != nullptr);
        for (const std::string& blob : {whole, sliced}) {
            CAPTURE(blob == sliced);
            test::TangentView view(*renderer, blob, GeoStyleTechnical);
            model::FaceState state;
            state.resize(view.frame.scene.faceCounts());
            renderer->syncState(state);
            const std::vector<u8> plain = renderer->renderOffscreen(view.frame.view, nullptr);
            CHECK(view.darker(plain, test::kTopTangent[0], test::kTopTangent[1], 200) > 0.9);
            CHECK(view.darker(plain, test::kTopTangent[0], test::kTopTangent[1], 40) < 0.1);
            CHECK(view.darker(plain, test::kFrontTangent[0], test::kFrontTangent[1], 40) < 0.1);
        }
        unlink(whole.c_str());
        unlink(sliced.c_str());
    }
}

#endif
