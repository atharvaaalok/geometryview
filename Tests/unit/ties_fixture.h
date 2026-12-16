// Bodies whose faces lie in one plane and face one way, each cut into triangles of its own: boxes
// in a common frame, as two revisions of a part overlaid are, or the same part placed twice. And,
// worked out from the boxes themselves, which of them a pixel should show.
#pragma once

#include "import.h"
#include "math/geometry.h"
#include "nav/camera.h"
#include "render/backend.h"
#include "render/style.h"
#include "scene/scene.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <doctest/doctest.h>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

namespace geo::test {

struct TiedBox {
    std::array<double, 3> lo, hi;
};

/// A frame turned and moved: `axes` are its own x, y and z in the world.
struct TiedFrame {
    std::array<Vec3, 3> axes{simd_make_double3(1, 0, 0), simd_make_double3(0, 1, 0),
                             simd_make_double3(0, 0, 1)};
    Vec3 origin{0, 0, 0};

    Vec3 toWorld(Vec3 p) const { return origin + axes[0] * p.x + axes[1] * p.y + axes[2] * p.z; }
    Vec3 directionIn(Vec3 d) const {
        return simd_make_double3(simd_dot(d, axes[0]), simd_dot(d, axes[1]), simd_dot(d, axes[2]));
    }
};

inline TiedFrame turnedFrame() {
    const Vec3 z = simd_normalize(simd_make_double3(0.31, -0.22, 0.87));
    const Vec3 x = simd_normalize(simd_cross(simd_make_double3(0.1, 1.0, 0.05), z));
    return {{x, simd_cross(z, x), z}, simd_make_double3(37.0, -12.0, 5.0)};
}

/// One box as a mesh file's bytes, each side a fan about a point of its own choosing, so no two
/// boxes' sides are cut alike. Written in the world, so its vertices round to the grid of its own
/// bounds, or, with `placed`, in the box's own frame for an occurrence to place.
inline std::string tiedStl(const TiedBox& box, const TiedFrame& frame, u32 seed) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> inside(0.15, 0.85);
    std::vector<float> corners;
    const auto point = [&](int axis, double at, double u, double v) {
        Vec3 p{};
        const int a = (axis + 1) % 3, b = (axis + 2) % 3;
        p[axis] = at;
        p[a] = std::lerp(box.lo[usize(a)], box.hi[usize(a)], u);
        p[b] = std::lerp(box.lo[usize(b)], box.hi[usize(b)], v);
        return frame.toWorld(p);
    };
    for (int axis = 0; axis < 3; ++axis) {
        for (const bool high : {false, true}) {
            const double at = high ? box.hi[usize(axis)] : box.lo[usize(axis)];
            const Vec3 middle = point(axis, at, inside(random), inside(random));
            const std::array<Vec3, 4> rim{point(axis, at, 0, 0), point(axis, at, 1, 0),
                                          point(axis, at, 1, 1), point(axis, at, 0, 1)};
            for (usize k = 0; k < 4; ++k) {
                const Vec3 a = rim[high ? k : (k + 1) % 4], b = rim[high ? (k + 1) % 4 : k];
                for (const Vec3 p : {middle, a, b}) {
                    corners.insert(corners.end(), {float(p.x), float(p.y), float(p.z)});
                }
            }
        }
    }
    const u32 triangles = u32(corners.size() / 9);
    std::string file(84 + usize(triangles) * 50, '\0');
    std::memcpy(file.data() + 80, &triangles, sizeof triangles);
    for (u32 t = 0; t < triangles; ++t) {
        std::memcpy(file.data() + 84 + usize(t) * 50 + 12, corners.data() + usize(t) * 9, 36);
    }
    return file;
}

/// A scene of the boxes, a document each, in order, as files opened together are.
inline scene::Scene tiedScene(const std::vector<TiedBox>& boxes, const TiedFrame& frame) {
    scene::Scene scene;
    for (usize i = 0; i < boxes.size(); ++i) {
        const std::string stl = tiedStl(boxes[i], frame, u32(i) + 1);
        char path[] = "/tmp/geotiesXXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        std::string error;
        import::ImportResult result;
        REQUIRE_MESSAGE(import::importMesh({reinterpret_cast<const u8*>(stl.data()), stl.size()},
                                           fd, nullptr, result, error),
                        error);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        unlink(path);
        auto document = std::make_shared<scene::Document>();
        for (std::shared_ptr<scene::Segment>& segment : segments) {
            REQUIRE_MESSAGE(document->add(std::move(segment), error), error);
        }
        scene.addShared(std::move(document));
    }
    return scene;
}

/// Three boards in one place, each longer than the last and starting further on: their tops, their
/// bottoms and two of their sides lie in one plane each.
inline std::vector<TiedBox> tiedBoards() {
    return {
        {{0, 0, 0}, {110, 60, 1.6}}, {{32, 0, 0}, {143, 60, 1.6}}, {{63, 0, 0}, {180, 60, 1.6}}};
}

/// Two lengths of one bar, reaching into each other, and a label 0.05 thick stuck on the second.
inline std::vector<TiedBox> tiedLabel() {
    return {
        {{0, 0, 0}, {60, 60, 10}}, {{40, 0, 0}, {120, 60, 10}}, {{66, 15, 10}, {108, 45, 10.05}}};
}

/// One part three times over, and another across them.
inline std::vector<TiedBox> tiedCopies() {
    return {{{0, 0, 0}, {40, 25, 8}},
            {{0, 0, 0}, {40, 25, 8}},
            {{0, 0, 0}, {40, 25, 8}},
            {{10, -10, 0}, {22, 35, 8}}};
}

/// One part and two revisions of it, a little longer and a little narrower.
inline std::vector<TiedBox> tiedRevisions() {
    return {{{0, 0, 0}, {50, 30, 20}}, {{0, 0, 0}, {51.5, 30, 20}}, {{0, 0.75, 0}, {50, 30, 20}}};
}

/// A casting let into a base, and a result drawn in it flush with its top: each reaches into the
/// last, and only those two nearly coincide.
inline std::vector<TiedBox> tiedLetIn() {
    return {
        {{-30, -30, 0}, {150, 120, 12}}, {{10, 8, 4}, {110, 82, 60}}, {{20, 14, 20}, {90, 70, 60}}};
}

/// What a ray should show: the first, in order, of the boxes it meets at the nearest depth, where
/// two within `tolerance` share a depth.
struct TiedHit {
    int box = -1;
    int side = -1; // of the nearest: 0 to 5
    u32 met = 0;   // a bit for each box met there
    double at = INFINITY;
    double facing = 0.0; // how squarely it meets the side
    bool operator==(const TiedHit& o) const { return side == o.side && met == o.met; }
};
inline TiedHit tiedHit(const std::vector<TiedBox>& boxes, const TiedFrame& frame, Vec3 origin,
                       Vec3 direction, double tolerance) {
    const Vec3 o = frame.directionIn(origin - frame.origin), d = frame.directionIn(direction);
    struct Entry {
        double at;
        int side;
    };
    std::vector<std::optional<Entry>> entries;
    TiedHit hit;
    for (const TiedBox& box : boxes) {
        double from = -INFINITY, to = INFINITY;
        int side = -1;
        for (int k = 0; k < 3; ++k) {
            double a = (box.lo[usize(k)] - o[k]) / d[k], b = (box.hi[usize(k)] - o[k]) / d[k];
            const bool high = a > b;
            if (high) {
                std::swap(a, b);
            }
            if (a > from) {
                from = a;
                side = k * 2 + (high ? 1 : 0);
            }
            to = std::min(to, b);
        }
        const bool met = from <= to && from > 0.0;
        entries.push_back(met ? std::optional(Entry{from, side}) : std::nullopt);
        if (met && from < hit.at) {
            hit.at = from;
            hit.side = side;
            hit.facing = std::abs(d[side / 2]) / simd_length(d);
        }
    }
    for (usize i = 0; i < boxes.size(); ++i) {
        if (entries[i] && entries[i]->side == hit.side && entries[i]->at <= hit.at + tolerance) {
            hit.met |= 1u << i;
            hit.box = hit.box < 0 ? int(i) : hit.box;
        }
    }
    return hit;
}

/// White faces and black lines, whichever body a face is of, so that a pixel of a face, clear of
/// every edge, is white unless a line is drawn where there is none.
inline void drawInkOnly(render::Backend& backend, u32 bodies) {
    render::LookSettings settings;
    StyleUniforms style =
        render::makeStyleUniforms(render::styleNamed(render::StyleName::Technical), settings, 2.0f);
    style.capInk = 0.0f; // a cut's hatching as light as it goes
    backend.setStyle(style, false);
    const std::vector<u16> looks(bodies, 0);
    const std::array<u32, 3> white{0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    backend.syncLooks(looks, white);
}
/// And with each body in a colour of its own, the next far from the last.
inline void drawInColours(render::Backend& backend, u32 bodies) {
    render::LookSettings settings;
    backend.setStyle(
        render::makeStyleUniforms(render::styleNamed(render::StyleName::Technical), settings, 2.0f),
        false);
    std::vector<u16> looks;
    std::vector<u32> palette;
    for (u32 i = 0; i < bodies; ++i) {
        u32 colour = 0xFF000000u;
        for (u32 k = 0; k < 3; ++k) {
            const double wave = 0.5 + 0.5 * std::cos(6.283185 * (i * 0.618034 + k / 3.0));
            colour |= u32(60.0 + 195.0 * wave) << (8 * k);
        }
        looks.push_back(u16(i));
        palette.insert(palette.end(), 3, colour);
    }
    backend.syncLooks(looks, palette);
}
/// Whether two pictures drawn so show one body at a pixel: its colour, however much ink is on it.
inline bool sameColour(const std::vector<u8>& a, const std::vector<u8>& b, u32 width, int x,
                       int y) {
    const usize at = (usize(y) * width + usize(x)) * 4;
    const double most[2] = {double(std::max({a[at], a[at + 1], a[at + 2], u8(1)})),
                            double(std::max({b[at], b[at + 1], b[at + 2], u8(1)}))};
    double apart = 0.0;
    for (usize k = 0; k < 3; ++k) {
        apart = std::max(apart, std::abs(a[at + k] / most[0] - b[at + k] / most[1]));
    }
    return apart < 0.15;
}
inline bool isInk(const std::vector<u8>& bgra, u32 width, int x, int y, int below = 200) {
    const u8* pixel = &bgra[(usize(y) * width + usize(x)) * 4];
    return std::min({pixel[0], pixel[1], pixel[2]}) < below;
}

/// How many pixels of a view show a box, how many of them boxes sharing a plane there, and how
/// many `right` finds drawn wrong, asked of each pixel and what it should show. Left out are pixels
/// within a line's reach of a box's edge, which its ink covers and where a face ending there may
/// show, and sides seen too steeply to tell.
struct TiedCount {
    u64 shown = 0, tied = 0, wrong = 0;
};
template <class Right>
void countTied(TiedCount& count, const std::vector<TiedBox>& boxes, const TiedFrame& frame,
               const nav::Camera& camera, const nav::Viewport& viewport, int every,
               const Right& right, double tolerance = 0.05) {
    const auto hitAt = [&](double x, double y) {
        const double ndcX = 2.0 * x / viewport.width - 1.0, ndcY = 1.0 - 2.0 * y / viewport.height;
        const Vec3 ahead = camera.unproject(ndcX, ndcY, camera.focusDistance, viewport);
        const Vec3 from = camera.perspective
                              ? camera.position
                              : ahead - camera.forward() * camera.focusDistance * 100.0;
        return tiedHit(boxes, frame, from, simd_normalize(ahead - from), tolerance);
    };
    for (int y = every / 2; y < int(viewport.height); y += every) {
        for (int x = every / 2; x < int(viewport.width); x += every) {
            const TiedHit hit = hitAt(x + 0.5, y + 0.5);
            if (hit.box < 0 || hit.facing < 0.13) {
                continue;
            }
            bool clear = true;
            for (const auto& [dx, dy] : {std::pair{-5.0, 0.0},
                                         {5.0, 0.0},
                                         {0.0, -5.0},
                                         {0.0, 5.0},
                                         {-3.5, -3.5},
                                         {3.5, 3.5},
                                         {-3.5, 3.5},
                                         {3.5, -3.5}}) {
                clear = clear && hitAt(x + 0.5 + dx, y + 0.5 + dy) == hit;
            }
            if (!clear) {
                continue;
            }
            ++count.shown;
            count.tied += std::popcount(hit.met) > 1 ? 1 : 0;
            count.wrong += right(x, y, hit) ? 0 : 1;
        }
    }
}

/// Turns and zooms that take in a part whole, close up and, in perspective, from among the parts.
/// The first twelve look straight at a side, where nothing but the tie's own step parts two faces.
inline std::vector<nav::Camera> tiedViews(const Aabb& bounds, const TiedFrame& frame,
                                          const nav::Viewport& viewport, int count) {
    std::mt19937 random(7);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::vector<nav::Camera> views;
    for (int i = 0; i < count; ++i) {
        const double turn = unit(random) * 2.0 * M_PI,
                     rise = (unit(random) * 150.0 - 75.0) * M_PI / 180.0;
        const Vec3 toEye = i < 12
                               ? frame.axes[usize(i / 2 % 3)] * (i < 6 ? 1.0 : -1.0)
                               : simd_make_double3(std::cos(rise) * std::cos(turn),
                                                   std::cos(rise) * std::sin(turn), std::sin(rise));
        nav::Camera camera;
        camera.perspective = i % 2 == 1;
        camera.fovY = 35.0 * M_PI / 180.0;
        camera.lookAt(bounds.center() + toEye * bounds.radius() * 4.0, bounds.center(),
                      i < 12 ? frame.axes[usize((i / 2 + 1) % 3)] : simd_make_double3(0, 0, 1));
        nav::fit(camera, bounds, viewport, 1.05);
        // One view in three is whole, one closer by up to eight times, one by up to sixty-four.
        const double closer = std::pow(8.0, double(i / 2 % 3) * unit(random));
        camera.orthoHalfHeight /= closer;
        if (camera.perspective && closer > 1.0) {
            const double away = simd_length(camera.position - bounds.center());
            camera.position = bounds.center() + toEye * (away / closer);
        }
        views.push_back(camera);
    }
    return views;
}

/// Bodies that hold the same points, for cuts through them, and the order a cut shows them in: the
/// first of those that hold a point is the one it shows there.
struct TiedCut {
    const char* name;
    std::vector<TiedBox> boxes;
    std::vector<int> order;
    int annotation = -1; // the body that is an annotation's mesh
};

inline std::vector<TiedCut> tiedCuts() {
    std::vector<TiedCut> cuts{
        // Three brackets in place of one another, standing on the plate they touch.
        {"on a plate",
         {{{-20, -15, -6}, {160, 55, 0}},
          {{0, 0, 0}, {77, 40, 20}},
          {{15, 0, 0}, {92, 40, 20}},
          {{32, 0, 0}, {110, 40, 20}}},
         {0, 1, 2, 3}},
        // The same let into a block that has no pocket for them: the block holds every point they
        // do, so they show and it does not, though it comes first.
        {"in a block",
         {{{-20, -15, -10}, {160, 55, 30}},
          {{0, 0, 0}, {77, 40, 20}},
          {{15, 0, 0}, {92, 40, 20}},
          {{32, 0, 0}, {110, 40, 20}}},
         {1, 2, 3, 0}},
        // A part and a revision of it, longer and narrower, on a base, and the same part again.
        {"revised on a base",
         {{{0, 0, 0}, {50, 30, 20}},
          {{0, 2, 0}, {58, 30, 20}},
          {{-10, -10, -8}, {70, 40, 0}},
          {{0, 0, 0}, {50, 30, 20}}},
         {0, 1, 2, 3}},
        // A pin too large for its collar, and a spacer against them both.
        {"interference beside a third",
         {{{0, 0, 0}, {20, 60, 60}}, {{-40, 20, 20}, {60, 40, 40}}, {{20, 5, 5}, {30, 55, 55}}},
         {0, 1, 2}},
        // A result in the part it lies in, flush with one of its sides, and another wholly inside.
        {"a result in its part",
         {{{0, 0, 0}, {100, 60, 40}}, {{20, 10, 20}, {60, 45, 40}}, {{40, 20, 5}, {90, 50, 30}}},
         {1, 2, 0}},
        // A finding's region in two parts that overlap: an annotation's mesh goes before both.
        {"an annotation's mesh",
         {{{0, 0, 0}, {60, 40, 30}}, {{40, 0, 0}, {110, 40, 30}}, {{30, 10, 5}, {70, 30, 45}}},
         {2, 0, 1},
         2},
    };
    // Bodies in one spot, for each number of targets the WebGPU renderer counts into; more than
    // there are places for, of which the first still show right.
    for (const int count : {12, 20, 30}) {
        TiedCut cut{count == 12 ? "twelve in one spot" : count == 20 ? "twenty" : "thirty", {}, {}};
        for (int i = 0; i < count; ++i) {
            cut.boxes.push_back({{i * 4.0, 0, 0}, {i * 4.0 + 130.0, 40, 30}});
            cut.order.push_back(i);
        }
        cuts.push_back(std::move(cut));
    }
    return cuts;
}

inline scene::Scene tiedScene(const TiedCut& cut, const TiedFrame& frame) {
    scene::Scene scene = tiedScene(cut.boxes, frame);
    if (cut.annotation >= 0) {
        scene.document(u32(cut.annotation)).setAnnotation(true);
    }
    return scene;
}

/// A plane cut open toward the eye: through a point, what its normal points to gone.
struct TiedPlane {
    Vec3 point, normal;
};

/// One or two planes for a view, through the bodies, along their own axes or not.
inline std::vector<TiedPlane> tiedPlanes(const TiedCut& cut, const TiedFrame& frame,
                                         const nav::Camera& camera, std::mt19937& random) {
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::vector<TiedPlane> planes;
    const int count = unit(random) < 0.3 ? 2 : 1;
    const Vec3 toEye = -camera.forward();
    for (int tries = 0; int(planes.size()) < count && tries < 200; ++tries) {
        const TiedBox& box = cut.boxes[usize(unit(random) * double(cut.boxes.size()))];
        Vec3 at{}, normal{};
        for (int k = 0; k < 3; ++k) {
            at[k] = std::lerp(box.lo[usize(k)], box.hi[usize(k)], 0.1 + 0.8 * unit(random));
            normal[k] = unit(random) * 2.0 - 1.0;
        }
        if (unit(random) < 0.5) {
            normal = frame.axes[usize(unit(random) * 3.0)] * (unit(random) < 0.5 ? -1.0 : 1.0);
        }
        normal = simd_normalize(normal);
        if (simd_dot(normal, toEye) > 0.35) {
            planes.push_back({frame.toWorld(at), normal});
        }
    }
    return planes;
}

/// Where a ray enters the cut: how far along it, or less than zero, and through which plane.
struct TiedEntry {
    double at = -1.0;
    int plane = -1;
};
inline TiedEntry tiedEntry(const std::vector<TiedPlane>& planes, Vec3 origin, Vec3 direction) {
    TiedEntry entry;
    for (usize k = 0; k < planes.size(); ++k) {
        const double across = simd_dot(planes[k].normal, direction);
        if (across > -0.05) {
            return {};
        }
        const double t = simd_dot(planes[k].normal, planes[k].point - origin) / across;
        if (t > entry.at) {
            entry = {t, int(k)};
        }
    }
    return entry;
}

/// The bodies that hold a point, a bit each.
inline u32 tiedHolders(const TiedCut& cut, const TiedFrame& frame, Vec3 world) {
    const Vec3 p = frame.directionIn(world - frame.origin);
    u32 holders = 0;
    for (usize i = 0; i < cut.boxes.size(); ++i) {
        bool in = true;
        for (int k = 0; k < 3; ++k) {
            in = in && p[k] > cut.boxes[i].lo[usize(k)] && p[k] < cut.boxes[i].hi[usize(k)];
        }
        holders |= in ? 1u << i : 0;
    }
    return holders;
}

/// How many pixels of a cut lie inside a body, how many inside several, and how many of either
/// `right` finds drawn wrong, asked of each pixel with the body it should show and the point.
/// Left out are pixels within a line's reach of where another body shows, but not those another
/// begins close behind, nor those beside a body that does not show.
template <class Right>
void countCut(TiedCount& count, const TiedCut& cut, const TiedFrame& frame,
              const std::vector<TiedPlane>& planes, const nav::Camera& camera,
              const nav::Viewport& viewport, int every, const Right& right) {
    struct Hold {
        u32 bodies = 0;
        int plane = -1;
        Vec3 point{};
    };
    const auto first = [&](u32 bodies) {
        const auto found = std::find_if(cut.order.begin(), cut.order.end(),
                                        [&](int b) { return (bodies >> b & 1) != 0; });
        return found == cut.order.end() ? -1 : *found;
    };
    const auto alike = [&](const Hold& a, const Hold& b) {
        return a.plane == b.plane && first(a.bodies) == first(b.bodies);
    };
    const auto holdAt = [&](double x, double y) -> Hold {
        const double ndcX = 2.0 * x / viewport.width - 1.0, ndcY = 1.0 - 2.0 * y / viewport.height;
        const Vec3 ahead = camera.unproject(ndcX, ndcY, camera.focusDistance, viewport);
        const Vec3 from = camera.perspective
                              ? camera.position
                              : ahead - camera.forward() * camera.focusDistance * 100.0;
        const Vec3 direction = simd_normalize(ahead - from);
        const TiedEntry entry = tiedEntry(planes, from, direction);
        if (entry.at <= 0.0) {
            return {};
        }
        const Vec3 point = from + direction * entry.at;
        return {tiedHolders(cut, frame, point), entry.plane, point};
    };
    const int width = int(viewport.width), height = int(viewport.height);
    std::vector<Hold> holds(usize(width) * usize(height));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            holds[usize(y) * usize(width) + usize(x)] = holdAt(x + 0.5, y + 0.5);
        }
    }
    for (int y = 5 + every / 2; y < height - 5; y += every) {
        for (int x = 5 + every / 2; x < width - 5; x += every) {
            const Hold& hold = holds[usize(y) * usize(width) + usize(x)];
            bool clear = hold.bodies != 0;
            for (int dy = -5; clear && dy <= 5; ++dy) {
                for (int dx = -5; clear && dx <= 5; ++dx) {
                    clear = dx * dx + dy * dy > 25 ||
                            alike(hold, holds[usize(y + dy) * usize(width) + usize(x + dx)]);
                }
            }
            if (!clear) {
                continue;
            }
            ++count.shown;
            count.tied += std::popcount(hold.bodies) > 1 ? 1 : 0;
            count.wrong += right(x, y, first(hold.bodies), hold.point) ? 0 : 1;
        }
    }
}

} // namespace geo::test
