// Styles from extensions, as data (ADR 0023, decision 2; render/style_data.h): a built-in style
// with its settings changed, read strictly, so a mistake says where rather than drawing something
// else.
#include "engine.h"
#include "render/style_data.h"

#include <doctest/doctest.h>

#include <cmath>
#include <string>

using namespace geo;
using namespace geo::render;

namespace {

bool near(Rgb a, Rgb b) {
    return std::abs(a.x - b.x) < 1e-3f && std::abs(a.y - b.y) < 1e-3f &&
           std::abs(a.z - b.z) < 1e-3f;
}

std::string refused(const std::string& json) {
    std::string error;
    CHECK_FALSE(parseStyle(json, error).has_value());
    return error;
}

const std::string kHead = R"("schema": "geometryview.style/1", "name": "Night shop")";

} // namespace

TEST_CASE("a style from an extension is its base with its settings changed") {
    std::string error;
    const std::optional<StyleData> data = parseStyle(R"({)" + kHead + R"(, "base": "metal",
        "sheet": { "top": "#101214", "bottom": "#202428", "vignette": 0.25, "grid": { "colour": "#FFFFFF", "alpha": 0.05, "pitch": 24 } },
        "ink": { "colour": "#E8E4DA", "silhouette": 1.5, "crease": 0 },
        "shadow": { "colour": "#000000", "alpha": 0.6, "cast": true },
        "parts": ["#FF0000", "#00FF00", "#0000FF"],
        "hover": { "colour": "#FFFF00", "amount": 0.5 },
        "selection": "#3366CC",
        "occlusion": 0.4,
        "ghost": { "alpha": 0.3, "lines": 0.6 },
        "studio": { "key": [2, 2, 1.9], "exposure": 1.2, "strips": [0.1, 0.2] } })",
                                                     error);
    REQUIRE_MESSAGE(data.has_value(), error);
    const Style& s = data->style;
    const Style& metal = styleNamed(StyleName::Metal);
    CHECK(data->name == "Night shop");
    CHECK(s.name == StyleName::Metal);
    CHECK(s.physical);
    CHECK(near(s.sheet.top, Rgb{16 / 255.0f, 18 / 255.0f, 20 / 255.0f}));
    CHECK(s.sheet.gridPitch == 24.0f);
    CHECK(s.dark); // read from the sheet, which is dark
    CHECK(near(s.ink.color, Rgb{232 / 255.0f, 228 / 255.0f, 218 / 255.0f}));
    CHECK(s.ink.silhouette == 1.5f);
    CHECK(s.ink.crease == 0.0f);
    CHECK(s.ink.part == metal.ink.part); // what it doesn't say is its base's
    CHECK(s.shadow.alpha == doctest::Approx(0.6f));
    CHECK(s.ao == doctest::Approx(0.4f));
    CHECK(s.studio.key.x == 2.0f);
    CHECK(s.studio.exposure == doctest::Approx(1.2f));
    CHECK(s.studio.sky.x == metal.studio.sky.x);
    CHECK(s.cycleCount == 3);

    // Parts take its colours in turn, the fourth the first again.
    const auto partColour = [&](u32 index) {
        return bodyTexels(s, Look{.kind = Look::Kind::Cycle, .index = index})[0] & 0x00FFFFFFu;
    };
    CHECK(partColour(0) == 0x0000FFu); // texels hold red in the low byte
    CHECK(partColour(1) == 0x00FF00u);
    CHECK(partColour(2) == 0xFF0000u);
    CHECK(partColour(3) == partColour(0));
    // A material's look is its base's: only the colours parts take in turn are the style's.
    const Look steel{.kind = Look::Kind::Material, .material = MaterialClass::Steel};
    CHECK(bodyTexels(s, steel) == bodyTexels(metal, steel));
    CHECK(s.selection != metal.selection);
}

TEST_CASE("a style's sheet says whether it is dark, unless the style says so itself") {
    std::string error;
    const auto read = [&](const std::string& rest) {
        const std::optional<StyleData> data = parseStyle("{" + kHead + ", " + rest + "}", error);
        REQUIRE_MESSAGE(data.has_value(), error);
        return data->style;
    };
    CHECK_FALSE(read(R"("base": "studio", "sheet": { "colour": "#F4F1EA" })").dark);
    CHECK(read(R"("base": "illustration", "sheet": { "colour": "#14161A" })").dark);
    CHECK(read(R"("base": "studio")").dark); // its base's, with no sheet
    CHECK_FALSE(read(R"("base": "blueprint", "dark": false)").dark);
}

TEST_CASE("a style that isn't as the schema says is refused, saying where") {
    CHECK(refused("[1]") == "A style is a JSON object.");
    CHECK(refused("{ nope").find("A style is JSON") == 0);
    CHECK(
        refused(R"({)" + kHead + R"(, "base": "watercolour"})").find("base is a built-in style") ==
        0);
    CHECK(refused(R"({"schema": "geometryview.style/2", "name": "x", "base": "clay"})") ==
          "schema is \"geometryview.style/1\".");
    CHECK(refused(R"({)" + kHead + R"(, "base": "clay", "shader": "x"})") ==
          "The style has shader, which a style doesn't.");
    CHECK(refused(R"({)" + kHead + R"(, "base": "clay", "ink": { "colour": "red" }})") ==
          "colour is a colour: #rrggbb.");
    CHECK(refused(R"({)" + kHead + R"(, "base": "clay", "ink": { "silhouette": 12 }})") ==
          "silhouette is a number from 0 to 8.");
    CHECK(refused(R"({)" + kHead + R"(, "base": "clay", "parts": ["#000000"]})") ==
          "parts is a list of 2 to 12 colours, which parts take in turn.");
    CHECK(refused(R"({)" + kHead + R"(, "base": "technical", "studio": { "exposure": 1 }})") ==
          "studio is a physical style's: its base is metal, clay or studio.");
    CHECK(refused(R"({)" + kHead + R"(, "base": "clay", "sheet": { "grid": { "pitch": 2 } }})") ==
          "sheet.grid.pitch is 0, for no grid, or 4 points or more.");
}

TEST_CASE("geo_style_read gives the interface what it needs of a style, or why it can't") {
    const std::string json = "{" + kHead + R"(, "base": "technical", "shadow": { "cast": true }})";
    GeoStyleFacts facts{};
    char error[200] = "";
    REQUIRE(geo_style_read(json.data(), json.size(), &facts, error, sizeof error));
    CHECK(facts.base == GeoStyleTechnical);
    CHECK(facts.casts_shadow);
    CHECK_FALSE(facts.on_dark);
    CHECK_FALSE(facts.color_modes);
    CHECK(facts.sheet.top[0] == 1.0f);

    const std::string bad = R"({"schema": "geometryview.style/1"})";
    CHECK_FALSE(geo_style_read(bad.data(), bad.size(), &facts, error, 12));
    CHECK(std::string(error) == "name is nee"); // cut to the room given, ended with a zero
}
