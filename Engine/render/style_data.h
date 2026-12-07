// A style from an extension, as data (ADR 0023, decision 2; Docs/api/style-1.schema.json): a
// built-in style, named as its base, with its settings changed: the sheet, the ink, the shadow,
// the colours parts take, hover and selection, and a physical style's studio lights. No shader
// code, so it draws as the built-in styles do, on every surface and in pictures.
#pragma once

#include "render/style.h"

#include <optional>
#include <string>
#include <string_view>

namespace geo::render {

/// A style read from its JSON: its name, as the person's list shows it, and the style.
struct StyleData {
    std::string name;
    Style style;
};

/// Reads a style (geometryview.style/1). Returns nothing, with `error` saying why, if anything in
/// it is not as the schema says: an unknown key or base, a colour that isn't #rrggbb, or a number
/// out of its range.
std::optional<StyleData> parseStyle(std::string_view json, std::string& error);

} // namespace geo::render
