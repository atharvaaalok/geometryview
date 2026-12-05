// Text for labels, set from the labels' glyph atlas (label_glyphs.h, ADR 0020 decision 7): IBM Plex
// Mono's single advance, so a line's width is its characters times 0.6 em, the same everywhere,
// with no font engine. The renderers draw what this sets after the composite.
#pragma once

#include "base/types.h"
#include "render/label_glyphs.h"
#include "shaders/shared/gpu_types.h"

#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace geo::render {

/// A glyph's advance, and the line box's ascent and descent, in ems (as gallery/text.h's).
inline constexpr float kLabelAdvance = 0.6f;
inline constexpr float kLabelAscent = 1.025f;
inline constexpr float kLabelDescent = 0.275f;

/// The halo round each glyph, in atlas pixels: about a tenth of an em, within the field's range.
inline constexpr float kLabelHalo = 3.0f;

/// The atlas cell drawn for a character the atlas lacks: a question mark.
inline constexpr u32 kLabelMissingCell = '?' - 0x20;

/// The atlas cell of a code point, or none if the atlas lacks it.
std::optional<u32> labelCell(u32 codePoint);

/// The code points of UTF-8 text; a malformed sequence is one U+FFFD.
std::vector<u32> codePoints(std::string_view utf8);

/// Colours as LabelGlyph keeps them: RGBA8, red in the low byte.
u32 packColor(float r, float g, float b, float a = 1.0f);

/// The labels' uniforms for a view `width` by `height` pixels drawing `glyphs` glyphs.
LabelUniforms labelUniforms(u32 width, u32 height, u32 glyphs);

/// Appends a glyph per character of `text`, on one line from `pen` (pixels from the view's top
/// left: the left end of the baseline), `em` pixels to the em. Returns how many characters the
/// atlas lacked; those are drawn as question marks.
u32 setLabelText(std::span<const u32> text, simd_float2 pen, float em, u32 ink, u32 halo,
                 std::vector<LabelGlyph>& out);

} // namespace geo::render
