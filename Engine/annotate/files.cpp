#include "annotate/files.h"

#include <algorithm>

namespace geo::annotate {

std::span<const format::FaceRecord> ReadFaces::of(u32 definition) const {
    const auto found = std::lower_bound(definitions.begin(), definitions.end(), definition);
    const usize at = usize(found - definitions.begin());
    return found != definitions.end() && *found == definition && at < faces.size()
               ? std::span<const format::FaceRecord>(faces[at])
               : std::span<const format::FaceRecord>();
}

} // namespace geo::annotate
