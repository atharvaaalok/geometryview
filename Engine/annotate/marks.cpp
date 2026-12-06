#include "annotate/marks.h"

#include "render/labels.h"

#include <algorithm>
#include <cstring>

namespace geo::annotate {

std::span<const MarkSegment> Marks::uploaded(std::vector<MarkSegment>& scratch) const {
    if (patterns.empty()) {
        return segments;
    }
    // A pattern is a segment's size, its flags where a segment's are: one drawing nothing.
    scratch.resize(patterns.size() + segments.size());
    std::memcpy(static_cast<void*>(scratch.data()), patterns.data(),
                patterns.size() * sizeof(MarkPattern));
    std::copy(segments.begin(), segments.end(), scratch.begin() + std::ptrdiff_t(patterns.size()));
    return scratch;
}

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
