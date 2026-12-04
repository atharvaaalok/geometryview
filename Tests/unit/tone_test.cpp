// Annotation tones must read apart, in every style: from one another, and from the sheet, the quiet
// look the rest of the model takes, selection, hover and the hide tint (ADR 0020, decision 5).
// Distances are CIE76 ΔE in Lab, between the colours bodies are filled with: a band style's light
// band, a lit style's base colour.
#include "render/style.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <string>

using namespace geo;
using namespace geo::render;

namespace {

struct Lab {
    double l, a, b;
};

double linear(double c) {
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

Lab labOf(double r, double g, double b) {
    r = linear(r);
    g = linear(g);
    b = linear(b);
    // D65.
    const double x = (0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047;
    const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
    const double z = (0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883;
    const auto f = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0; };
    return {116.0 * f(y) - 16.0, 500.0 * (f(x) - f(y)), 200.0 * (f(y) - f(z))};
}

Lab labOfTexel(u32 texel) {
    return labOf(double(texel & 0xFF) / 255.0, double((texel >> 8) & 0xFF) / 255.0,
                 double((texel >> 16) & 0xFF) / 255.0);
}

Lab labOfRgb(Rgb c) {
    return labOf(c.x, c.y, c.z);
}

double distance(Lab p, Lab q) {
    return std::sqrt((p.l - q.l) * (p.l - q.l) + (p.a - q.a) * (p.a - q.a) +
                     (p.b - q.b) * (p.b - q.b));
}

const char* kTones[kToneCount] = {"critical", "caution", "accent", "note", "partner", "reference"};

} // namespace

TEST_CASE("every style's tones read apart from each other and from what they sit among") {
    for (usize s = 0; s < kStyleCount; ++s) {
        const Style& style = styleNamed(StyleName(s));
        const ToneTable& table = toneTable(StyleName(s));
        const Lab quiet = labOfTexel(table.quiet[0]);
        const Lab selection = labOfTexel(style.selection[0]);
        const Lab sheet = labOfRgb(style.sheet.bottom);
        const Lab hideTint = labOfRgb(style.hideTint);
        for (usize t = 0; t < kToneCount; ++t) {
            const Lab tone = labOfTexel(table.tones[t][0]);
            const std::string who = std::format("{} {}", style.label, kTones[t]);
            CHECK_MESSAGE(distance(tone, quiet) >= 20.0, who, " against quiet");
            CHECK_MESSAGE(distance(tone, selection) >= 20.0, who, " against selection");
            CHECK_MESSAGE(distance(tone, sheet) >= 15.0, who, " against the sheet");
            CHECK_MESSAGE(distance(tone, hideTint) >= 12.0, who, " against the hide tint");
            for (usize u = t + 1; u < kToneCount; ++u) {
                CHECK_MESSAGE(distance(tone, labOfTexel(table.tones[u][0])) >= 18.0, who,
                              " against ", kTones[u]);
            }
        }
    }
}

TEST_CASE("tone swatches are opaque and lit tones keep a dielectric finish") {
    for (usize s = 0; s < kStyleCount; ++s) {
        const Style& style = styleNamed(StyleName(s));
        const ToneTable& table = toneTable(StyleName(s));
        for (usize t = 0; t < kToneCount; ++t) {
            CHECK((table.swatches[t] >> 24) == 0xFF);
            if (style.physical) {
                CHECK((table.tones[t][1] & 0xFF) == 0); // not metal, so the colour reads
            }
        }
    }
}
