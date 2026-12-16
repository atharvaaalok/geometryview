// Which body shows where faces of two lie in one plane: the order render/ties.h gives them.
#include "render/ties.h"
#include "shaders/shared/gpu_types.h"
#include "ties_fixture.h"

#include <algorithm>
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

std::vector<u32> places(const std::vector<render::TieBody>& bodies, u32 most = kCapPlaces) {
    std::vector<u32> out;
    for (const render::Tie& tie : render::breakTies(bodies, most)) {
        out.push_back(tie.place);
    }
    return out;
}

// How far two bodies reach into each other along the axis where that is least: 0 where they touch,
// less where they stand apart.
double overlap(const render::TieBody& a, const render::TieBody& b) {
    const Vec3 over = simd_min(a.box.max, b.box.max) - simd_max(a.box.min, b.box.min);
    return std::min({over.x, over.y, over.z});
}

u32 placeOf(u32 packed) {
    return packed >> kOccurrencePlaceShift & (kCapPlaces - 1);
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
    // Overlapping, the file's order, along a row of boards each reaching into the next too.
    CHECK(ranks({body({0, 0, 0}, {3, 1, 1}), body({2, 0, 0}, {5, 1, 1})}) == V{0, 1});
    CHECK(ranks({body({0, 0, 0}, {3, 1, 1}), body({2, 0, 0}, {5, 1, 1}), body({4, 0, 0}, {7, 1, 1}),
                 body({6, 0, 0}, {9, 1, 1})}) == V{0, 1, 2, 3});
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
    const render::TieBody label = body({40, 20, 19.9}, {50, 25, 20.1}, 0.0002);
    ties = render::breakTies(std::vector{part, label});
    CHECK(ties[1].rank == 1);
    CHECK(ties[1].give == 0.0f);
    // But one that comes after a body giving way gives way as far, or it would show over it.
    ties = render::breakTies(std::vector{part, revision, label});
    CHECK(ties[2].rank == 2);
    CHECK(ties[2].give == ties[1].give);
}

TEST_CASE("more bodies in a row than there are ranks still differ from their neighbours") {
    std::vector<render::TieBody> row;
    for (int i = 0; i < 700; ++i) {
        row.push_back(body({i * 2.0, 0, 0}, {i * 2.0 + 3.0, 1, 1}));
    }
    const std::vector<u32> got = ranks(row);
    for (usize i = 1; i < got.size(); ++i) {
        CHECK(got[i] <= kMaxTieRank);
        CHECK(got[i] != got[i - 1]);
    }
}

TEST_CASE("of two bodies that share space the later is behind, however many there are") {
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
                alike += ties[i].rank <= ties[j].rank || ties[i].give < ties[j].give ? 1 : 0;
            }
        }
    }
    CHECK(shared > 1000);
    CHECK(alike == 0);
}

TEST_CASE("a cut shows bodies in their own order, but one inside another before it") {
    using V = std::vector<u32>;
    const render::TieBody base = body({0, 0, 0}, {90, 90, 10});
    const render::TieBody part = body({10, 10, 10}, {40, 40, 30});
    CHECK(places({base}) == V{0});
    CHECK(places({base, body({0, 0, 12}, {90, 90, 20})}) == V{0, 0}); // apart
    // Copies and a row of boards, in file order: the third board, clear of the first, is still past
    // the second, which it shares space with.
    CHECK(places({part, part, part}) == V{0, 1, 2});
    CHECK(places({body({0, 0, 0}, {3, 1, 1}), body({2, 0, 0}, {5, 1, 1}),
                  body({4, 0, 0}, {7, 1, 1})}) == V{0, 1, 2});
    // Where the larger is first and the smaller lies in it, and where it is last.
    const render::TieBody inner = body({20, 20, 2}, {30, 30, 8});
    CHECK(places({base, inner}) == V{1, 0});
    CHECK(places({inner, base}) == V{0, 1});
    CHECK(places({base, body({20, 20, 4}, {30, 30, 10})}) == V{1, 0}); // flush with its top
    CHECK(places({base, inner, body({24, 24, 4}, {26, 26, 6})}) == V{2, 1, 0});
    // One that reaches out of it is not inside it.
    CHECK(places({base, body({20, 20, 4}, {30, 30, 12})}) == V{0, 1});
    // A body waits for what lies in it, which still keeps its own order among the rest.
    CHECK(places({body({0, 0, 0}, {60, 60, 30}), body({10, 10, 10}, {70, 30, 20}),
                  body({10, 12, 10}, {50, 32, 20})}) == V{2, 0, 1});
}

TEST_CASE("bodies that touch have different places in a cut, though either may go first") {
    using V = std::vector<u32>;
    // Their far walls meet at one depth, which could not tell them apart in one place.
    const render::TieBody base = body({0, 0, 0}, {90, 90, 10});
    CHECK(places({base, body({10, 10, 10}, {40, 40, 30})}) == V{0, 1});
    CHECK(places({base, body({10, 10, 10.002}, {40, 40, 30})}) == V{0, 1}); // by a hair
    // Along a row of them two places do.
    CHECK(places({body({0, 0, 0}, {1, 1, 1}), body({1, 0, 0}, {2, 1, 1}),
                  body({2, 0, 0}, {3, 1, 1}), body({3, 0, 0}, {4, 1, 1})}) == V{0, 1, 0, 1});
    // A surface that encloses nothing has no cap, and takes no place from others.
    render::TieBody sheet = body({0, 0, 0}, {90, 90, 10});
    sheet.closed = false;
    CHECK(places({sheet, base, sheet}) == V{0, 0, 0});
}

TEST_CASE("a long chain of bodies leaves places for those that reach all of it") {
    // Sixty boards each reaching into the next two, and a housing that reaches into every one.
    std::vector<render::TieBody> bodies;
    for (int i = 0; i < 60; ++i) {
        bodies.push_back(body({i * 10.0, 0, 0}, {i * 10.0 + 25.0, 10, 2}));
    }
    bodies.push_back(body({5, 5, 1}, {700, 30, 30}));
    const std::vector<u32> got = places(bodies, 24);
    for (usize i = 0; i < bodies.size(); ++i) {
        CHECK(got[i] < 24);
        for (usize j = 0; j < i; ++j) {
            CHECK((overlap(bodies[i], bodies[j]) < 0.0 || got[i] != got[j]));
        }
    }
    // More in one spot than there are places: the first still go in order, and none is past them.
    const std::vector<u32> crowd =
        places(std::vector<render::TieBody>(30, body({0, 0, 0}, {1, 1, 1})), 24);
    for (u32 i = 0; i < 16; ++i) {
        CHECK(crowd[i] == i);
    }
    CHECK(*std::max_element(crowd.begin(), crowd.end()) == 23);
}

TEST_CASE("every two bodies that share space or touch have different places, in any scene") {
    std::mt19937 random(9);
    std::uniform_int_distribution<int> at(0, 60), size(1, 4); // on a grid, so that many touch
    std::vector<render::TieBody> bodies;
    for (int i = 0; i < 4000; ++i) {
        const int grow = i % 200 == 7 ? 3 : 1;
        const std::array<double, 3> lo{double(at(random)), double(at(random)), double(at(random))};
        bodies.push_back(body(
            lo,
            {lo[0] + grow * size(random), lo[1] + grow * size(random), lo[2] + grow * size(random)},
            1e-5));
    }
    const std::vector<u32> got = places(bodies);
    int shared = 0, touching = 0, alike = 0;
    for (usize i = 0; i < bodies.size(); ++i) {
        for (usize j = 0; j < i; ++j) {
            const double over = overlap(bodies[i], bodies[j]);
            if (over >= 0.0) {
                shared += over > 0.0 ? 1 : 0;
                touching += over == 0.0 ? 1 : 0;
                alike += got[i] == got[j] ? 1 : 0;
            }
        }
    }
    CHECK(shared > 500);
    CHECK(touching > 500);
    CHECK(alike == 0);
}

TEST_CASE("a tie packs into an occurrence's flags, its give never rounded down") {
    CHECK(render::packTie({}) == 0);
    CHECK(rankOf(render::packTie({5, 0.0f})) == 5);
    CHECK(rankOf(render::packTie({900, 0.0f})) == kMaxTieRank);
    CHECK(placeOf(render::packTie({0, 0.0f, 19})) == 19);
    CHECK(placeOf(render::packTie({0, 0.0f, 900})) == kCapPlaces - 1);
    CHECK(rankOf(render::packTie({5, 1.0f, 31})) == 5);
    // Clear of the flags that were there.
    CHECK((render::packTie({kMaxTieRank, 1e9f, 900}) & ((1u << kOccurrencePlaceShift) - 1)) == 0);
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
    // In a cut too.
    const std::span<const u32> packed = ties.update(scene);
    CHECK(placeOf(packed[3]) == 0);
    for (usize part = 0; part < 3; ++part) {
        CHECK(placeOf(packed[part]) == u32(part) + 1);
    }
    CHECK(ties.places() == 4);
    // By more than both are rounded to, though this one is too small a share of them to coincide.
    CHECK(giveOf(ties.update(scene)[0]) > 0.0f);
    scene.document(3).setAnnotation(false);
    CHECK(ranksNow() == alone);
}
