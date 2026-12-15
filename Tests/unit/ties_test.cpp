// Which body shows where faces of two lie in one plane: the order render/ties.h gives them.
#include "render/ties.h"
#include "shaders/shared/gpu_types.h"
#include "ties_fixture.h"

#include <bit>
#include <cmath>
#include <doctest/doctest.h>
#include <random>

using namespace geo;

namespace {

render::TieBody body(std::array<double, 3> lo, std::array<double, 3> hi, double step = 0.001) {
    return {{simd_make_double3(lo[0], lo[1], lo[2]), simd_make_double3(hi[0], hi[1], hi[2])}, step};
}

std::vector<u32> ranks(const std::vector<render::TieBody>& bodies) {
    std::vector<u32> out;
    for (const render::Tie& tie : render::breakTies(bodies)) {
        out.push_back(tie.rank);
    }
    return out;
}

u32 rankOf(u32 packed) {
    return packed >> kOccurrenceTieShift & kMaxTieRank;
}

// What the shader reads back from the top half of the flags.
float giveOf(u32 packed) {
    const u32 bits = packed >> 16;
    const u32 exponent = bits >> 10, fraction = bits & 0x3FF;
    return exponent == 0 ? std::ldexp(float(fraction), -24)
                         : std::ldexp(float(1024 + fraction), int(exponent) - 25);
}

} // namespace

TEST_CASE("bodies that share space are ordered, and those that touch or stand apart are not") {
    using V = std::vector<u32>;
    CHECK(ranks({}) == V{});
    CHECK(ranks({body({0, 0, 0}, {1, 1, 1})}) == V{0});
    // Apart; side by side, sharing a face; one on the other.
    CHECK(ranks({body({0, 0, 0}, {1, 1, 1}), body({2, 0, 0}, {3, 1, 1})}) == V{0, 0});
    CHECK(ranks({body({0, 0, 0}, {1, 1, 1}), body({1, 0, 0}, {2, 1, 1})}) == V{0, 0});
    CHECK(ranks({body({0, 0, 0}, {9, 9, 1}), body({2, 2, 1}, {3, 3, 1.01})}) == V{0, 0});
    // Overlapping, the file's order; and the smallest rank free, so a row of boards each reaching
    // into the next alternates.
    CHECK(ranks({body({0, 0, 0}, {3, 1, 1}), body({2, 0, 0}, {5, 1, 1})}) == V{0, 1});
    CHECK(ranks({body({0, 0, 0}, {3, 1, 1}), body({2, 0, 0}, {5, 1, 1}), body({4, 0, 0}, {7, 1, 1}),
                 body({6, 0, 0}, {9, 1, 1})}) == V{0, 1, 0, 1});
    // Copies, each behind the last.
    const render::TieBody copy = body({0, 0, 0}, {1, 1, 1});
    CHECK(ranks({copy, copy, copy, copy}) == V{0, 1, 2, 3});
    // A flat patch has no inside to share: lying on a face is enough.
    CHECK(ranks({body({0, 0, 0}, {9, 9, 1}), body({2, 2, 1}, {3, 3, 1})}) == V{0, 1});
    // One with nothing to draw takes no part.
    CHECK(ranks({copy, render::TieBody{Aabb{}, 0.0}, copy}) == V{0, 0, 1});
}

TEST_CASE("bodies that nearly coincide give way by what both are rounded to") {
    const render::TieBody part = body({0, 0, 0}, {100, 50, 20}, 0.002);
    const render::TieBody revision = body({0, 0, 0}, {103, 50, 20}, 0.003);
    std::vector<render::Tie> ties = render::breakTies(std::vector{part, revision, part});
    CHECK(ties[0].give == 0.0f);
    CHECK(ties[1].give == doctest::Approx(0.005));
    // The third clears both: its own step and the second's, past where the second is.
    CHECK(ties[2].give == doctest::Approx(0.010));
    // A label let into a panel's surface, or any part small in another, stays where it is.
    ties = render::breakTies(std::vector{part, body({40, 20, 19.9}, {50, 25, 20.1}, 0.0002)});
    CHECK(ties[1].rank == 1);
    CHECK(ties[1].give == 0.0f);
}

TEST_CASE("every two bodies that share space have different ranks, however many there are") {
    std::mt19937 random(3);
    std::uniform_real_distribution<double> at(0.0, 100.0), size(0.5, 9.0);
    std::vector<render::TieBody> bodies;
    for (int i = 0; i < 3000; ++i) {
        // A few large ones among the small, which the search keeps apart.
        const double grow = i % 100 == 7 ? 8.0 : 1.0;
        const std::array<double, 3> lo{at(random), at(random), at(random)};
        bodies.push_back(body(lo, {lo[0] + grow * size(random), lo[1] + grow * size(random),
                                   lo[2] + grow * size(random)}));
    }
    const std::vector<render::Tie> ties = render::breakTies(bodies);
    int shared = 0, alike = 0;
    for (usize i = 0; i < bodies.size(); ++i) {
        for (usize j = 0; j < i; ++j) {
            const Vec3 over = simd_min(bodies[i].box.max, bodies[j].box.max) -
                              simd_max(bodies[i].box.min, bodies[j].box.min);
            if (over.x > 0.01 && over.y > 0.01 && over.z > 0.01) {
                ++shared;
                alike += ties[i].rank == ties[j].rank ? 1 : 0;
            }
        }
    }
    CHECK(shared > 1000);
    CHECK(alike == 0);
}

TEST_CASE("a tie packs into an occurrence's flags, its give never rounded down") {
    CHECK(render::packTie({}) == 0);
    CHECK(rankOf(render::packTie({5, 0.0f})) == 5);
    CHECK(rankOf(render::packTie({900, 0.0f})) == kMaxTieRank);
    // Clear of the flags that were there.
    CHECK((render::packTie({kMaxTieRank, 1e9f}) & ((1u << kOccurrenceTieShift) - 1)) == 0);
    for (const float give : {1e-9f, 3e-8f, 6e-5f, 6.2e-5f, 0.0011f, 0.25f, 0.9999f, 1.0f, 1.0001f,
                             7.77f, 1023.7f, 60000.0f}) {
        CAPTURE(give);
        const float read = giveOf(render::packTie({0, give}));
        CHECK(read >= give);
        CHECK(read <= std::max(give * 1.002f, give + 6.0e-8f));
    }
    CHECK(giveOf(render::packTie({0, 1e9f})) == 65504.0f); // the largest a half holds
}

TEST_CASE("an annotation's meshes go before the open files' parts") {
    scene::Scene scene = test::tiedScene(test::tiedCopies(), {});
    render::SceneTies ties;
    const auto ranksNow = [&] {
        std::vector<u32> out;
        for (const u32 packed : ties.update(scene)) {
            out.push_back(rankOf(packed));
        }
        return out;
    };
    const std::vector<u32> alone = ranksNow();
    CHECK(alone == std::vector<u32>{0, 1, 2, 3});
    CHECK(ranksNow() == alone); // nothing placed changed
    scene.document(3).setAnnotation(true);
    const std::vector<u32> drawn = ranksNow();
    REQUIRE(drawn.size() == 4);
    CHECK(drawn[3] == 0);
    for (usize part = 0; part < 3; ++part) {
        CHECK(drawn[part] == u32(part) + 1);
    }
    // By more than both are rounded to, though this one is too small a share of them to coincide.
    CHECK(giveOf(ties.update(scene)[0]) > 0.0f);
    scene.document(3).setAnnotation(false);
    CHECK(ranksNow() == alone);
}
