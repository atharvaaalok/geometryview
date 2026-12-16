// Faces of two bodies lying in one plane and facing one way, drawn by the real GPU: the body that
// comes first shows all over what they share, whichever way they are cut into triangles, turned or
// seen, and no line is drawn inside it (render/ties.h). And cuts through bodies that hold the same
// points: whatever lies behind, the cut is a face of the first of them.
#include "gpu/renderer.h"
#include "model/face_state.h"
#include "render/view.h"
#include "ties_fixture.h"

#import <Metal/Metal.h>
#include <doctest/doctest.h>
#include <random>

using namespace geo;

namespace {

constexpr u32 kWidth = 480;
constexpr u32 kHeight = 300;

struct TiedStage {
    std::unique_ptr<gpu::Renderer> renderer;
    nav::Viewport viewport{double(kWidth), double(kHeight)};
    scene::Scene scene;
    model::FaceState state;
    Aabb bounds{};

    explicit TiedStage(scene::Scene drawn) : scene(std::move(drawn)) {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        const bool hasDevice = device != nil; // doctest cannot print an Objective-C pointer
        REQUIRE(hasDevice);
        renderer = gpu::Renderer::create(device, GEO_TEST_SHADER_LIBRARY);
        REQUIRE(renderer != nullptr);
        renderer->syncScene(scene);
        state.resize(scene.faceCounts());
        renderer->syncState(state);
        renderer->resize(kWidth, kHeight);
        bounds = scene.bounds().value();
    }

    void draw(const nav::Camera& camera, const render::Section& section = {}) {
        view_ = render::makeView(camera, viewport, bounds);
        render::applySection(section, bounds, view_.uniforms);
        pixels_ = renderer->renderOffscreen(view_);
    }

    // Which document a pixel shows, as the pointer finds it, or -1.
    int shownAt(int x, int y) const {
        const std::optional<render::PixelHit> hit = renderer->readPixel(x, y, view_.depth);
        const std::optional<scene::PickTarget> target = hit ? scene.resolve(hit->id) : std::nullopt;
        return target ? int(target->document) : -1;
    }

    // Whether a pixel's surface is as far as a point it shows.
    bool isAt(int x, int y, Vec3 point, const nav::Camera& camera) const {
        const std::optional<render::PixelHit> hit = renderer->readPixel(x, y, view_.depth);
        return hit &&
               std::abs(hit->viewDepth - simd_dot(point - camera.position, camera.forward())) < 0.5;
    }

    bool inkAt(int x, int y, int below = 200) const {
        return test::isInk(pixels_, kWidth, x, y, below);
    }

private:
    render::ViewState view_{};
    std::vector<u8> pixels_;
};

} // namespace

TEST_CASE("where bodies' faces lie in one plane, the first body shows over all of it") {
    @autoreleasepool {
        const auto check = [](const std::vector<test::TiedBox>& boxes,
                              const test::TiedFrame& frame) {
            TiedStage stage(test::tiedScene(boxes, frame));
            test::TiedCount count[2];
            for (const nav::Camera& camera :
                 test::tiedViews(stage.bounds, frame, stage.viewport, 60)) {
                stage.draw(camera);
                test::countTied(count[camera.perspective], boxes, frame, camera, stage.viewport, 3,
                                [&](int x, int y, const test::TiedHit& hit) {
                                    return stage.shownAt(x, y) == hit.box;
                                });
            }
            for (const test::TiedCount& c : count) {
                CAPTURE(c.shown);
                CHECK(c.tied > 20000);
                CHECK(c.wrong == 0);
            }
        };
        // Along the axes their planes are stored alike; turned, each is rounded to a grid of its
        // own, and far from the origin placed more coarsely too.
        test::TiedFrame far = test::turnedFrame();
        far.origin = simd_make_double3(4000.0, -2500.0, 900.0);
        SUBCASE("boards") { check(test::tiedBoards(), {}); }
        SUBCASE("boards turned") { check(test::tiedBoards(), test::turnedFrame()); }
        SUBCASE("boards turned, far from the origin") { check(test::tiedBoards(), far); }
        SUBCASE("copies") { check(test::tiedCopies(), {}); }
        SUBCASE("copies turned") { check(test::tiedCopies(), test::turnedFrame()); }
        SUBCASE("revisions") { check(test::tiedRevisions(), {}); }
        SUBCASE("revisions turned") { check(test::tiedRevisions(), test::turnedFrame()); }
        SUBCASE("let in") { check(test::tiedLetIn(), {}); }
        SUBCASE("let in, turned") { check(test::tiedLetIn(), test::turnedFrame()); }
    }
}

// Giving way hides nothing thin: a label on a body that gives way, whose box reaches into that
// body's where the two are turned, shows over it wherever it is.
TEST_CASE("a thin label on a body that gives way to another shows") {
    @autoreleasepool {
        for (const test::TiedFrame& frame : {test::TiedFrame{}, test::turnedFrame()}) {
            TiedStage stage(test::tiedScene(test::tiedLabel(), frame));
            test::TiedCount count;
            u64 label = 0;
            for (const nav::Camera& camera :
                 test::tiedViews(stage.bounds, frame, stage.viewport, 60)) {
                stage.draw(camera);
                test::countTied(
                    count, test::tiedLabel(), frame, camera, stage.viewport, 3,
                    [&](int x, int y, const test::TiedHit& hit) {
                        label += hit.box == 2 ? 1 : 0;
                        return stage.shownAt(x, y) == hit.box;
                    },
                    0.005);
            }
            CHECK(label > 20000);
            CHECK(count.wrong == 0);
        }
    }
}

// A finding's region or a result drawn on a part's own surface needs no lift of its own: an
// annotation's mesh shows over the part wherever their faces lie in one plane, though the part
// comes first and is far larger, so that the two are stored to very different grids.
TEST_CASE("an annotation's mesh on a part's own surface shows over it") {
    @autoreleasepool {
        const std::vector<test::TiedBox> boxes{{{0, 0, 0}, {200, 120, 10}},
                                               {{80, 50, 9}, {110, 75, 10}}};
        for (const test::TiedFrame& frame : {test::TiedFrame{}, test::turnedFrame()}) {
            scene::Scene scene = test::tiedScene(boxes, frame);
            scene.document(1).setAnnotation(true);
            TiedStage stage(std::move(scene));
            test::TiedCount count;
            for (const nav::Camera& camera :
                 test::tiedViews(stage.bounds, frame, stage.viewport, 60)) {
                stage.draw(camera);
                test::countTied(count, boxes, frame, camera, stage.viewport, 2,
                                [&](int x, int y, const test::TiedHit& hit) {
                                    // Elsewhere the mesh may reach past its edge by a line.
                                    return hit.met != 3 || stage.shownAt(x, y) == 1;
                                });
            }
            CHECK(count.tied > 10000);
            CHECK(count.wrong == 0);
        }
    }
}

// Nor does a line run where bodies take turns, whole or cut open.
TEST_CASE("no line is drawn inside what bodies' faces share") {
    @autoreleasepool {
        const std::vector<test::TiedBox> boxes = test::tiedBoards();
        for (const test::TiedFrame& frame : {test::TiedFrame{}, test::turnedFrame()}) {
            TiedStage stage(test::tiedScene(boxes, frame));
            test::drawInkOnly(*stage.renderer, u32(boxes.size()));
            // The half from y = 30 on, as if the boards were cut there; its own side is hatched.
            render::Section cut;
            REQUIRE(cut.addPlane(frame.toWorld(simd_make_double3(0, 30, 0)), -frame.axes[1]));
            std::vector<test::TiedBox> halves = boxes;
            for (test::TiedBox& half : halves) {
                half.lo[1] = 30.0;
            }
            for (const bool whole : {true, false}) {
                CAPTURE(whole);
                test::TiedCount count;
                for (const nav::Camera& camera :
                     test::tiedViews(stage.bounds, frame, stage.viewport, 60)) {
                    stage.draw(camera, whole ? render::Section{} : cut);
                    test::countTied(count, whole ? boxes : halves, frame, camera, stage.viewport, 1,
                                    [&](int x, int y, const test::TiedHit& hit) {
                                        return (!whole && hit.side == 2) || !stage.inkAt(x, y);
                                    });
                }
                CHECK(count.tied > 200000);
                CHECK(count.wrong == 0);
            }
        }
    }
}

// A cut is solid wherever it lies inside a body, however many hold the same point and whatever they
// stand on or lie in: the face is the first's, to its own edges, not a far wall seen through it.
TEST_CASE("a cut through bodies that overlap is a face of the first that holds it") {
    @autoreleasepool {
        for (const test::TiedCut& cut : test::tiedCuts()) {
            for (const test::TiedFrame& frame : {test::TiedFrame{}, test::turnedFrame()}) {
                CAPTURE(std::string(cut.name));
                CAPTURE(frame.origin.x);
                TiedStage stage(test::tiedScene(cut, frame));
                test::TiedCount count;
                std::mt19937 random(11);
                for (const nav::Camera& camera :
                     test::tiedViews(stage.bounds, frame, stage.viewport, 48)) {
                    const std::vector<test::TiedPlane> planes =
                        test::tiedPlanes(cut, frame, camera, random);
                    render::Section section;
                    for (const test::TiedPlane& plane : planes) {
                        REQUIRE(section.addPlane(plane.point, plane.normal));
                    }
                    stage.draw(camera, section);
                    test::countCut(count, cut, frame, planes, camera, stage.viewport, 3,
                                   [&](int x, int y, int body, Vec3 point) {
                                       return stage.shownAt(x, y) == body &&
                                              stage.isAt(x, y, point, camera);
                                   });
                }
                CAPTURE(count.shown);
                CAPTURE(count.tied);
                CHECK(count.tied > 10000);
                CHECK(count.wrong == 0);
            }
        }
    }
}

// Nor does anything show through a cut face but its hatching: not a speck where an edge of another
// body, hidden behind it, runs away from the cut, nor a line where one runs along close behind.
TEST_CASE("no line shows through a cut face") {
    @autoreleasepool {
        for (const test::TiedCut& cut : test::tiedCuts()) {
            for (const test::TiedFrame& frame : {test::TiedFrame{}, test::turnedFrame()}) {
                CAPTURE(std::string(cut.name));
                CAPTURE(frame.origin.x);
                TiedStage stage(test::tiedScene(cut, frame));
                test::drawInkOnly(*stage.renderer, u32(cut.boxes.size()));
                test::TiedCount count;
                std::mt19937 random(12);
                for (const nav::Camera& camera :
                     test::tiedViews(stage.bounds, frame, stage.viewport, 48)) {
                    const std::vector<test::TiedPlane> planes =
                        test::tiedPlanes(cut, frame, camera, random);
                    render::Section section;
                    for (const test::TiedPlane& plane : planes) {
                        REQUIRE(section.addPlane(plane.point, plane.normal));
                    }
                    stage.draw(camera, section);
                    // Darker than the hatching, which is never under 180 here.
                    test::countCut(
                        count, cut, frame, planes, camera, stage.viewport, 1,
                        [&](int x, int y, int, Vec3) { return !stage.inkAt(x, y, 160); });
                }
                CAPTURE(count.shown);
                CHECK(count.tied > 10000);
                CHECK(count.wrong == 0);
            }
        }
    }
}
