// Triangle mode's ray test and marks, in Metal: a ray through each triangle's middle finds that
// triangle, and what it finds is drawn as hovered, as selected marks are. See triangle_fixture.h;
// webgpu_test.mm runs the same on WebGPU.

#include "gpu/renderer.h"
#include "model/face_state.h"
#include "model/triangles.h"
#include "triangle_fixture.h"

#import <Metal/Metal.h>

#include <doctest/doctest.h>

using namespace geo;

TEST_CASE("a ray through a triangle's middle finds that triangle, and draws it as hovered") {
    @autoreleasepool {
        std::unique_ptr<gpu::Renderer> renderer =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(renderer != nullptr);
        const test::TriangleSheet sheet;
        test::TriangleView view(*renderer, sheet);
        model::FaceState state;
        state.resize(view.frame.scene.faceCounts());
        renderer->syncState(state);
        const std::vector<u8> plain = renderer->renderOffscreen(view.frame.view, nullptr);

        u32 serial = 0;
        int found = 0, tried = 0;
        for (usize t = 0; t < sheet.triangles.size(); t += 37) {
            CAPTURE(t);
            const std::optional<TriangleQuery> query =
                view.queryAt(*renderer, sheet.middle(t), ++serial);
            REQUIRE(query.has_value());
            renderer->queryTriangle(*query);
            renderer->renderOffscreen(view.frame.view, nullptr);
            const std::optional<TriangleAnswer> answer = renderer->triangleAnswer();
            REQUIRE(answer.has_value());
            CHECK(answer->serial == serial);
            ++tried;
            found += answer->found == 1 && test::sameCorners(*answer, sheet.triangles[t]) ? 1 : 0;
        }
        CHECK(found == tried);

        // Drawn as hovered once the pointer is over it; nothing else in the frame changes.
        const simd_float3 middle = sheet.middle(901);
        renderer->queryTriangle(*view.queryAt(*renderer, middle, ++serial));
        renderer->syncTriangleMarks({}, true);
        const std::vector<u8> hovered = renderer->renderOffscreen(view.frame.view, nullptr);
        CHECK(test::changeAt(plain, hovered, view.pixelOf(middle)) > 30);
        CHECK(test::changeAt(plain, hovered, view.pixelOf(sheet.middle(100))) == 0);
        renderer->syncTriangleMarks({}, false);
        CHECK(renderer->renderOffscreen(view.frame.view, nullptr) == plain);

        // A selected triangle is drawn from its mark.
        model::PickedTriangle picked{{0, 0, 0}, 0, 0, sheet.triangles[200]};
        const TriangleMark mark = model::markOf(picked, kTriangleMarkSelected);
        renderer->syncTriangleMarks({&mark, 1}, false);
        const std::vector<u8> selected = renderer->renderOffscreen(view.frame.view, nullptr);
        CHECK(test::changeAt(plain, selected, view.pixelOf(sheet.middle(200))) > 30);
        CHECK(test::changeAt(plain, selected, view.pixelOf(sheet.middle(901))) == 0);
    }
}
