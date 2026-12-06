// Fuzzes extensions' appearances (ADR 0023, "Appearance"; annotate/appearances.h). appearance.set's
// params come from programs GeometryView does not run: any bytes must read within limits or be
// refused, every item kept in its place, and what reads must compose and apply to a state copy.
#include "annotate/appearances.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace geo;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    annotate::AppearanceLimits limits;
    limits.items = 2000; // small enough to run quickly, large enough to pass
    limits.targets = 4000;
    std::vector<annotate::Appearance> given;
    std::string error;
    if (!text.empty() && text[0] == '[') {
        if (!annotate::readAppearances(text, given, error, limits)) {
            return 0;
        }
    } else {
        annotate::Appearance one;
        if (!annotate::readAppearance(text, one, error, limits)) {
            return 0;
        }
        given.push_back(std::move(one));
    }
    u32 targets = 0;
    for (const annotate::Appearance& appearance : given) {
        if (appearance.items.size() > limits.items ||
            appearance.skipped.size() > appearance.items.size()) {
            __builtin_trap();
        }
        for (const annotate::AppearanceItem& item : appearance.items) {
            targets += u32(item.targets.size());
            if (item.opacity && !(*item.opacity >= 0.0f && *item.opacity <= 1.0f)) {
                __builtin_trap();
            }
        }
    }
    if (targets > limits.targets) {
        __builtin_trap();
    }
    const scene::Scene scene;
    annotate::Appearances appearances;
    for (annotate::Appearance& appearance : given) {
        (void)appearances.set(appearance.id.size() % 2 == 0 ? "a" : "b", std::move(appearance),
                              scene);
    }
    const annotate::Applied applied = appearances.compose(scene);
    model::FaceState state;
    const std::vector<u32> faceCounts{3, 1};
    state.resize(faceCounts);
    annotate::apply(state, applied);
    (void)appearances.clear("a", "");
    return 0;
}
