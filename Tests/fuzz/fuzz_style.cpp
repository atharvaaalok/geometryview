// Fuzzes styles from extensions (ADR 0023, decision 2; render/style_data.h). A package's style file
// comes from whoever wrote the package: any bytes must read or be refused with a reason, and what
// reads must be a style the renderer can draw, every number finite and in its range.
#include "render/style_data.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

using namespace geo;

namespace {
void check(bool ok) {
    if (!ok) {
        std::abort();
    }
}
void checkColour(render::Rgb c) {
    for (float v : {c.x, c.y, c.z}) {
        check(std::isfinite(v) && v >= 0.0f && v <= 4.0f);
    }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    std::string error;
    const std::optional<render::StyleData> read = render::parseStyle(text, error);
    if (!read) {
        check(!error.empty());
        return 0;
    }
    const render::Style& s = read->style;
    check(!read->name.empty() && read->name.size() <= 64);
    check(u32(s.name) < render::kStyleCount);
    checkColour(s.sheet.top);
    checkColour(s.sheet.bottom);
    checkColour(s.ink.color);
    check(s.cycleCount <= 12);
    for (u32 i = 0; i < s.cycleCount; ++i) {
        checkColour(s.cycle[i]);
    }
    for (float v : {s.ink.silhouette, s.ink.part, s.ink.crease, s.ink.highlight, s.ink.alpha,
                    s.sheet.vignette, s.sheet.gridPitch, s.ao, s.shadow.alpha}) {
        check(std::isfinite(v) && v >= 0.0f);
    }
    return 0;
}
