#include "annotate/focus.h"

#include "model/visibility.h"

#include <algorithm>
#include <cmath>

namespace geo::annotate {
namespace {

Vec3 vec(const Point& p) {
    return simd_make_double3(p[0], p[1], p[2]);
}

} // namespace

std::optional<Aabb> namedBounds(const scene::Scene& scene, const Composed& composed) {
    const std::vector<u8>& tones = composed.tones;
    const std::vector<Composed::FaceTone>& faces = composed.faceTones;
    return model::boundsWhere(scene, [&](u32 o) {
        if (o < tones.size() && tones[o] != 0) {
            return true;
        }
        const auto at = std::lower_bound(faces.begin(), faces.end(), o,
                                         [](const Composed::FaceTone& face, u32 occurrence) {
                                             return face.occurrence < occurrence;
                                         });
        return at != faces.end() && at->occurrence == o;
    });
}

std::optional<Aabb> focusBox(const Item& item, const scene::Scene& scene, const Composed& composed,
                             const std::optional<Aabb>& marks) {
    if (item.view.frame) {
        return Aabb{vec(item.view.frame->min), vec(item.view.frame->max)};
    }
    std::optional<Aabb> box = namedBounds(scene, composed);
    if (marks && box) {
        box = Aabb{simd_min(box->min, marks->min), simd_max(box->max, marks->max)};
    } else if (marks) {
        box = marks;
    }
    // A point, or a mark much smaller than the file, is framed with what is round it: at least a
    // tenth of the file across, so the view doesn't fly in until there is nothing to see.
    const std::optional<Aabb> file = scene.bounds();
    if (box && file) {
        const Vec3 size = file->max - file->min;
        const double least = kFocusLeast * std::max({size.x, size.y, size.z});
        const Vec3 half =
            simd_max(box->max - box->min, simd_make_double3(least, least, least)) * 0.5;
        const Vec3 centre = box->center();
        box = Aabb{centre - half, centre + half};
    }
    return box;
}

void lookFrom(const Item& item, const Aabb& box, nav::Camera& camera) {
    if (!item.view.from) {
        return;
    }
    const Vec3 from = simd_normalize(vec(*item.view.from));
    // Looking straight down or up, the file's y is up in the picture.
    const Vec3 up = std::abs(from.z) > 0.999 ? simd_make_double3(0.0, 1.0, 0.0)
                                             : simd_make_double3(0.0, 0.0, 1.0);
    camera.lookAt(box.center() + from, box.center(), up);
}

render::Section focusSection(const Item& item) {
    render::Section section;
    for (const Plane& plane : item.view.section) {
        section.addPlane(vec(plane.point), vec(plane.normal));
    }
    return section;
}

} // namespace geo::annotate
