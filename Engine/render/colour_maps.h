// Colour maps, in which a field's values are drawn (ADR 0023, "Appearance"): a few named ones
// and any an extension gives as stops. Each is 256 colours, which the shaders blend between.
#pragma once

#include "base/types.h"

#include <array>
#include <optional>
#include <span>
#include <string_view>

namespace geo::render {

inline constexpr u32 kColourMapEntries = 256;

/// A map's colours as palette texels: red, green and blue bytes from the low one, opaque.
using ColourMap = std::array<u32, kColourMapEntries>;

/// The maps by name. viridis and inferno, perceptually even, are matplotlib's (CC0); coolwarm,
/// diverging, is Kenneth Moreland's, as matplotlib samples it; grey runs black to white.
inline constexpr std::array<std::string_view, 4> kColourMapNames = {"viridis", "inferno",
                                                                    "coolwarm", "grey"};

/// A named map, or none for a name not among kColourMapNames.
std::optional<ColourMap> namedColourMap(std::string_view name);

/// A map through two or more evenly spaced stops, each RGBA8 with red in the low byte (as
/// annotate::colorNamed reads them; alpha is left out), blended in sRGB as the shaders blend the
/// map's colours.
ColourMap colourMapThrough(std::span<const u32> stops);

/// The map's colour at `t`, 0 to 1, clamped, opaque RGBA8 with red in the low byte, blended as the
/// shaders blend.
u32 colourAt(const ColourMap& map, float t);

} // namespace geo::render
