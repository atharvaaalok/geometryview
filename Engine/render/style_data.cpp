#include "render/style_data.h"

#include "base/json.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>

namespace geo::render {
namespace {

constexpr std::array<std::string_view, kStyleCount> kBases = {
    "illustration", "metal", "clay", "blueprint", "technical", "studio"};

// Reads one style's members, saying the first thing wrong.
class Reader {
public:
    explicit Reader(std::string& error) : error_(error) {}

    bool failed() const { return !error_.empty(); }

    void fail(std::string text) {
        if (error_.empty()) {
            error_ = std::move(text);
        }
    }

    // Says so for each member of `object` not among `names`.
    void known(const json::Value& object, std::string_view where,
               std::initializer_list<std::string_view> names) {
        for (const auto& [name, value] : object.members()) {
            if (std::find(names.begin(), names.end(), name) == names.end()) {
                fail(std::string(where) + " has " + name + ", which a style doesn't.");
            }
        }
    }

    // An object member, or null if it is absent; a fault if it is something else.
    const json::Value* object(const json::Value& parent, std::string_view name) {
        const json::Value& value = parent[name];
        if (value.isNull()) {
            return nullptr;
        }
        if (!value.isObject()) {
            fail(std::string(name) + " is an object.");
            return nullptr;
        }
        return &value;
    }

    // A colour, #rrggbb, into `out`, if given.
    void color(const json::Value& parent, std::string_view name, Rgb& out) {
        const json::Value& value = parent[name];
        if (value.isNull()) {
            return;
        }
        if (const std::optional<Rgb> c = parsedColor(value)) {
            out = *c;
        } else {
            fail(std::string(name) + " is a colour: #rrggbb.");
        }
    }

    static std::optional<Rgb> parsedColor(const json::Value& value) {
        const std::string& text = value.asString();
        if (!value.isString() || text.size() != 7 || text[0] != '#') {
            return std::nullopt;
        }
        u32 rgb = 0;
        for (usize i = 1; i < 7; ++i) {
            const char c = text[i];
            const int digit = c >= '0' && c <= '9'   ? c - '0'
                              : c >= 'a' && c <= 'f' ? c - 'a' + 10
                              : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                     : -1;
            if (digit < 0) {
                return std::nullopt;
            }
            rgb = rgb << 4 | u32(digit);
        }
        return Rgb{float(rgb >> 16 & 0xFF) / 255.0f, float(rgb >> 8 & 0xFF) / 255.0f,
                   float(rgb & 0xFF) / 255.0f};
    }

    // A number from `least` to `most`, into `out`, if given.
    void number(const json::Value& parent, std::string_view name, float least, float most,
                float& out) {
        const json::Value& value = parent[name];
        if (value.isNull()) {
            return;
        }
        const double n = value.asNumber(std::nan(""));
        if (!value.isNumber() || !(n >= least && n <= most)) {
            fail(std::string(name) + " is a number from " + trimmed(least) + " to " +
                 trimmed(most) + ".");
            return;
        }
        out = float(n);
    }

    // True or false, into `out`, if given.
    void flag(const json::Value& parent, std::string_view name, bool& out) {
        const json::Value& value = parent[name];
        if (value.isNull()) {
            return;
        }
        if (value.kind() != json::Value::Kind::Bool) {
            fail(std::string(name) + " is true or false.");
            return;
        }
        out = value.asBool();
    }

    // Light, in linear radiance: three numbers from 0 to `most`.
    void light(const json::Value& parent, std::string_view name, float most, Rgb& out) {
        const json::Value& value = parent[name];
        if (value.isNull()) {
            return;
        }
        if (!value.isArray() || value.size() != 3 ||
            !std::all_of(value.items().begin(), value.items().end(), [&](const json::Value& v) {
                return v.isNumber() && v.asNumber() >= 0.0 && v.asNumber() <= most;
            })) {
            fail(std::string(name) + " is a light: three numbers, red, green and blue, from 0 to " +
                 trimmed(most) + ".");
            return;
        }
        out = Rgb{float(value[usize(0)].asNumber()), float(value[usize(1)].asNumber()),
                  float(value[usize(2)].asNumber())};
    }

private:
    static std::string trimmed(float n) {
        std::string text = std::to_string(n);
        text.erase(text.find_last_not_of('0') + 1);
        if (!text.empty() && text.back() == '.') {
            text.pop_back();
        }
        return text;
    }

    std::string& error_;
};

float luminance(Rgb c) {
    return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
}

} // namespace

std::optional<StyleData> parseStyle(std::string_view text, std::string& error) {
    error.clear();
    json::Value root;
    if (!json::parse(text, root, error,
                     {.bytes = 64 << 10, .depth = 8, .values = 4096, .string = 256})) {
        error = "A style is JSON: " + error;
        return std::nullopt;
    }
    Reader read(error);
    if (!root.isObject()) {
        read.fail("A style is a JSON object.");
        return std::nullopt;
    }
    read.known(root, "The style",
               {"schema", "name", "base", "dark", "sheet", "ink", "shadow", "parts", "hover",
                "selection", "occlusion", "ghost", "studio"});
    if (root["schema"].asString() != "geometryview.style/1") {
        read.fail("schema is \"geometryview.style/1\".");
    }
    const std::string& name = root["name"].asString();
    if (!root["name"].isString() || name.empty() || name.size() > 64) {
        read.fail("name is needed: text of 64 characters at most.");
    }
    const auto base = std::find(kBases.begin(), kBases.end(), root["base"].asString());
    if (!root["base"].isString() || base == kBases.end()) {
        read.fail("base is a built-in style: illustration, metal, clay, blueprint, technical or "
                  "studio.");
        return std::nullopt;
    }
    StyleData data{name, styleNamed(StyleName(base - kBases.begin()))};
    Style& s = data.style;
    s.label = "";
    s.note = "";

    bool sheetGiven = false;
    if (const json::Value* sheet = read.object(root, "sheet")) {
        sheetGiven = true;
        read.known(*sheet, "sheet", {"top", "bottom", "colour", "vignette", "grain", "grid"});
        read.color(*sheet, "colour", s.sheet.top);
        read.color(*sheet, "colour", s.sheet.bottom);
        read.color(*sheet, "top", s.sheet.top);
        read.color(*sheet, "bottom", s.sheet.bottom);
        read.number(*sheet, "vignette", 0.0f, 1.0f, s.sheet.vignette);
        read.flag(*sheet, "grain", s.sheet.grain);
        if (const json::Value* grid = read.object(*sheet, "grid")) {
            read.known(*grid, "sheet.grid", {"colour", "alpha", "pitch"});
            read.color(*grid, "colour", s.sheet.gridColor);
            read.number(*grid, "alpha", 0.0f, 1.0f, s.sheet.gridAlpha);
            read.number(*grid, "pitch", 0.0f, 200.0f, s.sheet.gridPitch);
            if (s.sheet.gridPitch > 0.0f && s.sheet.gridPitch < 4.0f) {
                read.fail("sheet.grid.pitch is 0, for no grid, or 4 points or more.");
            }
        }
    }
    // A dark sheet takes light ink over it; said, or else read from the sheet itself.
    s.dark = sheetGiven ? luminance((s.sheet.top + s.sheet.bottom) * 0.5f) < 0.4f : s.dark;
    read.flag(root, "dark", s.dark);

    if (const json::Value* ink = read.object(root, "ink")) {
        read.known(
            *ink, "ink",
            {"colour", "alpha", "silhouette", "part", "crease", "highlight", "fold", "ghost"});
        read.color(*ink, "colour", s.ink.color);
        read.number(*ink, "alpha", 0.0f, 1.0f, s.ink.alpha);
        read.number(*ink, "silhouette", 0.0f, 8.0f, s.ink.silhouette);
        read.number(*ink, "part", 0.0f, 8.0f, s.ink.part);
        read.number(*ink, "crease", 0.0f, 8.0f, s.ink.crease);
        read.number(*ink, "highlight", 0.0f, 8.0f, s.ink.highlight);
        read.number(*ink, "fold", 0.0f, 1.0f, s.ink.fold);
        read.number(*ink, "ghost", 0.0f, 8.0f, s.ink.ghost);
    }
    if (const json::Value* shadow = read.object(root, "shadow")) {
        read.known(*shadow, "shadow", {"colour", "alpha", "soft", "cast"});
        read.color(*shadow, "colour", s.shadow.color);
        read.number(*shadow, "alpha", 0.0f, 1.0f, s.shadow.alpha);
        read.number(*shadow, "soft", 0.0f, 40.0f, s.shadow.soft);
        read.flag(*shadow, "cast", s.shadow.on);
    }
    const json::Value& parts = root["parts"];
    if (!parts.isNull()) {
        if (!parts.isArray() || parts.size() < 2 || parts.size() > s.cycle.size()) {
            read.fail("parts is a list of 2 to 12 colours, which parts take in turn.");
        } else {
            for (usize i = 0; i < parts.size(); ++i) {
                const std::optional<Rgb> c = Reader::parsedColor(parts[i]);
                if (!c) {
                    read.fail("parts are colours: #rrggbb.");
                    break;
                }
                s.cycle[i] = *c;
            }
            s.cycleCount = u32(parts.size());
        }
    }
    if (const json::Value* hover = read.object(root, "hover")) {
        read.known(*hover, "hover", {"colour", "amount"});
        read.color(*hover, "colour", s.hover);
        read.number(*hover, "amount", 0.0f, 1.0f, s.hoverAmount);
    }
    if (!root["selection"].isNull()) {
        Rgb selection{};
        read.color(root, "selection", selection);
        s.selection = selectionTexels(s, selection);
    }
    read.number(root, "occlusion", 0.0f, 1.0f, s.ao);
    if (const json::Value* ghost = read.object(root, "ghost")) {
        read.known(*ghost, "ghost", {"alpha", "lines"});
        read.number(*ghost, "alpha", 0.0f, 1.0f, s.ghostAlpha);
        read.number(*ghost, "lines", 0.0f, 1.0f, s.ghostLineAlpha);
    }
    if (const json::Value* studio = read.object(root, "studio")) {
        read.known(*studio, "studio",
                   {"sky", "floor", "key", "band", "fill", "sharpness", "strips", "exposure",
                    "contrast", "metalDiffuse"});
        if (!s.physical) {
            read.fail("studio is a physical style's: its base is metal, clay or studio.");
        }
        Studio& st = s.studio;
        read.light(*studio, "sky", 4.0f, st.sky);
        read.light(*studio, "floor", 4.0f, st.floor);
        read.light(*studio, "key", 4.0f, st.key);
        read.light(*studio, "band", 4.0f, st.band);
        read.light(*studio, "fill", 4.0f, st.fill);
        read.number(*studio, "sharpness", 0.0f, 1.0f, st.sharpness);
        const json::Value& strips = (*studio)["strips"];
        if (!strips.isNull()) {
            if (!strips.isArray() || strips.size() != 2 || !strips[usize(0)].isNumber() ||
                !strips[usize(1)].isNumber() || strips[usize(0)].asNumber() < 0.0 ||
                strips[usize(0)].asNumber() > 2.0 || strips[usize(1)].asNumber() < 0.0 ||
                strips[usize(1)].asNumber() > 2.0) {
                read.fail("strips are two numbers, the right's and the left's, from 0 to 2.");
            } else {
                st.strips = {float(strips[usize(0)].asNumber()),
                             float(strips[usize(1)].asNumber())};
            }
        }
        read.number(*studio, "exposure", 0.2f, 4.0f, st.exposure);
        read.number(*studio, "contrast", 0.0f, 1.0f, st.contrast);
        read.number(*studio, "metalDiffuse", 0.0f, 1.0f, st.metalDiffuse);
    }
    if (read.failed()) {
        return std::nullopt;
    }
    return data;
}

} // namespace geo::render
