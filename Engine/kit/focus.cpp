#include "kit/focus.h"

#include "model/visibility.h"

#include <algorithm>
#include <cmath>

namespace geo::kit {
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
                             const std::optional<Aabb>& marks, const Place* place) {
    const ItemView& view = place != nullptr ? place->view : item.view;
    if (view.frame) {
        return Aabb{vec(view.frame->min), vec(view.frame->max)};
    }
    std::optional<Aabb> box = namedBounds(scene, composed);
    if (marks && box && place == nullptr) {
        box = Aabb{simd_min(box->min, marks->min), simd_max(box->max, marks->max)};
    } else if (marks && place == nullptr) {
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

void lookFrom(const Item& item, const Aabb& box, nav::Camera& camera, const Place* place) {
    const std::optional<Point>& given =
        place != nullptr && place->view.from ? place->view.from : item.view.from;
    if (!given) {
        return;
    }
    const Vec3 from = simd_normalize(vec(*given));
    // Looking straight down or up, the file's y is up in the picture.
    const Vec3 up = std::abs(from.z) > 0.999 ? simd_make_double3(0.0, 1.0, 0.0)
                                             : simd_make_double3(0.0, 0.0, 1.0);
    camera.lookAt(box.center() + from, box.center(), up);
}

render::Section focusSection(const Item& item, const Place* place) {
    render::Section section;
    const std::vector<Plane>& planes =
        place != nullptr && place->ownSection ? place->view.section : item.view.section;
    for (const Plane& plane : planes) {
        section.addPlane(vec(plane.point), vec(plane.normal));
    }
    return section;
}

const Place* placeOf(const Item& item, i32 index) {
    return index >= 0 && usize(index) < item.places.size() ? &item.places[usize(index)] : nullptr;
}

std::vector<u32> placementNodes(const LayerSet::Shown& shown, u32 item, const scene::Scene& scene) {
    std::vector<u32> named;
    if (!shown.report || item >= shown.layer.items.size()) {
        return named;
    }
    const Item& it = shown.layer.items[item];
    for (const Outcome& outcome : shown.report->outcomes) {
        if (outcome.item == item && outcome.resolution.status == Status::Ok &&
            it.emphasis[outcome.emphasis].place == 0) {
            const std::vector<u32>& n = outcome.resolution.nodes;
            named.insert(named.end(), n.begin(), n.end());
        }
    }
    std::sort(named.begin(), named.end());
    named.erase(std::unique(named.begin(), named.end()), named.end());
    if (named.size() < 2 || shown.document >= scene.documentCount() ||
        !scene.document(shown.document).hasModel() || !scene.hasGeometry()) {
        named.clear(); // one place, or none: nothing to step through
    }
    return named;
}

std::optional<Aabb> nodeBox(const scene::Scene& scene, u32 document, u32 node) {
    const format::NodeRecord& record = scene.document(document).model().nodes[node];
    const u32 base = scene.occurrenceBase(document);
    return model::boundsWhere(scene, [&](u32 o) {
        return o >= base + record.firstOccurrence && o < base + record.occurrenceEnd;
    });
}

std::optional<std::pair<usize, usize>>
stepFocus(std::span<const Stepped> layers, std::optional<std::pair<usize, usize>> at, i32 step) {
    usize total = 0;
    std::optional<usize> current;
    for (usize l = 0; l < layers.size(); ++l) {
        if (!layers[l].steps) {
            continue;
        }
        if (at && at->first == l && at->second < layers[l].items) {
            current = total + at->second;
        }
        total += layers[l].items;
    }
    if (total == 0 || step == 0) {
        return std::nullopt;
    }
    const usize by = usize(std::abs(i64(step))) % total;
    usize next = !current   ? (step > 0 ? 0 : total - 1)
                 : step > 0 ? (*current + by) % total
                            : (*current + total - by) % total;
    for (usize l = 0; l < layers.size(); ++l) {
        if (!layers[l].steps) {
            continue;
        }
        if (next < layers[l].items) {
            return std::pair{l, next};
        }
        next -= layers[l].items;
    }
    return std::nullopt;
}

} // namespace geo::kit
