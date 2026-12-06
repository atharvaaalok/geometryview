#include "annotate/drawing.h"

#include <algorithm>

namespace geo::annotate {

const char* toneName(Tone tone) {
    static constexpr const char* kNames[kToneCount] = {"critical", "caution", "accent",
                                                       "note",     "partner", "reference"};
    return kNames[std::min<u32>(u32(tone), kToneCount - 1)];
}

const char* roleName(Role role) {
    static constexpr const char* kNames[kRoleCount] = {"feature", "limit", "measure", "result"};
    return kNames[std::min<u32>(u32(role), kRoleCount - 1)];
}

} // namespace geo::annotate
