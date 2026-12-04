// Each triangle's sides, inked while they are shown: for checking either renderer.
//
// Meshes are written as binary STL and imported through the real path. Each scene is drawn twice
// in Illustration, the lines off and on, and the pictures compared: with them on, the middle of
// every side that shows is inked; away from every side nothing changes, so a hidden triangle's
// sides never show through what covers them, and a section's cap takes none; with them off, a
// side is not drawn at all; and a mesh too dense to draw each line reads as a tint, not as ink.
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
#include <cmath>
#include <cstring>
#include <doctest/doctest.h>
#include <fcntl.h>
#include <format>
#include <string>
#include <unistd.h>
#include <vector>

namespace geo::test {

/// Triangles, nine floats each, wound outward.
using Corners = std::vector<float>;

inline void addTriangle(Corners& corners, std::array<float, 3> a, std::array<float, 3> b,
                        std::array<float, 3> c) {
    for (const auto& p : {a, b, c}) {
        corners.insert(corners.end(), p.begin(), p.end());
    }
}

/// A flat square in z = `z` from `lo` to `hi` in x and y, facing up, in `cells` by `cells`
/// squares, each cut along the diagonal from its low corner.
inline Corners grid(int cells, float lo, float hi, float z = 0.0f) {
    Corners corners;
    const float step = (hi - lo) / float(cells);
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const float x0 = lo + step * float(i), x1 = x0 + step;
            const float y0 = lo + step * float(j), y1 = y0 + step;
            addTriangle(corners, {x0, y0, z}, {x1, y0, z}, {x1, y1, z});
            addTriangle(corners, {x0, y0, z}, {x1, y1, z}, {x0, y1, z});
        }
    }
    return corners;
}

/// A closed box from `lo` to `hi`, each side two triangles.
inline Corners box(std::array<float, 3> lo, std::array<float, 3> hi) {
    const auto [x0, y0, z0] = lo;
    const auto [x1, y1, z1] = hi;
    Corners c;
    const auto quad = [&](std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> d,
                          std::array<float, 3> e) {
        addTriangle(c, a, b, d);
        addTriangle(c, a, d, e);
    };
    quad({x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0});
    quad({x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1});
    quad({x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1});
    quad({x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0});
    quad({x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0});
    quad({x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1});
    return c;
}

/// Imports `corners` as a binary STL, through the real path, and returns the cache file's path.
inline std::string importCorners(const Corners& corners) {
    const u32 triangles = u32(corners.size() / 9);
    std::string stl(84 + usize(triangles) * 50, '\0');
    std::memcpy(stl.data() + 80, &triangles, sizeof(triangles));
    for (u32 t = 0; t < triangles; ++t) {
        std::memcpy(stl.data() + 84 + usize(t) * 50 + 12, corners.data() + usize(t) * 9, 36);
    }
    char path[] = "/tmp/geotrianglesXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::ImportResult result;
    std::string error;
    const bool ok = import::importMesh({reinterpret_cast<const u8*>(stl.data()), stl.size()}, fd,
                                       nullptr, result, error);
    close(fd);
    REQUIRE_MESSAGE(ok, error);
    return path;
}

/// One scene drawn with the lines off and on.
struct LinePictures {
    static constexpr u32 kWidth = 640, kHeight = 480;
    std::vector<u8> off, on;
    nav::Camera camera;
    nav::Viewport viewport{double(kWidth), double(kHeight)};

    // Where a point lands, in pixels from the top left.
    std::array<double, 2> pixelOf(std::array<float, 3> p) const {
        const nav::NdcPoint ndc = camera.project(simd_make_double3(p[0], p[1], p[2]), viewport);
        return {(ndc.x + 1.0) * 0.5 * kWidth, (1.0 - ndc.y) * 0.5 * kHeight};
    }

    // The mean of a pixel's channels, 0 to 255.
    static double level(const std::vector<u8>& bgra, int x, int y) {
        const usize at = (usize(y) * kWidth + usize(x)) * 4;
        return (double(bgra[at]) + bgra[at + 1] + bgra[at + 2]) / 3.0;
    }

    // The most any channel differs between the two pictures at a pixel.
    int change(int x, int y) const {
        const usize at = (usize(y) * kWidth + usize(x)) * 4;
        int most = 0;
        for (int k = 0; k < 3; ++k) {
            most = std::max(most, std::abs(int(on[at + k]) - int(off[at + k])));
        }
        return most;
    }
};

/// Draws the cache file at `blob` from `camera`, in Illustration without shadow, grain or wobble,
/// with the lines off and then on. `section` cuts it, if given.
inline LinePictures drawLines(render::Backend& backend, const std::string& blob,
                              const nav::Camera& camera, const GeoSection* section = nullptr) {
    GeoRenderOptions options = geo_default_render_options();
    options.width = LinePictures::kWidth;
    options.height = LinePictures::kHeight;
    options.overlay = false;
    options.look.style = GeoStyleIllustration;
    options.look.cast_shadow = false;
    options.look.grain = 0.0f;
    options.look.wobble = 0.0f;
    LinePictures pictures;
    pictures.camera = camera;
    for (const bool lines : {false, true}) {
        options.triangles = lines;
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        engine::OffscreenView frame;
        REQUIRE_MESSAGE(engine::prepareOffscreen(backend, segments, options, frame, error), error);
        model::FaceState state;
        state.resize(frame.scene.faceCounts());
        backend.syncState(state);
        const Aabb bounds = frame.scene.bounds().value();
        frame.view = render::makeView(camera, pictures.viewport, bounds);
        if (section != nullptr) {
            render::Section cut;
            for (int axis = 0; axis < 3; ++axis) {
                cut.enabled[axis] = section->enabled[axis];
                cut.position[axis] = section->position[axis];
                cut.flip[axis] = section->flip[axis];
            }
            render::applySection(cut, bounds, frame.view.uniforms);
        }
        (lines ? pictures.on : pictures.off) = backend.renderOffscreen(frame.view, nullptr);
    }
    return pictures;
}

/// An orthographic camera looking down from above at (0, 0, 0), `halfHeight` units from the
/// middle of the picture to its top, with y up the picture.
inline nav::Camera fromAbove(double halfHeight) {
    nav::Camera camera;
    camera.perspective = false;
    camera.lookAt(simd_make_double3(0, 0, 10), simd_make_double3(0, 0, 0),
                  simd_make_double3(0, 1, 0));
    camera.orthoHalfHeight = halfHeight;
    return camera;
}

// How far a pixel is from the segment a-b, in pixels.
inline double distanceToSegment(std::array<double, 2> p, std::array<double, 2> a,
                                std::array<double, 2> b) {
    const double dx = b[0] - a[0], dy = b[1] - a[1];
    const double length2 = dx * dx + dy * dy;
    const double t = length2 > 0
                         ? std::clamp(((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / length2, 0.0, 1.0)
                         : 0.0;
    const double x = a[0] + t * dx - p[0], y = a[1] + t * dy - p[1];
    return std::sqrt(x * x + y * y);
}

struct LineCheck {
    int sides = 0;        // sides whose middles were looked at
    int faint = 0;        // of those, inked less than they should be with the lines on
    int drawnWhenOff = 0; // of those, inked with the lines off
    int away = 0;         // pixels looked at away from every side that shows
    int changed = 0;      // of those, changed by the lines
    double tint = 0.0;    // how far a dense mesh darkens toward ink, as a share
    std::string worst;
};

/// Checks every scene on `backend`.
inline LineCheck checkTriangleLines(render::Backend& backend) {
    LineCheck check;
    // Ink coverage at a pixel, as a share of the way from the surface's level to the ink's.
    constexpr double kInk = 29.0; // Illustration's ink, #231E16, as a level
    const auto darkening = [&](const std::vector<u8>& bgra, int x, int y, double surface) {
        double least = 255.0;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                least = std::min(least, LinePictures::level(bgra, x + dx, y + dy));
            }
        }
        return (surface - least) / (surface - kInk);
    };

    // A flat 4 by 4 grid seen from above: the middle of each interior side is inked with the lines
    // on and not with them off, and nothing away from the sides changes.
    {
        const int cells = 4;
        const std::string blob = importCorners(grid(cells, -1.0f, 1.0f));
        const LinePictures p = drawLines(backend, blob, fromAbove(1.4));
        unlink(blob.c_str());
        const auto [cx, cy] = p.pixelOf({0.125f, -0.125f, 0.0f}); // inside a triangle
        const double surface = LinePictures::level(p.off, int(cx), int(cy));
        std::vector<std::array<std::array<double, 2>, 2>> sides;
        const float step = 2.0f / cells;
        const auto side = [&](std::array<float, 3> a, std::array<float, 3> b, bool interior) {
            const std::array<double, 2> pa = p.pixelOf(a), pb = p.pixelOf(b);
            sides.push_back({pa, pb});
            if (!interior) {
                return; // a border is a feature edge, inked either way
            }
            const int x = int(0.5 * (pa[0] + pb[0])), y = int(0.5 * (pa[1] + pb[1]));
            ++check.sides;
            const double on = darkening(p.on, x, y, surface);
            const double off = darkening(p.off, x, y, surface);
            if (on < 0.2) {
                ++check.faint;
                check.worst = std::format("a side at ({}, {}) {:.0f}% inked", x, y, 100.0 * on);
            }
            check.drawnWhenOff += off > 0.03 ? 1 : 0;
        };
        for (int j = 0; j < cells; ++j) {
            for (int i = 0; i < cells; ++i) {
                const float x0 = -1.0f + step * float(i), y0 = -1.0f + step * float(j);
                const float x1 = x0 + step, y1 = y0 + step;
                side({x0, y0, 0}, {x1, y1, 0}, true);          // the diagonal
                side({x1, y0, 0}, {x1, y1, 0}, i + 1 < cells); // the right, or the border
                side({x0, y1, 0}, {x1, y1, 0}, j + 1 < cells); // the top, or the border
                if (j == 0) {
                    side({x0, y0, 0}, {x1, y0, 0}, false); // the bottom border
                }
                if (i == 0) {
                    side({x0, y0, 0}, {x0, y1, 0}, false); // the left border
                }
            }
        }
        for (int y = 2; y < int(LinePictures::kHeight) - 2; y += 3) {
            for (int x = 2; x < int(LinePictures::kWidth) - 2; x += 3) {
                double nearest = 1e9;
                for (const auto& s : sides) {
                    nearest = std::min(nearest, distanceToSegment({x + 0.5, y + 0.5}, s[0], s[1]));
                }
                if (nearest < 4.0) {
                    continue;
                }
                ++check.away;
                check.changed += p.change(x, y) > 2 ? 1 : 0;
            }
        }
    }

    // The same grid with a box standing over its middle, seen from above: the grid's sides under
    // the box's top never show through it.
    {
        Corners corners = grid(4, -1.0f, 1.0f);
        const Corners lid = box({-0.6f, -0.6f, 0.2f}, {0.6f, 0.6f, 0.5f});
        corners.insert(corners.end(), lid.begin(), lid.end());
        const std::string blob = importCorners(corners);
        const LinePictures p = drawLines(backend, blob, fromAbove(1.4));
        unlink(blob.c_str());
        const std::array<double, 2> a = p.pixelOf({-0.6f, -0.6f, 0.5f}),
                                    c = p.pixelOf({0.6f, 0.6f, 0.5f});
        const std::array<double, 2> lo = {std::min(a[0], c[0]), std::min(a[1], c[1])},
                                    hi = {std::max(a[0], c[0]), std::max(a[1], c[1])};
        for (int y = int(lo[1]) + 5; y < int(hi[1]) - 5; y += 2) {
            for (int x = int(lo[0]) + 5; x < int(hi[0]) - 5; x += 2) {
                // Away from the top's own diagonal, which is its own side.
                if (distanceToSegment({x + 0.5, y + 0.5}, a, c) < 4.0) {
                    continue;
                }
                ++check.away;
                check.changed += p.change(x, y) > 2 ? 1 : 0;
            }
        }
    }

    // A box cut through its middle, seen square on to the cut: the cap takes no lines.
    {
        const std::string blob = importCorners(box({-1, -1, -1}, {1, 1, 1}));
        nav::Camera camera;
        camera.perspective = false;
        camera.lookAt(simd_make_double3(10, 0, 0), simd_make_double3(0, 0, 0),
                      simd_make_double3(0, 0, 1));
        camera.orthoHalfHeight = 1.4;
        GeoSection section{};
        section.enabled[0] = true;
        section.position[0] = 0.5f;
        const LinePictures p = drawLines(backend, blob, camera, &section);
        unlink(blob.c_str());
        const std::array<double, 2> a = p.pixelOf({0, -1, -1}), c = p.pixelOf({0, 1, 1});
        const std::array<double, 2> lo = {std::min(a[0], c[0]), std::min(a[1], c[1])},
                                    hi = {std::max(a[0], c[0]), std::max(a[1], c[1])};
        for (int y = int(lo[1]) + 6; y < int(hi[1]) - 6; y += 2) {
            for (int x = int(lo[0]) + 6; x < int(hi[0]) - 6; x += 2) {
                ++check.away;
                check.changed += p.change(x, y) > 2 ? 1 : 0;
            }
        }
    }

    // A grid of 300 by 300 cells filling the view, each under two pixels across: a tint.
    {
        const std::string blob = importCorners(grid(300, -1.0f, 1.0f));
        const LinePictures p = drawLines(backend, blob, fromAbove(1.05));
        unlink(blob.c_str());
        const std::array<double, 2> a = p.pixelOf({-0.9f, -0.9f, 0}),
                                    c = p.pixelOf({0.9f, 0.9f, 0});
        double sumOn = 0, sumOff = 0;
        int n = 0;
        for (int y = int(std::min(a[1], c[1])); y < int(std::max(a[1], c[1])); ++y) {
            for (int x = int(std::min(a[0], c[0])); x < int(std::max(a[0], c[0])); ++x) {
                sumOn += LinePictures::level(p.on, x, y);
                sumOff += LinePictures::level(p.off, x, y);
                ++n;
            }
        }
        const double surface = sumOff / n;
        check.tint = (surface - sumOn / n) / (surface - kInk);
    }
    return check;
}

} // namespace geo::test
