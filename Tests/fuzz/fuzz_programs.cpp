// Fuzzes what programs declare (ADR 0020, decision 12). Commands, keys and panels come from
// programs GeometryView does not run, through the launcher: any bytes must read within limits or be
// refused, and whatever reads must be granted keys, reported, laid out inside the Programs view's
// width, and answer every control laid out and every key.
#include "annotate/programs.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

using namespace geo;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    std::vector<annotate::Program> programs;
    std::string error;
    if (!annotate::readPrograms(text, programs, error)) {
        return 0;
    }
    if (programs.size() > annotate::kMostPrograms) {
        __builtin_trap();
    }
    static const std::array<std::string, 5> taken{"f", "p", "shift+h", "1", "w"};
    annotate::grantKeys(programs, taken);
    (void)annotate::programsReport(programs);

    gallery::Display display;
    const float height = annotate::layoutPrograms(programs, annotate::kProgramsWidth, display);
    if (!std::isfinite(height) || height < 0.0f) {
        __builtin_trap();
    }
    std::vector<u32> targets;
    for (const GeoGalleryItem& item : display.items()) {
        // Everything drawn stands inside the view's width, and nothing is drawn from a NaN.
        if (!std::isfinite(item.x) || !std::isfinite(item.y) || !std::isfinite(item.width) ||
            !std::isfinite(item.height) || item.x < -1.0f ||
            item.x + item.width > annotate::kProgramsWidth + 1.0f) {
            std::fprintf(stderr, "outside: kind %u at x %g, %g wide; text %u bytes, at %u\n",
                         item.kind, double(item.x), double(item.width), item.text_length,
                         item.text);
            __builtin_trap();
        }
        if (item.target_kind == GeoTargetProgram) {
            targets.push_back(item.target);
        }
    }
    // Every control laid out answers, twice over (a toggle flips back), and so does every key.
    for (int round = 0; round < 2; ++round) {
        for (const u32 target : targets) {
            (void)annotate::usePrograms(programs, target);
        }
    }
    (void)annotate::usePrograms(programs, ~0u);
    for (const std::string_view key : {"a", "n", "shift+m", "9", "shift+1", "", "f"}) {
        (void)annotate::programKey(programs, key);
    }
    for (const annotate::Program& program : programs) {
        for (const annotate::Command& command : program.commands) {
            (void)annotate::normalKey(command.asked);
        }
    }
    return 0;
}
