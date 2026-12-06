#include "annotate/drawings.h"

#include "annotate/read.h"
#include "annotate/strokes.h"
#include "base/fmt.h"
#include "base/json.h"
#include "render/labels.h"

#include <algorithm>
#include <cmath>

namespace geo::annotate {
namespace {

using Kind = json::Reader::Kind;

constexpr usize kMaxStringBytes = 4 * 4096;
constexpr u32 kMaxTextCharacters = 1000;
constexpr float kMaxPoints = 1000.0f; // a width, size, lift, offset or dash, in points
constexpr u32 kMaxDashes = 8;

// A look's fields as one item or the drawing's `look` gives them, each where given.
struct LookPatch {
    std::optional<u32> color;
    std::optional<Tone> tone;
    std::optional<float> opacity, width, lift;
    std::optional<std::vector<float>> dashes;
    std::optional<MarkHidden> hidden;
    std::optional<bool> onView;
    std::optional<Target> frame;
    std::optional<u32> frameDocument;

    // A colour or a tone given replaces the one under it; given both, the colour is drawn.
    void over(DrawLook& look) const {
        if (tone) {
            look.tone = tone;
            look.color.reset();
        }
        if (color) {
            look.color = color;
            look.tone = tone; // kept for the rank of a pin, if given
        }
        look.opacity = opacity.value_or(look.opacity);
        look.width = width.value_or(look.width);
        look.lift = lift.value_or(look.lift);
        if (dashes) {
            look.dashes = *dashes;
        }
        look.hidden = hidden.value_or(look.hidden);
        look.onView = onView.value_or(look.onView);
        if (frame) {
            look.frame = frame;
            look.frameDocument = frameDocument.value_or(0);
        }
    }
};

// A number from `least` to `most`.
bool numberIn(json::Reader& r, float& out, double least, double most) {
    double value = 0.0;
    if (!finite(r, value) || value < least || value > most) {
        return false;
    }
    out = float(value);
    return true;
}

// The dashes a pattern names: a role's pattern, as layers draw it, or one of the drawing's own.
std::optional<std::vector<float>> patternNamed(std::string_view name) {
    if (name == "solid" || name == "feature" || name == "measure" || name == "result") {
        return std::vector<float>{};
    } else if (name == "dashed") {
        return std::vector<float>{5, 3};
    } else if (name == "phantom" || name == "limit") {
        return std::vector<float>{14, 2, 2, 2, 2, 2};
    } else if (name == "centre" || name == "center") {
        return std::vector<float>{13, 2, 2, 3};
    }
    return std::nullopt;
}

bool dashList(json::Reader& r, std::vector<float>& out) {
    if (r.peek() == Kind::String) {
        std::string name;
        r.string(name);
        const std::optional<std::vector<float>> named = patternNamed(name);
        if (named) {
            out = *named;
        }
        return named.has_value();
    }
    if (r.peek() != Kind::Array) {
        r.skip();
        return false;
    }
    r.beginArray();
    bool ok = true;
    while (r.nextItem()) {
        float value = 0.0f;
        if (numberIn(r, value, 0.0, kMaxPoints) && out.size() < kMaxDashes) {
            out.push_back(value);
        } else {
            ok = false;
        }
    }
    // An odd list repeats, as SVG's does: [4] is 4 on, 4 off.
    if (out.size() % 2 == 1) {
        const std::vector<float> once = out;
        out.insert(out.end(), once.begin(), once.end());
    }
    float period = 0.0f, on = 0.0f;
    for (usize k = 0; k < out.size(); ++k) {
        period += out[k];
        on += k % 2 == 0 ? out[k] : 0.0f;
    }
    return ok && !out.empty() && out.size() <= kMaxDashes && on > 0.0f && period > 0.0f;
}

// One of a look's fields, if `name` is one; else false, and nothing read.
bool lookField(json::Reader& r, const std::string& name, LookPatch& look, std::string& why) {
    if (name == "colour" || name == "color") {
        std::string text;
        const std::optional<u32> color =
            annotate::text(r, text) ? colorNamed(text) : std::optional<u32>();
        if (color) {
            look.color = color;
        } else {
            why = "its colour is not \"#rrggbb\" or \"#rrggbbaa\"";
        }
    } else if (name == "tone") {
        std::string text;
        const std::optional<Tone> tone =
            annotate::text(r, text) ? toneNamed(text) : std::optional<Tone>();
        if (tone) {
            look.tone = tone;
        } else {
            why = "its tone is not one of the six";
        }
    } else if (name == "opacity") {
        float value = 0.0f;
        if (numberIn(r, value, 0.0, 1.0)) {
            look.opacity = value;
        } else {
            why = "its opacity is not from 0 to 1";
        }
    } else if (name == "width") {
        float value = 0.0f;
        if (numberIn(r, value, 0.0, 100.0) && value > 0.0f) {
            look.width = value;
        } else {
            why = "its width is not above 0 and at most 100 points";
        }
    } else if (name == "lift") {
        float value = 0.0f;
        if (numberIn(r, value, 0.0, 1000.0)) {
            look.lift = value;
        } else {
            why = "its lift is not from 0 to 1,000 points";
        }
    } else if (name == "pattern") {
        std::vector<float> dashes;
        if (dashList(r, dashes)) {
            look.dashes = std::move(dashes);
        } else {
            why = "its pattern is not a pattern's name or 1 to 8 lengths in points";
        }
    } else if (name == "hidden") {
        std::string text;
        annotate::text(r, text);
        if (text == "dashed" || text == "hide" || text == "faint" || text == "over") {
            look.hidden = text == "dashed"  ? kHiddenDashed
                          : text == "hide"  ? kHiddenHide
                          : text == "faint" ? kHiddenFaint
                                            : kHiddenOver;
        } else {
            why = "its hidden is not dashed, hide, faint or over";
        }
    } else if (name == "anchor") {
        std::string text;
        annotate::text(r, text);
        if (text == "model" || text == "view") {
            look.onView = text == "view";
        } else {
            why = "its anchor is not model or view";
        }
    } else if (name == "frame") {
        // A target, as layers name one, and the document it is in.
        if (r.peek() != Kind::Object) {
            r.skip();
            why = "its frame is not a target";
            return true;
        }
        Target target;
        std::string reason;
        u32 document = 0;
        if (annotate::target(r, target, reason, &document)) {
            look.frame = std::move(target);
            look.frameDocument = document;
        } else {
            why = fmt("its frame: {}",
                      reason.starts_with("its target ") ? reason.substr(11) : reason);
        }
    } else {
        return false;
    }
    return true;
}

bool sizedText(json::Reader& r, std::string& out) {
    return text(r, out) && !out.empty() && characters(out) <= kMaxTextCharacters;
}

// A point of a drawing: three numbers, or two for one on the view.
bool drawnPoint(json::Reader& r, Point& out, u32& dimensions) {
    if (r.peek() != Kind::Array) {
        r.skip();
        return false;
    }
    r.beginArray();
    u32 count = 0;
    bool ok = true;
    out = {};
    while (r.nextItem()) {
        double value = 0.0;
        if (finite(r, value) && std::abs(value) <= kMaxCoordinate && count < 3) {
            out[count] = value;
        } else {
            ok = false;
        }
        ++count;
    }
    dimensions = std::min(dimensions, count);
    return ok && (count == 2 || count == 3);
}

// A field's values, and its range's ends, are within this.
constexpr double kMaxFieldValue = 1e30;

// A colour map: a name, or two to 64 colours evenly spaced.
bool colourMap(json::Reader& r, render::ColourMap& out, std::string& why) {
    if (r.peek() == Kind::String) {
        std::string name;
        text(r, name);
        if (const std::optional<render::ColourMap> named = render::namedColourMap(name)) {
            out = *named;
            return true;
        }
        why = fmt("its field's map, {}, is not viridis, inferno, coolwarm or grey", name);
        return false;
    }
    if (r.peek() != Kind::Array) {
        r.skip();
        why = "its field's map is not a name or a list of colours";
        return false;
    }
    std::vector<u32> stops;
    bool ok = true;
    r.beginArray();
    while (r.nextItem()) {
        std::string color;
        const std::optional<u32> stop = text(r, color) ? colorNamed(color) : std::nullopt;
        ok = ok && stop.has_value();
        if (stop) {
            stops.push_back(*stop);
        }
    }
    if (!ok || stops.size() < 2 || stops.size() > 64) {
        why = "its field's map is not 2 to 64 colours like \"#rrggbb\"";
        return false;
    }
    out = render::colourMapThrough(stops);
    return true;
}

// A mesh's field: its values, one a point, a map and a range.
bool field(json::Reader& r, DrawField& out, std::string& why) {
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "its field is not an object";
        return false;
    }
    r.beginObject();
    out.map = *render::namedColourMap("viridis");
    std::string name;
    bool ok = true, hasValues = false;
    std::optional<std::array<double, 2>> range;
    while (r.nextMember(name)) {
        if (name == "values") {
            if (r.peek() != Kind::Array) {
                r.skip();
                ok = false;
                why = "its field's values are not a list of numbers";
                continue;
            }
            hasValues = true;
            r.beginArray();
            while (r.nextItem()) {
                double value = 0.0;
                if (finite(r, value) && std::abs(value) <= kMaxFieldValue) {
                    out.values.push_back(float(value));
                } else {
                    ok = false;
                    why = "its field's values are not numbers within 10^30";
                }
            }
        } else if (name == "map") {
            std::string reason;
            if (!colourMap(r, out.map, reason)) {
                ok = false;
                why = reason;
            }
        } else if (name == "range") {
            std::vector<double> ends;
            if (r.peek() == Kind::Array) {
                r.beginArray();
                while (r.nextItem()) {
                    double value = 0.0;
                    ends.push_back(finite(r, value) && std::abs(value) <= kMaxFieldValue
                                       ? value
                                       : std::nan(""));
                }
            } else {
                r.skip();
            }
            if (ends.size() == 2 && ends[0] < ends[1]) {
                range = std::array<double, 2>{ends[0], ends[1]};
            } else {
                ok = false;
                why = "its field's range is not two numbers, the first below the second";
            }
        } else {
            r.skip();
        }
    }
    if (!ok) {
        return false;
    }
    if (!hasValues) {
        why = "its field has no values";
        return false;
    }
    if (range) {
        out.low = float((*range)[0]);
        out.high = float((*range)[1]);
    } else if (!out.values.empty()) {
        const auto [low, high] = std::minmax_element(out.values.begin(), out.values.end());
        out.low = *low;
        out.high = *high;
    }
    return true;
}

// One item, or why it is skipped.
bool item(json::Reader& r, const LookPatch& common, DrawItem& out, std::string& why) {
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "it is not an object";
        return false;
    }
    r.beginObject();
    LookPatch own;
    std::string name, kind, layout;
    bool ok = true, hasKind = false;
    u32 dimensions = 3;
    while (r.nextMember(name)) {
        std::string reason;
        if (lookField(r, name, own, reason)) {
            if (!reason.empty()) {
                ok = false;
                why = reason;
            }
        } else if (name == "kind") {
            hasKind = text(r, kind);
        } else if (name == "points") {
            if (r.peek() != Kind::Array) {
                r.skip();
                ok = false;
                why = "its points are not a list";
                continue;
            }
            r.beginArray();
            while (r.nextItem()) {
                Point p;
                if (drawnPoint(r, p, dimensions)) {
                    out.points.push_back(p);
                } else {
                    ok = false;
                    why = "a point is not two or three numbers within a thousand kilometres";
                }
            }
        } else if (name == "at") {
            Point p;
            if (drawnPoint(r, p, dimensions)) {
                out.points.assign(1, p);
            } else {
                ok = false;
                why = "its at is not two or three numbers within a thousand kilometres";
            }
        } else if (name == "closed") {
            if (r.peek() == Kind::Bool) {
                r.boolean(out.closed);
            } else {
                r.skip();
            }
        } else if (name == "size") {
            if (!numberIn(r, out.size, 0.0, kMaxPoints) || out.size <= 0.0f) {
                ok = false;
                why = "its size is not above 0 and at most 1,000 points";
            }
        } else if (name == "shape") {
            std::string shape;
            text(r, shape);
            if (shape == "disc" || shape == "square" || shape == "diamond" || shape == "cross") {
                out.shape = shape == "disc"      ? DrawItem::Shape::Disc
                            : shape == "square"  ? DrawItem::Shape::Square
                            : shape == "diamond" ? DrawItem::Shape::Diamond
                                                 : DrawItem::Shape::Cross;
            } else {
                ok = false;
                why = "its shape is not disc, square, diamond or cross";
            }
        } else if (name == "text") {
            if (!sizedText(r, out.text)) {
                ok = false;
                why = "its text is not 1 to 1,000 characters";
            }
        } else if (name == "align") {
            std::string align;
            text(r, align);
            if (align == "start" || align == "middle" || align == "end") {
                out.align = align == "start"    ? DrawItem::Align::Start
                            : align == "middle" ? DrawItem::Align::Middle
                                                : DrawItem::Align::End;
            } else {
                ok = false;
                why = "its align is not start, middle or end";
            }
        } else if (name == "offset") {
            Point p;
            u32 two = 3;
            if (drawnPoint(r, p, two) && two == 2 && std::abs(p[0]) <= kMaxPoints &&
                std::abs(p[1]) <= kMaxPoints) {
                out.offset = {float(p[0]), float(p[1])};
            } else {
                ok = false;
                why = "its offset is not two numbers, in points, within 1,000";
            }
        } else if (name == "positions") {
            // A mesh's points, as a flat list: x, y, z, x, y, z, ...
            if (r.peek() != Kind::Array) {
                r.skip();
                ok = false;
                why = "its positions are not a list of numbers";
                continue;
            }
            r.beginArray();
            Point p{};
            u32 at = 0;
            while (r.nextItem()) {
                double value = 0.0;
                if (!finite(r, value) || std::abs(value) > kMaxCoordinate) {
                    ok = false;
                    why = "its positions are not numbers within a thousand kilometres";
                    continue;
                }
                p[at] = value;
                if (++at == 3) {
                    out.points.push_back(p);
                    at = 0;
                }
            }
            if (at != 0) {
                ok = false;
                why = "its positions are not three numbers a point";
            }
        } else if (name == "triangles") {
            if (r.peek() != Kind::Array) {
                r.skip();
                ok = false;
                why = "its triangles are not a list of indices";
                continue;
            }
            r.beginArray();
            while (r.nextItem()) {
                double value = 0.0;
                if (!finite(r, value) || value < 0.0 || value > 4294967295.0 ||
                    value != std::floor(value)) {
                    ok = false;
                    why = "its triangles are not indices into its positions";
                    continue;
                }
                out.triangles.push_back(u32(value));
            }
        } else if (name == "field") {
            std::string problem;
            out.field.emplace();
            if (!field(r, *out.field, problem)) {
                ok = false;
                why = problem;
            }
        } else if (name == "layout") {
            text(r, layout);
            if (layout != "fixed" && layout != "service") {
                ok = false;
                why = "its layout is not fixed or service";
            }
            out.service = layout == "service";
        } else {
            r.skip();
        }
    }
    if (!ok) {
        return false;
    }
    common.over(out.look);
    own.over(out.look);
    if (!hasKind || (kind != "line" && kind != "point" && kind != "text" && kind != "mesh")) {
        why = hasKind ? fmt("its kind, {}, is not line, point, text or mesh", kind)
                      : "it has no kind: line, point, text or mesh";
        return false;
    }
    out.kind = kind == "line"    ? DrawItem::Kind::Line
               : kind == "point" ? DrawItem::Kind::Point
               : kind == "text"  ? DrawItem::Kind::Text
                                 : DrawItem::Kind::Mesh;
    if (out.kind == DrawItem::Kind::Mesh) {
        if (out.look.onView) {
            why = "a mesh is drawn in the model, not on the view";
            return false;
        }
        if (out.points.size() < 3 || out.triangles.empty() || out.triangles.size() % 3 != 0) {
            why = "a mesh has three positions or more, and three indices a triangle";
            return false;
        }
        const usize count = out.points.size();
        if (std::any_of(out.triangles.begin(), out.triangles.end(),
                        [count](u32 index) { return index >= count; })) {
            why = "a triangle's index is past its positions";
            return false;
        }
        if (out.field && out.field->values.size() != count) {
            why = fmt("its field has {} values, and it has {} points: one a point",
                      out.field->values.size(), count);
            return false;
        }
        return true;
    }
    if (out.field) {
        why = fmt("a {} has no field; a mesh has", kind);
        return false;
    }
    if (!out.triangles.empty()) {
        why = fmt("a {} has no triangles", kind);
        return false;
    }
    if (out.kind == DrawItem::Kind::Line && out.points.size() < 2) {
        why = "a line has two points or more";
        return false;
    }
    if (out.kind != DrawItem::Kind::Line && out.points.size() != 1) {
        why = fmt("a {} has one point, its at", kind);
        return false;
    }
    if (out.kind == DrawItem::Kind::Text && out.text.empty()) {
        why = "a text has text";
        return false;
    }
    if (dimensions < 3 && !out.look.onView) {
        why = "a point in the model is three numbers; two are for the view";
        return false;
    }
    if (out.look.onView && out.look.frame) {
        why = "one on the view has no frame";
        return false;
    }
    if (out.kind == DrawItem::Kind::Text && out.service && out.look.onView) {
        why = "the label service lays out text in the model, not on the view";
        return false;
    }
    return true;
}

// `color` at `opacity` more.
u32 withOpacity(u32 color, float opacity) {
    const float alpha = float(color >> 24) * std::clamp(opacity, 0.0f, 1.0f);
    return (color & 0x00FFFFFFu) | (u32(std::lround(alpha)) << 24);
}

// A dash list as the shaders read it: its on stretches, start to end, over its period.
MarkPattern patternOf(const std::vector<float>& dashes) {
    MarkPattern p{};
    p.flags = u32(kStrokeNone) << kMarkStrokeShift;
    float at = 0.0f;
    float stretches[8] = {};
    for (usize k = 0; k < dashes.size(); ++k) {
        if (k % 2 == 0) {
            stretches[k] = at;
            stretches[k + 1] = at + dashes[k];
        }
        at += dashes[k];
    }
    p.on0 = simd_make_float4(stretches[0], stretches[1], stretches[2], stretches[3]);
    p.on1 = simd_make_float4(stretches[4], stretches[5], stretches[6], stretches[7]);
    p.period = at;
    return p;
}

void problemJson(std::string& out, u32 item, const Resolution& r) {
    out += fmt("{{\"item\": {}, \"status\": ", item);
    json::writeString(out, statusName(r.status));
    if (r.status == Status::Missing || r.status == Status::Ambiguous) {
        out += fmt(", \"step\": {}", r.step);
    }
    if (r.status == Status::Ambiguous) {
        out += fmt(", \"count\": {}", r.count);
    }
    out += "}";
}

} // namespace

bool readDrawing(std::string_view text, Drawing& out, std::string& error,
                 const DrawingLimits& limits) {
    out = {};
    if (text.size() > limits.bytes) {
        error = fmt("A drawing is at most {} bytes.", limits.bytes);
        return false;
    }
    json::Limits jsonLimits;
    jsonLimits.bytes = limits.bytes;
    jsonLimits.depth = 32;
    jsonLimits.string = kMaxStringBytes;
    json::Reader r(text, jsonLimits);
    if (r.peek() != Kind::Object) {
        error = r.failed() ? r.error() : "A drawing is a JSON object.";
        return false;
    }
    // The common look may come after the items, so the items are read with it at the end: kept as
    // text spans would cost a second parse, so the look is found first by a pass of its own.
    LookPatch common;
    {
        json::Reader first(text, jsonLimits);
        first.beginObject();
        std::string name;
        while (first.nextMember(name)) {
            if (name != "look" || first.peek() != Kind::Object) {
                first.skip();
                continue;
            }
            first.beginObject();
            std::string field;
            while (first.nextMember(field)) {
                std::string why;
                if (!lookField(first, field, common, why)) {
                    first.skip();
                } else if (!why.empty()) {
                    error = fmt("The drawing's look: {}.", why);
                    return false;
                }
            }
        }
    }
    r.beginObject();
    bool hasId = false, hasItems = false;
    u32 points = 0, texts = 0, triangles = 0;
    std::string name;
    while (r.nextMember(name)) {
        if (name == "id") {
            if (!annotate::text(r, out.id) || !validId(out.id)) {
                error = "The drawing's id is not 1 to 64 letters, digits and . _ : -.";
                return false;
            }
            hasId = true;
        } else if (name == "items") {
            if (r.peek() != Kind::Array) {
                error = "The drawing's items are not a list.";
                return false;
            }
            hasItems = true;
            r.beginArray();
            u32 index = 0;
            while (r.nextItem()) {
                if (index == limits.items) {
                    error = fmt("The drawing has more than {} items.", limits.items);
                    return false;
                }
                DrawItem drawn;
                std::string why;
                if (item(r, common, drawn, why)) {
                    points += u32(drawn.points.size());
                    texts += drawn.kind == DrawItem::Kind::Text ? 1 : 0;
                    triangles += u32(drawn.triangles.size() / 3);
                    out.items.push_back(std::move(drawn));
                } else {
                    out.items.emplace_back(); // keeps the items' places: drawn as nothing
                    out.items.back().kind = DrawItem::Kind::Line;
                    out.skipped.push_back(fmt("Item {}: {}.", index, why));
                }
                ++index;
                if (points > limits.points) {
                    error = fmt("The drawing's items have more than {} points.", limits.points);
                    return false;
                }
                if (texts > limits.texts) {
                    error = fmt("The drawing has more than {} texts.", limits.texts);
                    return false;
                }
                if (triangles > limits.triangles) {
                    error =
                        fmt("The drawing's meshes have more than {} triangles.", limits.triangles);
                    return false;
                }
            }
        } else {
            r.skip();
        }
    }
    if (r.failed() || !r.atEnd()) {
        error = r.failed() ? r.error() : "There is more after the drawing.";
        return false;
    }
    if (!hasId || !hasItems) {
        error = !hasId ? "The drawing has no id." : "The drawing has no items.";
        return false;
    }
    return true;
}

bool readDrawings(std::string_view text, std::vector<Drawing>& out, std::string& error,
                  const DrawingLimits& limits) {
    out.clear();
    if (text.size() > limits.bytes) {
        error = fmt("Drawings are at most {} bytes.", limits.bytes);
        return false;
    }
    json::Limits jsonLimits;
    jsonLimits.bytes = limits.bytes;
    jsonLimits.depth = 32;
    jsonLimits.string = kMaxStringBytes;
    json::Reader r(text, jsonLimits);
    if (r.peek() != Kind::Array) {
        error = r.failed() ? r.error() : "Drawings are a JSON list.";
        return false;
    }
    r.beginArray();
    DrawingLimits left = limits;
    while (r.nextItem()) {
        std::string_view one;
        if (!r.raw(one)) {
            break;
        }
        Drawing drawing;
        if (!readDrawing(one, drawing, error, left)) {
            error = fmt("Drawing {}: {}", out.size(), error);
            return false;
        }
        u32 points = 0, texts = 0, triangles = 0;
        for (const DrawItem& item : drawing.items) {
            points += u32(item.points.size());
            texts += item.kind == DrawItem::Kind::Text ? 1 : 0;
            triangles += u32(item.triangles.size() / 3);
        }
        left.items -= std::min(left.items, u32(drawing.items.size()));
        left.points -= std::min(left.points, points);
        left.texts -= std::min(left.texts, texts);
        left.triangles -= std::min(left.triangles, triangles);
        out.push_back(std::move(drawing));
    }
    if (r.failed() || !r.atEnd()) {
        error = r.failed() ? r.error() : "There is more after the drawings.";
        return false;
    }
    return true;
}

std::vector<std::array<float, 12>>
Drawings::placements(const DrawLook& look, const scene::Scene& scene, Resolution* fared) const {
    if (look.onView || !look.frame) {
        return {kIdentityFrame};
    }
    if (look.frameDocument >= scene.documentCount() ||
        !scene.document(look.frameDocument).hasModel()) {
        if (fared != nullptr) {
            fared->status = Status::Missing;
        }
        return {};
    }
    const format::SegmentView& model = scene.document(look.frameDocument).model();
    if (addresses_.size() < scene.documentCount()) {
        addresses_.resize(scene.documentCount());
    }
    std::unique_ptr<Addresses>& addresses = addresses_[look.frameDocument];
    if (!addresses || &addresses->model() != &model) {
        addresses = std::make_unique<Addresses>(model);
    }
    const Resolution resolution = addresses->resolve(*look.frame);
    if (fared != nullptr) {
        *fared = resolution;
    }
    std::vector<std::array<float, 12>> out;
    if (resolution.status == Status::Ok) {
        for (const u32 node : resolution.nodes) {
            if (const std::optional<std::array<float, 12>> frame = nodeFrame(model, node)) {
                out.push_back(*frame);
            }
        }
    }
    return out;
}

std::string Drawings::set(std::string owner, Drawing drawing, const scene::Scene& scene) {
    std::string report = "{\"drawing\": ";
    json::writeString(report, drawing.id);
    report += fmt(", \"items\": {}", drawing.items.size());
    std::string problems;
    u32 unplaced = 0;
    for (u32 i = 0; i < drawing.items.size(); ++i) {
        const DrawLook& look = drawing.items[i].look;
        if (!look.frame) {
            continue;
        }
        Resolution fared;
        if (placements(look, scene, &fared).empty()) {
            ++unplaced;
            if (!problems.empty()) {
                problems += ", ";
            }
            problemJson(problems, i, fared);
        }
    }
    report += fmt(", \"drawn\": {}", drawing.items.size() - drawing.skipped.size() - unplaced);
    if (!problems.empty()) {
        report += ", \"problems\": [" + problems + "]";
    }
    if (!drawing.skipped.empty()) {
        report += ", \"skipped\": [";
        for (usize k = 0; k < drawing.skipped.size(); ++k) {
            report += k > 0 ? ", " : "";
            json::writeString(report, drawing.skipped[k]);
        }
        report += "]";
    }
    report += "}";
    const auto same = [&](const Entry& s) {
        return s.owner == owner && s.drawing.id == drawing.id;
    };
    if (const auto it = std::find_if(shown_.begin(), shown_.end(), same); it != shown_.end()) {
        it->drawing = std::move(drawing);
    } else {
        shown_.push_back({std::move(owner), std::move(drawing)});
    }
    return report;
}

bool Drawings::clear(std::string_view owner, std::string_view id) {
    const usize before = shown_.size();
    std::erase_if(shown_, [&](const Entry& s) {
        return s.owner == owner && (id.empty() || s.drawing.id == id);
    });
    return shown_.size() != before;
}

void Drawings::build(const scene::Scene& scene, Marks& marks, std::vector<DrawnItem>& items) const {
    // Meshes are packed with the layers' in one request: theirs read back, then the drawings'.
    const bool meshes = std::any_of(shown_.begin(), shown_.end(), [](const Entry& entry) {
        return std::any_of(entry.drawing.items.begin(), entry.drawing.items.end(),
                           [](const DrawItem& item) { return item.kind == DrawItem::Kind::Mesh; });
    });
    MeshRequestWriter request;
    if (meshes && !marks.meshRequest.empty()) {
        format::MeshRequest kit;
        std::string error;
        if (format::readMeshRequest(marks.meshRequest, kit, error)) {
            std::vector<Point> points;
            for (const format::MeshRequestMesh& mesh : kit.meshes) {
                points.resize(mesh.pointCount);
                for (u32 k = 0; k < mesh.pointCount; ++k) {
                    const float* p = &kit.points[usize(mesh.firstPoint + k) * 3];
                    points[k] = {p[0], p[1], p[2]};
                }
                request.add(
                    points, std::span(kit.indices).subspan(mesh.firstIndex, mesh.indexCount),
                    std::span(kit.placements).subspan(mesh.firstPlacement, mesh.placementCount));
            }
        }
    }
    for (u32 d = 0; d < shown_.size(); ++d) {
        const Drawing& drawing = shown_[d].drawing;
        for (u32 i = 0; i < drawing.items.size(); ++i) {
            const DrawItem& item = drawing.items[i];
            if (item.points.empty()) {
                continue; // skipped when read
            }
            const DrawLook& look = item.look;
            const std::vector<std::array<float, 12>> frames = placements(look, scene, nullptr);
            if (frames.empty()) {
                continue;
            }
            const u32 mark = u32(marks.items.size());
            const Tone tone = look.tone.value_or(Tone::Note);
            const u32 flags = u32(kMarkOwn) | (look.onView ? u32(kMarkView) : 0u) |
                              (look.color ? 0u : u32(kMarkToneColor) | u32(tone));
            const u32 color = look.color ? withOpacity(*look.color, look.opacity)
                                         : withOpacity(0xFF000000u, look.opacity);
            // A point stands off a face by half its size, so one on a face shows whole.
            const bool cross = item.shape == DrawItem::Shape::Cross;
            const float pointSize = item.size > 0.0f ? item.size : cross ? 10.0f : 6.0f;
            const float lift =
                look.lift + (item.kind == DrawItem::Kind::Point ? 0.5f * pointSize : 0.0f);
            u32 lookWord = (u32(look.hidden) << kMarkHiddenShift) |
                           (std::min(u32(std::lround(lift * 4.0f)), 0xFFFu) << kMarkBiasShift);
            if (!look.dashes.empty() && marks.patterns.size() < kMarkPatternMask) {
                marks.patterns.push_back(patternOf(look.dashes));
                lookWord |= u32(marks.patterns.size()); // its place, plus one
            }
            const auto place = [&](const std::array<float, 12>& frame, const Point& p) {
                const Vec3 q = simd_make_double3(p[0], p[1], p[2]);
                return look.onView ? q : placed(frame, q);
            };
            std::optional<Aabb> bounds;
            const auto widen = [&](const Aabb& box) {
                bounds = bounds
                             ? Aabb{simd_min(bounds->min, box.min), simd_max(bounds->max, box.max)}
                             : box;
            };
            switch (item.kind) {
            case DrawItem::Kind::Mesh: {
                // Packed with the layers' meshes, a part at each placement, in its own look; past
                // the request's limits, drawn as nothing.
                if (!request.add(item.points, item.triangles, frames)) {
                    break;
                }
                u32 fieldOf = MarkMesh::kNoField;
                if (item.field) {
                    fieldOf = u32(marks.fields.size());
                    marks.fields.push_back(
                        {item.field->values, item.field->map, item.field->low, item.field->high});
                }
                marks.meshes.push_back(
                    {mark, tone, u32(frames.size()),
                     look.color ? std::optional<u32>(*look.color & 0x00FFFFFFu) : std::nullopt,
                     look.opacity * float(look.color.value_or(0xFF000000u) >> 24) / 255.0f,
                     fieldOf});
                Vec3 low =
                    simd_make_double3(item.points[0][0], item.points[0][1], item.points[0][2]);
                Vec3 high = low;
                for (const Point& p : item.points) {
                    const Vec3 q = simd_make_double3(p[0], p[1], p[2]);
                    low = simd_min(low, q);
                    high = simd_max(high, q);
                }
                for (const std::array<float, 12>& frame : frames) {
                    for (u32 corner = 0; corner < 8; ++corner) {
                        const Vec3 at =
                            placed(frame, simd_make_double3((corner & 1) ? high.x : low.x,
                                                            (corner & 2) ? high.y : low.y,
                                                            (corner & 4) ? high.z : low.z));
                        widen(Aabb{at, at});
                    }
                }
                break;
            }
            case DrawItem::Kind::Line: {
                StrokeWriter strokes(marks, mark, flags, {look.width, color, lookWord});
                std::vector<Vec3> points(item.points.size());
                for (const std::array<float, 12>& frame : frames) {
                    std::transform(item.points.begin(), item.points.end(), points.begin(),
                                   [&](const Point& p) { return place(frame, p); });
                    strokes.line(points, item.closed);
                }
                if (const std::optional<Aabb> box = strokes.bounds()) {
                    widen(*box);
                }
                break;
            }
            case DrawItem::Kind::Point: {
                const float size = pointSize;
                const u32 shape = item.shape == DrawItem::Shape::Square    ? kDotSquare
                                  : item.shape == DrawItem::Shape::Diamond ? kDotDiamond
                                                                           : kDotDisc;
                StrokeWriter strokes(marks, mark, flags,
                                     {size, color, lookWord | (shape << kMarkDotShift)});
                for (const std::array<float, 12>& frame : frames) {
                    const Vec3 at = place(frame, item.points[0]);
                    if (cross) {
                        strokes.stroke(at, at, 0.0, kStrokeCross);
                        strokes.stroke(at, at, 0.0, kStrokeCross, kMarkSecond);
                    } else {
                        strokes.stroke(at, at, 0.0, kStrokeDot);
                    }
                }
                if (const std::optional<Aabb> box = strokes.bounds()) {
                    widen(*box);
                }
                break;
            }
            case DrawItem::Kind::Text: {
                const std::vector<u32> codes = render::codePoints(item.text);
                for (const std::array<float, 12>& frame : frames) {
                    const Vec3 at = place(frame, item.points[0]);
                    if (item.service) {
                        marks.pins.push_back({at, shownLabel(item.text), mark, tone, look.color,
                                              look.opacity, u32(kLabelCircle)});
                    } else {
                        marks.labels.push_back({at, codes, mark, tone, look.color, look.opacity,
                                                item.size,
                                                simd_make_float2(item.offset[0], item.offset[1]),
                                                u8(item.align), look.onView});
                    }
                    if (!look.onView) {
                        widen(Aabb{at, at});
                    }
                }
                break;
            }
            }
            marks.items.push_back({kDrawnLayer, i, bounds, Show{}});
            if (bounds) {
                marks.takeIn(*bounds);
            }
            items.push_back({d, i});
        }
    }
    if (meshes) {
        marks.meshRequest = request.write();
    }
}

} // namespace geo::annotate
