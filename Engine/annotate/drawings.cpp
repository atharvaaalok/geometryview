#include "annotate/drawings.h"

#include "annotate/layout.h"
#include "annotate/read.h"
#include "annotate/strokes.h"
#include "base/fmt.h"
#include "base/json.h"
#include "render/labels.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <numbers>
#include <unordered_map>
#include <unordered_set>

namespace geo::annotate {
namespace {

using Kind = json::Reader::Kind;

constexpr usize kMaxStringBytes = 4 * 4096;
constexpr u32 kMaxTextCharacters = 1000;
constexpr float kMaxPoints = 1000.0f; // a width, size, lift, offset or dash, in points
constexpr u32 kMaxDashes = 8;
constexpr u32 kMaxGlyphsListed = 1000; // items the report lists with characters the labels lack
// How far a legend's bar sits below its top with a title, in ems: the title's box, halo and
// descenders, clear of the top value's.
constexpr float kLegendTitle = 1.8f;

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
            why = "its pattern is not a pattern's name, or a dash list in points of 2, 4, 6 or 8 "
                  "lengths, or 1 or 3, which repeat";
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

// Numbers within kMaxFieldValue, or none if any is not one.
std::optional<std::vector<double>> numbers(json::Reader& r) {
    if (r.peek() != Kind::Array) {
        r.skip();
        return std::nullopt;
    }
    std::vector<double> out;
    bool ok = true;
    r.beginArray();
    while (r.nextItem()) {
        double value = 0.0;
        ok = finite(r, value) && std::abs(value) <= kMaxFieldValue && ok;
        out.push_back(value);
    }
    return ok ? std::optional(std::move(out)) : std::nullopt;
}

// Two numbers, the first below the second.
std::optional<std::array<double, 2>> rangeOf(json::Reader& r) {
    const std::optional<std::vector<double>> ends = numbers(r);
    if (!ends || ends->size() != 2 || !((*ends)[0] < (*ends)[1])) {
        return std::nullopt;
    }
    return std::array<double, 2>{(*ends)[0], (*ends)[1]};
}

// A colour map: a name, or two to 64 colours evenly spaced. `whose` names it in a reason.
bool colourMap(json::Reader& r, render::ColourMap& out, std::string& why,
               std::string_view whose = "its field's map") {
    if (r.peek() == Kind::String) {
        std::string name;
        text(r, name);
        if (const std::optional<render::ColourMap> named = render::namedColourMap(name)) {
            out = *named;
            return true;
        }
        why = fmt("{}, {}, is not viridis, inferno, coolwarm or grey", whose, name);
        return false;
    }
    if (r.peek() != Kind::Array) {
        r.skip();
        why = fmt("{} is not a name or a list of colours", whose);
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
        why = fmt("{} is not 2 to 64 colours like \"#rrggbb\"", whose);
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
            range = rangeOf(r);
            if (!range) {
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
    bool ok = true, hasKind = false, hasOffset = false, standsOff = false;
    std::optional<Point> from, to, side; // a dimension's
    u32 dimensions = 3;
    // A legend's map and range, kept apart until its kind is known.
    render::ColourMap legendMap = *render::namedColourMap("viridis");
    std::optional<std::array<double, 2>> legendRange;
    std::string legendKey; // one of a legend's own fields, if it has any
    std::string meshKey;   // one of a mesh's own looks, if it has any
    std::optional<LookPatch> edges; // a mesh's own edges' look
    while (r.nextMember(name)) {
        std::string reason;
        if (lookField(r, name, own, reason)) {
            if (!reason.empty()) {
                ok = false;
                why = reason;
            }
        } else if (name == "kind") {
            hasKind = text(r, kind);
        } else if (name == "id") {
            if (!text(r, out.id) || !validId(out.id)) {
                ok = false;
                why = "its id is not 1 to 64 letters, digits and . _ : -";
            }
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
        } else if (name == "arrows") {
            std::string arrows;
            text(r, arrows);
            if (arrows == "start" || arrows == "end" || arrows == "both") {
                out.arrows = arrows == "start" ? DrawItem::Arrows::Start
                             : arrows == "end" ? DrawItem::Arrows::End
                                               : DrawItem::Arrows::Both;
            } else {
                ok = false;
                why = "its arrows are not start, end or both";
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
        } else if (name == "offset" && r.peek() == Kind::Number) {
            // A line's or a dimension's: how far it stands off its points, in points.
            standsOff = true;
            if (!numberIn(r, out.standOff, -kMaxPoints, kMaxPoints)) {
                ok = false;
                why = "its offset is not a number of points within 1,000";
            }
        } else if (name == "from" || name == "to") {
            Point p;
            if (drawnPoint(r, p, dimensions)) {
                (name == "from" ? from : to) = p;
            } else {
                ok = false;
                why = fmt("its {} is not two or three numbers within a thousand kilometres", name);
            }
        } else if (name == "side") {
            Point p;
            u32 three = 3;
            if (drawnPoint(r, p, three) && three == 3 &&
                (p[0] != 0.0 || p[1] != 0.0 || p[2] != 0.0)) {
                side = p;
            } else {
                ok = false;
                why = "its side is not three numbers, a direction in the model";
            }
        } else if (name == "offset") {
            hasOffset = true;
            Point p;
            u32 two = 3;
            if (drawnPoint(r, p, two) && two == 2 && std::abs(p[0]) <= kMaxPoints &&
                std::abs(p[1]) <= kMaxPoints) {
                out.offset = {float(p[0]), float(p[1])};
            } else {
                ok = false;
                why = "its offset is not two numbers, in points, within 1,000";
            }
        } else if (name == "cap" || name == "outline") {
            meshKey = name;
            bool value = true;
            if (r.peek() == Kind::Bool && r.boolean(value)) {
                (name == "cap" ? out.cap : out.outline) = value;
            } else {
                r.skip();
                ok = false;
                why = fmt("its {} is not true or false", name);
            }
        } else if (name == "edges") {
            // false for none, or a look of their own: the mesh's own colour or tone, width,
            // pattern, hidden and lift where it gives none, at an opacity of 1.
            meshKey = name;
            if (r.peek() == Kind::Bool) {
                bool value = true;
                r.boolean(value);
                out.edges = value ? DrawItem::Edges::Style : DrawItem::Edges::None;
                continue;
            }
            if (r.peek() != Kind::Object) {
                r.skip();
                ok = false;
                why = "its edges are not a look, nor false";
                continue;
            }
            r.beginObject();
            edges.emplace();
            std::string member;
            while (r.nextMember(member)) {
                std::string problem;
                if (member == "anchor" || member == "frame") {
                    r.skip();
                    problem = fmt("its {} is the mesh's", member);
                } else if (!lookField(r, member, *edges, problem)) {
                    r.skip();
                }
                if (!problem.empty()) {
                    ok = false;
                    why = "its edges' " + problem.substr(4);
                }
            }
            out.edges = DrawItem::Edges::Own;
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
        } else if (name == "map") {
            legendKey = name;
            std::string problem;
            if (!colourMap(r, legendMap, problem, "its map")) {
                ok = false;
                why = problem;
            }
        } else if (name == "range") {
            legendKey = name;
            legendRange = rangeOf(r);
            if (!legendRange) {
                ok = false;
                why = "its range is not two numbers, the first below the second";
            }
        } else if (name == "title") {
            legendKey = name;
            if (!sizedText(r, out.text)) {
                ok = false;
                why = "its title is not 1 to 1,000 characters";
            }
        } else if (name == "ticks") {
            legendKey = name;
            if (r.peek() == Kind::Number) {
                float count = 0.0f;
                if (numberIn(r, count, 2.0, 11.0) && count == std::floor(count)) {
                    out.tickCount = u32(count);
                } else {
                    ok = false;
                    why = "its ticks are not 2 to 11, or up to 11 values";
                }
            } else if (const std::optional<std::vector<double>> values = numbers(r);
                       values && values->size() <= 11) {
                out.ticks = *values;
                out.tickCount = 0;
            } else {
                ok = false;
                why = "its ticks are not 2 to 11, or up to 11 values";
            }
        } else if (name == "bar") {
            legendKey = name;
            const std::optional<std::vector<double>> sides = numbers(r);
            if (sides && sides->size() == 2 && (*sides)[0] >= 1.0 && (*sides)[0] <= kMaxPoints &&
                (*sides)[1] >= 1.0 && (*sides)[1] <= kMaxPoints) {
                out.bar = {float((*sides)[0]), float((*sides)[1])};
            } else {
                ok = false;
                why = "its bar is not a width and a length, each 1 to 1,000 points";
            }
        } else if (name == "direction") {
            legendKey = name;
            std::string direction;
            text(r, direction);
            if (direction == "up" || direction == "right") {
                out.across = direction == "right";
            } else {
                ok = false;
                why = "its direction is not up or right";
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
    if (!hasKind || (kind != "line" && kind != "point" && kind != "text" && kind != "mesh" &&
                     kind != "legend" && kind != "dimension")) {
        why = hasKind
                  ? fmt("its kind, {}, is not line, point, text, mesh, legend or dimension", kind)
                  : "it has no kind: line, point, text, mesh, legend or dimension";
        return false;
    }
    out.kind = kind == "line"        ? DrawItem::Kind::Line
               : kind == "point"     ? DrawItem::Kind::Point
               : kind == "text"      ? DrawItem::Kind::Text
               : kind == "mesh"      ? DrawItem::Kind::Mesh
               : kind == "dimension" ? DrawItem::Kind::Dimension
                                     : DrawItem::Kind::Legend;
    if ((from || to || side) && out.kind != DrawItem::Kind::Dimension) {
        why = fmt("a {} has no {}; a dimension has", kind, from ? "from" : to ? "to" : "side");
        return false;
    }
    if (out.arrows != DrawItem::Arrows::None) {
        if (out.kind != DrawItem::Kind::Line) {
            why = fmt("a {} has no arrows; a line has", kind);
            return false;
        }
        if (out.closed) {
            why = "a closed line has no ends for arrows";
            return false;
        }
    }
    if (standsOff && out.kind != DrawItem::Kind::Line && out.kind != DrawItem::Kind::Dimension) {
        why = out.kind == DrawItem::Kind::Text
                  ? "a text's offset is two numbers, in points, right and down"
                  : fmt("a {} has no offset", kind);
        return false;
    }
    if (out.kind == DrawItem::Kind::Dimension) {
        // Between its two points, in the model, its value set beside it.
        if (!from || !to || !out.points.empty()) {
            why = "a dimension has from and to, and no other points";
            return false;
        }
        if (out.look.onView) {
            why = "a dimension is drawn in the model, not on the view";
            return false;
        }
        if (hasOffset) {
            why = "a dimension's offset is one number, in points, how far it stands off";
            return false;
        }
        out.points = {*from, *to};
        if (side) {
            // To one side of its line, a degree off it at least, or it says nothing.
            const Vec3 s = simd_normalize(simd_make_double3((*side)[0], (*side)[1], (*side)[2]));
            const Vec3 span = simd_make_double3((*to)[0] - (*from)[0], (*to)[1] - (*from)[1],
                                                (*to)[2] - (*from)[2]);
            if (simd_length(span) > 0.0 &&
                std::abs(simd_dot(s, simd_normalize(span))) > std::cos(std::numbers::pi / 180.0)) {
                why = "its side runs along its line, not to one side of it";
                return false;
            }
            out.side = side;
        }
    }
    if (!meshKey.empty() && out.kind != DrawItem::Kind::Mesh) {
        why = fmt("a {} has no {}; a mesh has", kind, meshKey);
        return false;
    }
    if (edges) {
        out.edgeLook = out.look;
        out.edgeLook.opacity = 1.0f;
        edges->over(out.edgeLook);
    }
    if (out.kind == DrawItem::Kind::Legend) {
        // On the view, always: a key to colours, wherever the model turns.
        if (out.points.size() != 1 || dimensions != 2) {
            why = "a legend has one point, its at, two numbers on the view";
            return false;
        }
        if (out.look.frame) {
            why = "a legend is on the view, and has no frame";
            return false;
        }
        if (!legendRange) {
            why = "a legend has a range: the values at its map's ends";
            return false;
        }
        if (out.field || !out.triangles.empty()) {
            why = "a legend has a map and a range, not a field";
            return false;
        }
        const auto outside = [&](double value) {
            return value < (*legendRange)[0] || value > (*legendRange)[1];
        };
        if (std::any_of(out.ticks.begin(), out.ticks.end(), outside)) {
            why = "a tick is outside its range";
            return false;
        }
        out.look.onView = true;
        out.field = DrawField{{}, legendMap, float((*legendRange)[0]), float((*legendRange)[1])};
        return true;
    }
    if (!legendKey.empty()) {
        why = fmt("a {} has no {}; a legend has", kind, legendKey);
        return false;
    }
    if (out.kind == DrawItem::Kind::Mesh) {
        if (out.look.onView) {
            why = "a mesh is drawn in the model, not on the view";
            return false;
        }
        if (out.points.empty() && out.triangles.empty() && !out.id.empty()) {
            out.kept = true; // its last version's points and triangles, found as it is set
            return true;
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
    if (out.kind != DrawItem::Kind::Line && out.kind != DrawItem::Kind::Dimension &&
        out.points.size() != 1) {
        why = fmt("a {} has one point, its at", kind);
        return false;
    }
    if (out.kind == DrawItem::Kind::Text && out.text.empty()) {
        why = "a text has text";
        return false;
    }
    if (hasOffset && out.kind != DrawItem::Kind::Text) {
        why = out.kind == DrawItem::Kind::Line
                  ? "a line's offset is one number, in points, how far it stands off"
                  : fmt("a {} has no offset", kind);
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

// A legend's tick value, short: four figures, and a power of ten only when far from 1.
std::string tickText(double value) {
    if (value == 0.0) {
        return "0"; // never -0
    }
    // Rounded to its figures, then written as the shortest that reads back: 0.1235, not
    // 0.12350000000000001, since the division is of whole numbers and rounds once.
    const double size = std::abs(value);
    const int figures = size >= 1e5 || size < 1e-3 ? 3 : 4;
    const int shift = figures - 1 - int(std::floor(std::log10(size)));
    const double scale = std::pow(10.0, std::abs(shift));
    const double rounded =
        shift >= 0 ? std::round(value * scale) / scale : std::round(value / scale) * scale;
    std::string out = fmt("{}", rounded);
    // 1e+06 as 1e6, 2.5e-05 as 2.5e-5.
    if (const usize e = out.find('e'); e != std::string::npos) {
        usize digits = e + 1;
        const bool negative = out[digits] == '-';
        if (out[digits] == '+' || out[digits] == '-') {
            ++digits;
        }
        while (digits + 1 < out.size() && out[digits] == '0') {
            ++digits;
        }
        out = out.substr(0, e + 1) + (negative ? "-" : "") + out.substr(digits);
    }
    return out;
}

// `color` at `opacity` more.
u32 withOpacity(u32 color, float opacity) {
    const float alpha = float(color >> 24) * std::clamp(opacity, 0.0f, 1.0f);
    return (color & 0x00FFFFFFu) | (u32(std::lround(alpha)) << 24);
}

// A dash list as the shaders read it: its on stretches, start to end, over its period.
// Two numbers from -1 to 1 as snorm16 each, the first in the low half.
u32 snorm2(double a, double b) {
    const auto snorm = [](double v) {
        return u32(u16(i16(std::lround(std::clamp(v, -1.0, 1.0) * 32767.0))));
    };
    return snorm(a) | snorm(b) << 16;
}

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
    u32 points = 0, texts = 0, triangles = 0, legends = 0;
    std::unordered_set<std::string> ids; // the items'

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
                bool read = item(r, common, drawn, why);
                if (read && !drawn.id.empty() && !ids.insert(drawn.id).second) {
                    read = false;
                    why = fmt("its id, {}, is another item's", drawn.id);
                }
                if (read) {
                    points += u32(drawn.points.size());
                    texts += drawn.kind == DrawItem::Kind::Text ? 1 : 0;
                    legends += drawn.kind == DrawItem::Kind::Legend ? 1 : 0;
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
                if (legends > limits.legends) {
                    error = fmt("The drawing has more than {} legends.", limits.legends);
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
        u32 points = 0, texts = 0, triangles = 0, legends = 0;
        for (const DrawItem& item : drawing.items) {
            points += u32(item.points.size());
            texts += item.kind == DrawItem::Kind::Text ? 1 : 0;
            triangles += u32(item.triangles.size() / 3);
            legends += item.kind == DrawItem::Kind::Legend ? 1 : 0;
        }
        left.items -= std::min(left.items, u32(drawing.items.size()));
        left.points -= std::min(left.points, points);
        left.texts -= std::min(left.texts, texts);
        left.triangles -= std::min(left.triangles, triangles);
        left.legends -= std::min(left.legends, legends);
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
    const auto same = [&](const Entry& s) {
        return s.owner == owner && s.drawing.id == drawing.id;
    };
    const auto it = std::find_if(shown_.begin(), shown_.end(), same);
    keep(drawing, it != shown_.end() ? &it->drawing : nullptr);
    // A mesh drawing its own edges finds them now, once; a kept mesh has them from before.
    for (DrawItem& item : drawing.items) {
        if (item.kind != DrawItem::Kind::Mesh || item.edges != DrawItem::Edges::Own) {
            item.meshEdges.reset();
        } else if (!item.meshEdges && !item.points.empty()) {
            item.meshEdges =
                std::make_shared<const MeshEdges>(findMeshEdges(item.points, item.triangles));
        }
    }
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
    // Text the labels can't draw all of: characters their atlas lacks, drawn as question marks.
    std::string lacking;
    for (u32 i = 0, listed = 0; i < drawing.items.size() && listed < kMaxGlyphsListed; ++i) {
        u32 count = 0;
        for (const u32 c : render::codePoints(drawing.items[i].text)) {
            count += render::labelCell(c) ? 0 : 1;
        }
        if (count > 0) {
            lacking += fmt("{}{{\"item\": {}, \"count\": {}}}", listed++ > 0 ? ", " : "", i, count);
        }
    }
    if (!lacking.empty()) {
        report += ", \"missingGlyphs\": [" + lacking + "]";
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
    if (it != shown_.end()) {
        it->drawing = std::move(drawing);
    } else {
        shown_.push_back({std::move(owner), std::move(drawing)});
    }
    return report;
}

void Drawings::keep(Drawing& drawing, Drawing* last) {
    std::unordered_map<std::string_view, DrawItem*> meshes; // the last version's, by id
    if (last != nullptr) {
        for (DrawItem& item : last->items) {
            if (item.kind == DrawItem::Kind::Mesh && !item.id.empty() && !item.kept) {
                meshes.emplace(item.id, &item);
            }
        }
    }
    const DrawingLimits limits;
    u64 points = 0, triangles = 0;
    for (const DrawItem& item : drawing.items) {
        points += item.points.size();
        triangles += item.triangles.size() / 3;
    }
    std::vector<std::pair<u32, std::string>> skipped;
    for (u32 i = 0; i < drawing.items.size(); ++i) {
        DrawItem& item = drawing.items[i];
        if (!item.kept) {
            continue;
        }
        item.kept = false;
        const auto found = meshes.find(item.id);
        std::string why;
        if (found == meshes.end()) {
            why =
                fmt("it has no positions, and the drawing's last version has no mesh {}", item.id);
        } else if (points + found->second->points.size() > limits.points ||
                   triangles + found->second->triangles.size() / 3 > limits.triangles) {
            why = "its last version's points and triangles are past the drawing's limits";
        } else if (item.field && item.field->values.size() != found->second->points.size()) {
            why = fmt("its field has {} values, and it has {} points: one a point",
                      item.field->values.size(), found->second->points.size());
        } else {
            // The last version goes as this one replaces it: its arrays move over.
            item.points = std::move(found->second->points);
            item.triangles = std::move(found->second->triangles);
            item.meshEdges = std::move(found->second->meshEdges);
            points += item.points.size();
            triangles += item.triangles.size() / 3;
            continue;
        }
        item = DrawItem{}; // drawn as nothing, in its place
        skipped.push_back({i, fmt("Item {}: {}.", i, why)});
    }
    if (skipped.empty()) {
        return;
    }
    // In order among those the reader skipped, by their items' places.
    std::vector<std::pair<u32, std::string>> all;
    for (std::string& said : drawing.skipped) {
        u32 index = 0;
        std::from_chars(said.data() + 5, said.data() + said.size(), index); // "Item N: ..."
        all.push_back({index, std::move(said)});
    }
    all.insert(all.end(), std::make_move_iterator(skipped.begin()),
               std::make_move_iterator(skipped.end()));
    std::stable_sort(all.begin(), all.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    drawing.skipped.clear();
    for (auto& [index, said] : all) {
        drawing.skipped.push_back(std::move(said));
    }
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
            // A dimension with a side has a record a placement, its dashes and its side, below.
            const bool sided = item.kind == DrawItem::Kind::Dimension && item.side;
            if (!look.dashes.empty() && !sided && marks.patterns.size() < kMarkPatternMask) {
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
                const bool ownEdges = item.edges == DrawItem::Edges::Own && item.meshEdges;
                marks.meshes.push_back(
                    {mark, tone, u32(frames.size()),
                     look.color ? std::optional<u32>(*look.color & 0x00FFFFFFu) : std::nullopt,
                     look.opacity * float(look.color.value_or(0xFF000000u) >> 24) / 255.0f, fieldOf,
                     (item.cap ? 0u : u32(kStateOpen)) |
                         (item.edges != DrawItem::Edges::Style ? u32(kStateNoEdges) : 0u) |
                         (!item.outline || ownEdges ? u32(kStateNoOutline) : 0u)});
                if (ownEdges) {
                    // Its creases and border, its own strokes at each placement; its outline,
                    // found again for each view, drawn as they are.
                    const DrawLook& edge = item.edgeLook;
                    const u32 edgeFlags =
                        u32(kMarkOwn) |
                        (edge.color ? 0u
                                    : u32(kMarkToneColor) | u32(edge.tone.value_or(Tone::Note)));
                    const u32 edgeColor =
                        withOpacity(edge.color.value_or(0xFF000000u), edge.opacity);
                    u32 edgeWord =
                        (u32(edge.hidden) << kMarkHiddenShift) |
                        (std::min(u32(std::lround(edge.lift * 4.0f)), 0xFFFu) << kMarkBiasShift);
                    if (!edge.dashes.empty() && marks.patterns.size() < kMarkPatternMask) {
                        marks.patterns.push_back(patternOf(edge.dashes));
                        edgeWord |= u32(marks.patterns.size()); // its place, plus one
                    }
                    const MeshEdges& found = *item.meshEdges;
                    StrokeWriter strokes(marks, mark, edgeFlags, {edge.width, edgeColor, edgeWord});
                    std::vector<Vec3> points;
                    for (const std::array<float, 12>& frame : frames) {
                        for (const EdgeLine& line : found.creases) {
                            points.clear();
                            for (const u32 p : line.points) {
                                const simd_float3 q = found.points[p];
                                points.push_back(placed(frame, simd_make_double3(q.x, q.y, q.z)));
                            }
                            strokes.line(points, line.closed);
                        }
                    }
                    if (item.outline) {
                        marks.outlines.push_back({mark, edgeFlags, edge.width, edgeColor, edgeWord,
                                                  item.meshEdges, frames});
                    }
                }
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
            case DrawItem::Kind::Legend: {
                // A bar of the map's colours, low to high, outlined, its ticks and their values
                // beside it, its title above: strokes and text on the view, in points from the
                // view's top left. The ink is the item's colour, or its tone's.
                const DrawField& key = *item.field;
                const float em = item.size > 0.0f ? item.size : kLabelPoints;
                const float width = item.bar[0], length = item.bar[1];
                const float x0 = float(item.points[0][0]);
                const float y0 =
                    float(item.points[0][1]) + (item.text.empty() ? 0.0f : kLegendTitle * em);
                // Where a value t of the way along the map falls on the bar's middle line.
                const auto along = [&](float t) {
                    return item.across
                               ? simd_make_double3(x0 + t * length, y0 + 0.5f * width, 0)
                               : simd_make_double3(x0 + 0.5f * width, y0 + (1.0f - t) * length, 0);
                };
                constexpr u32 kPieces = 128;
                const u32 smooth = u32(kMarkSmoothA) | u32(kMarkSmoothB);
                const u32 opaque = u32(kMarkOwn) | u32(kMarkView) | smooth;
                for (u32 k = 0; k < kPieces; ++k) {
                    const float t = (float(k) + 0.5f) / float(kPieces);
                    StrokeWriter piece(
                        marks, mark, opaque,
                        {width, withOpacity(render::colourAt(key.map, t), look.opacity), 0});
                    piece.stroke(along(float(k) / kPieces), along(float(k + 1) / kPieces), 0.0,
                                 kStrokeLine);
                }
                StrokeWriter ink(marks, mark, flags, {1.0f, color, 0});
                const Vec3 corners[4] = {
                    simd_make_double3(x0, y0, 0),
                    simd_make_double3(x0 + (item.across ? length : width), y0, 0),
                    simd_make_double3(x0 + (item.across ? length : width),
                                      y0 + (item.across ? width : length), 0),
                    simd_make_double3(x0, y0 + (item.across ? width : length), 0)};
                ink.line(corners, true);
                std::vector<double> ticks = item.ticks;
                for (u32 k = 0; k < item.tickCount; ++k) {
                    const double t = double(k) / double(item.tickCount - 1);
                    ticks.push_back(double(key.low) + t * double(key.high - key.low));
                }
                for (const double value : ticks) {
                    const float t = std::clamp(
                        float((value - double(key.low)) / double(key.high - key.low)), 0.0f, 1.0f);
                    const Vec3 middle = along(t);
                    // Out from the bar's side, four points, then the value past it.
                    const Vec3 out =
                        item.across ? simd_make_double3(0, 1, 0) : simd_make_double3(1, 0, 0);
                    const Vec3 edge = middle + out * (0.5 * width);
                    ink.stroke(edge, edge + out * 4.0, 0.0, kStrokeLine);
                    const Vec3 at = item.across ? edge + out * (6.0 + 0.6 * em) : edge + out * 7.0;
                    marks.labels.push_back({at, render::codePoints(tickText(value)), mark, tone,
                                            look.color, look.opacity, em, simd_make_float2(0, 0),
                                            u8(item.across ? 1 : 0), true});
                }
                if (!item.text.empty()) {
                    marks.labels.push_back({simd_make_double3(x0, item.points[0][1] + 0.5 * em, 0),
                                            render::codePoints(item.text), mark, tone, look.color,
                                            look.opacity, em, simd_make_float2(0, 0), u8(0), true});
                }
                break;
            }
            case DrawItem::Kind::Line: {
                StrokeWriter strokes(marks, mark, flags, {look.width, color, lookWord});
                std::vector<Vec3> points(item.points.size());
                // Standing off its points, each stroke square to itself on screen.
                const u32 stand = item.standOff != 0.0f ? standing(kStandLine, item.standOff) : 0u;
                for (const std::array<float, 12>& frame : frames) {
                    std::transform(item.points.begin(), item.points.end(), points.begin(),
                                   [&](const Point& p) { return place(frame, p); });
                    strokes.line(points, item.closed, stand);
                    // An arrow at an end, pointing out of the line, drawn as a dimension's is,
                    // from the nearest point that isn't the end.
                    const auto arrow = [&](auto first, auto last) {
                        const auto tail = std::find_if(std::next(first), last, [&](const Vec3& p) {
                            return !simd_all(p == *first);
                        });
                        if (tail != last) {
                            strokes.stroke(*first, *tail, 0.0, kStrokeArrow, stand);
                            strokes.stroke(*first, *tail, 0.0, kStrokeArrow, stand | kMarkSecond);
                        }
                    };
                    if (item.arrows == DrawItem::Arrows::Start ||
                        item.arrows == DrawItem::Arrows::Both) {
                        arrow(points.begin(), points.end());
                    }
                    if (item.arrows == DrawItem::Arrows::End ||
                        item.arrows == DrawItem::Arrows::Both) {
                        arrow(points.rbegin(), points.rend());
                    }
                }
                if (const std::optional<Aabb> box = strokes.bounds()) {
                    widen(*box);
                }
                break;
            }
            case DrawItem::Kind::Dimension: {
                // Its line between its points, an arrow at each end, standing off them on screen
                // by its offset, an extension line out from each; its value, its own text or its
                // length, set beside its line by the label service, with no pin.
                // Where its line is too short for its arrows inside, they go outside it. Given a
                // side, each placement's goes to the shaders in a dash pattern's record, its
                // look's dashes too, its strokes naming it.
                const u32 stand = standing(kStandLine, item.standOff) | u32(kMarkDimension);
                const Vec3 p0 = simd_make_double3(item.points[0][0], item.points[0][1],
                                                  item.points[0][2]),
                           p1 = simd_make_double3(item.points[1][0], item.points[1][1],
                                                  item.points[1][2]);
                const std::vector<u32> value = render::codePoints(
                    item.text.empty() ? tickText(simd_distance(p0, p1)) : item.text);
                for (const std::array<float, 12>& frame : frames) {
                    const Vec3 from = placed(frame, p0), to = placed(frame, p1);
                    Vec3 side{};
                    u32 placedLook = lookWord;
                    if (item.side && marks.patterns.size() < kMarkPatternMask) {
                        const Point& s = *item.side;
                        side = simd_normalize(placed(frame, simd_make_double3(s[0], s[1], s[2])) -
                                              placed(frame, simd_make_double3(0, 0, 0)));
                        MarkPattern record =
                            look.dashes.empty() ? MarkPattern{} : patternOf(look.dashes);
                        record.flags = u32(kStrokeNone) << kMarkStrokeShift;
                        record.sideXY = snorm2(side.x, side.y);
                        record.sideZ = snorm2(side.z, 1.0);
                        marks.patterns.push_back(record);
                        placedLook =
                            (lookWord & ~u32(kMarkPatternMask)) | u32(marks.patterns.size());
                    }
                    StrokeWriter strokes(marks, mark, flags, {look.width, color, placedLook});
                    strokes.stroke(from, to, 0.0, kStrokeLine, stand);
                    for (const auto& [head, tail] : {std::pair{from, to}, std::pair{to, from}}) {
                        strokes.stroke(head, tail, 0.0, kStrokeArrow, stand);
                        strokes.stroke(head, tail, 0.0, kStrokeArrow, stand | kMarkSecond);
                    }
                    if (item.standOff != 0.0f) {
                        strokes.stroke(from, to, 0.0, kStrokeLine,
                                       standing(kStandFromA, item.standOff));
                        strokes.stroke(from, to, 0.0, kStrokeLine,
                                       standing(kStandFromB, item.standOff));
                    }
                    marks.texts.push_back({from, to, value, mark, tone, look.color, look.opacity,
                                           item.size, item.standOff, true, side});
                    if (const std::optional<Aabb> box = strokes.bounds()) {
                        widen(*box);
                    }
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
