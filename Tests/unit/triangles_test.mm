// Each triangle's sides, inked while they are shown: triangles_fixture.h. The matching case in
// webgpu_test.mm checks the WebGPU renderer the same way.

#include "gpu/renderer.h"
#include "triangles_fixture.h"

#import <Metal/Metal.h>

#include <doctest/doctest.h>

using namespace geo;

TEST_CASE("each triangle's sides are inked while shown, only where they show") {
    @autoreleasepool {
        std::unique_ptr<gpu::Renderer> renderer =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(renderer != nullptr);
        const test::LineCheck check = test::checkTriangleLines(*renderer);
        CAPTURE(check.worst);
        CAPTURE(check.sides);
        CAPTURE(check.away);
        MESSAGE("a dense mesh's tint: ", check.tint);
        CHECK(check.sides == 40);
        CHECK(check.faint == 0);
        CHECK(check.drawnWhenOff == 0);
        CHECK(check.away > 10000);
        CHECK(check.changed == 0);
        // A mesh too dense to draw line by line is tinted, not inked over.
        CHECK(check.tint > 0.03);
        CHECK(check.tint < 0.3);
    }
}
