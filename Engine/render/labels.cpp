#include "render/labels.h"

#include <algorithm>
#include <cmath>

namespace geo::render {

std::optional<u32> labelCell(u32 codePoint) {
    const auto at = std::lower_bound(kLabelGlyphs.begin(), kLabelGlyphs.end(), codePoint);
    if (at == kLabelGlyphs.end() || *at != codePoint) {
        return std::nullopt;
    }
    return u32(at - kLabelGlyphs.begin());
}

std::vector<u32> codePoints(std::string_view utf8) {
    std::vector<u32> out;
    out.reserve(utf8.size());
    usize i = 0;
    while (i < utf8.size()) {
        const u8 lead = u8(utf8[i]);
        u32 length = lead < 0x80           ? 1
                     : (lead >> 5) == 0x6  ? 2
                     : (lead >> 4) == 0xE  ? 3
                     : (lead >> 3) == 0x1E ? 4
                                           : 0;
        u32 code = length == 1   ? lead
                   : length == 2 ? lead & 0x1F
                   : length == 3 ? lead & 0x0F
                                 : lead & 0x07;
        bool valid = length != 0 && i + length <= utf8.size();
        for (u32 k = 1; valid && k < length; ++k) {
            const u8 next = u8(utf8[i + k]);
            valid = (next & 0xC0) == 0x80;
            code = (code << 6) | (next & 0x3F);
        }
        // Overlong forms, surrogates and code points past Unicode's are malformed too.
        static constexpr u32 kSmallest[] = {0, 0, 0x80, 0x800, 0x10000};
        valid = valid && code >= kSmallest[length] && code <= 0x10FFFF &&
                (code < 0xD800 || code > 0xDFFF);
        out.push_back(valid ? code : 0xFFFD);
        i += valid ? length : 1;
    }
    return out;
}

u32 packColor(float r, float g, float b, float a) {
    const auto byte = [](float v) { return u32(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return byte(r) | (byte(g) << 8) | (byte(b) << 16) | (byte(a) << 24);
}

LabelUniforms labelUniforms(u32 width, u32 height, u32 glyphs) {
    LabelUniforms u{};
    u.viewport = simd_make_float2(float(width), float(height));
    u.atlasSize = simd_make_float2(float(kLabelAtlasWidth), float(kLabelAtlasHeight));
    u.cellSize = simd_make_float2(float(kLabelCellWidth), float(kLabelCellHeight));
    u.range = kLabelAtlasRange;
    u.columns = kLabelAtlasColumns;
    u.glyphCount = glyphs;
    return u;
}

u32 setLabelText(std::span<const u32> text, simd_float2 pen, float em, u32 ink, u32 halo,
                 std::vector<LabelGlyph>& out) {
    const float scale = em / kLabelAtlasEm;
    const float advance = kLabelAdvance * em;
    u32 missing = 0;
    for (usize k = 0; k < text.size(); ++k) {
        const std::optional<u32> cell = labelCell(text[k]);
        missing += cell ? 0 : 1;
        if (text[k] == ' ') {
            continue; // nothing to draw
        }
        const simd_float2 at = {pen.x + float(k) * advance, pen.y};
        const u32 drawn = cell.value_or(kLabelMissingCell);
        out.push_back({.origin = at - simd_make_float2(kLabelCellPenX, kLabelCellBaseline) * scale,
                       .end = simd_make_float2(0.0f, 0.0f),
                       .scale = scale,
                       .haloWidth = kLabelHalo * scale,
                       .cell = drawn,
                       .ink = ink,
                       .halo = halo,
                       .bounds = kLabelInkBounds[drawn]});
    }
    return missing;
}

} // namespace geo::render
