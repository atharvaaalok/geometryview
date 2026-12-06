#include "annotate/marks.h"

#include "render/labels.h"

#include <algorithm>

namespace geo::annotate {

std::optional<u32> Marks::find(u32 layer, u32 item) const {
    const auto at = std::lower_bound(items.begin(), items.end(), std::pair{layer, item},
                                     [](const MarkItem& m, std::pair<u32, u32> key) {
                                         return std::pair{m.layer, m.item} < key;
                                     });
    if (at == items.end() || at->layer != layer || at->item != item) {
        return std::nullopt;
    }
    return u32(at - items.begin());
}

void Marks::takeIn(const Aabb& bounds) {
    extent_ = extent_ ? Aabb{simd_min(extent_->min, bounds.min), simd_max(extent_->max, bounds.max)}
                      : bounds;
}

Aabb Marks::reach(const Aabb& bounds) const {
    if (!extent_) {
        return bounds;
    }
    // Marks far beyond the model are cut off, rather than spreading the depth range so thin that
    // the model's own depths run together.
    const Vec3 middle = bounds.center();
    const double far = 100.0 * std::max(bounds.radius(), 1e-3);
    const Vec3 lo = simd_max(extent_->min, middle - far), hi = simd_min(extent_->max, middle + far);
    return {simd_min(bounds.min, lo), simd_max(bounds.max, hi)};
}

std::vector<u32> shownLabel(std::string_view label) {
    std::vector<u32> codes = render::codePoints(label);
    if (codes.size() > kPinLabelLength) {
        codes.resize(kPinLabelLength - 1);
        codes.push_back(0x2026); // …
    }
    return codes;
}

} // namespace geo::annotate
