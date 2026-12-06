#include "annotate/layer.h"

#include "base/fmt.h"
#include "base/json.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace geo::annotate {
namespace {

using Kind = json::Reader::Kind;

constexpr std::string_view kSchema = "geometryview.annotations/1";
constexpr u32 kMaxPath = 256;
constexpr u32 kMaxFaces = 4096;
constexpr u32 kMaxPerItem = 4096; // emphasis, and shapes
constexpr u32 kMaxPlanes = 6;
// The farthest a coordinate or a radius may be, in millimetres: a thousand kilometres. Further,
// a point is a mistake, and as a float on the GPU, past about 3e38, it is no point at all.
constexpr double kMaxCoordinate = 1e9;
// The longest text a field may hold, in bytes: a body of 4,096 characters of four bytes each.
constexpr usize kMaxStringBytes = 4 * 4096;

// Characters, as the schema counts them: code points, so a byte that continues one is not counted.
usize characters(std::string_view text) {
    return usize(
        std::count_if(text.begin(), text.end(), [](char c) { return (u8(c) & 0xC0) != 0x80; }));
}

bool validId(std::string_view id) {
    const auto plain = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    return !id.empty() && id.size() <= 64 && plain(id[0]) &&
           std::all_of(id.begin(), id.end(), [&](char c) {
               return plain(c) || c == '.' || c == '_' || c == ':' || c == '-';
           });
}

// "#123" as 123: a # and at most ten digits, not starting with 0, that fit in 32 bits.
std::optional<u32> sourceId(std::string_view text) {
    if (text.size() < 2 || text.size() > 11 || text[0] != '#' || text[1] == '0') {
        return std::nullopt;
    }
    u64 value = 0;
    for (const char c : text.substr(1)) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        value = value * 10 + u64(c - '0');
    }
    return value <= 0xFFFFFFFFu ? std::optional<u32>(u32(value)) : std::nullopt;
}

std::optional<Tone> toneNamed(std::string_view name) {
    for (u32 t = 0; t < kToneCount; ++t) {
        if (name == toneName(Tone(t))) {
            return Tone(t);
        }
    }
    return std::nullopt;
}

// Each reader below reads one value whatever it is, so the document stays in step, and returns
// whether it was what was asked for.

bool text(json::Reader& r, std::string& out) {
    if (r.peek() == Kind::String) {
        return r.string(out);
    }
    r.skip();
    return false;
}

// What is wrong with a text field, so a number given for text is told so, not called too long.
enum class TextFault { None, NotString, Length };

TextFault sizedText(json::Reader& r, std::string& out, usize least, usize most) {
    if (!text(r, out)) {
        return TextFault::NotString;
    }
    const usize count = characters(out);
    return count >= least && count <= most ? TextFault::None : TextFault::Length;
}

// The reason for `fault` in a text field called `field`; `length` says what its length should be.
std::string textProblem(TextFault fault, std::string_view field, std::string_view length) {
    return fault == TextFault::NotString ? fmt("its {} is not a string", field)
                                         : fmt("its {} is {}", field, length);
}

bool finite(json::Reader& r, double& out) {
    if (r.peek() == Kind::Number) {
        return r.number(out) && std::isfinite(out);
    }
    r.skip();
    return false;
}

bool point(json::Reader& r, Point& out) {
    if (r.peek() != Kind::Array) {
        r.skip();
        return false;
    }
    r.beginArray();
    u32 count = 0;
    bool ok = true;
    while (r.nextItem()) {
        double value = 0.0;
        const bool read = finite(r, value) && std::abs(value) <= kMaxCoordinate;
        if (read && count < 3) {
            out[count] = value;
        } else {
            ok = false;
        }
        ++count;
    }
    return ok && count == 3;
}

bool nonZero(const Point& p) {
    return p[0] != 0.0 || p[1] != 0.0 || p[2] != 0.0;
}

bool box(json::Reader& r, Box& out) {
    if (r.peek() != Kind::Object) {
        r.skip();
        return false;
    }
    r.beginObject();
    bool hasMin = false, hasMax = false, ok = true;
    std::string name;
    while (r.nextMember(name)) {
        if (name == "min") {
            ok &= hasMin = point(r, out.min);
        } else if (name == "max") {
            ok &= hasMax = point(r, out.max);
        } else {
            r.skip();
        }
    }
    return ok && hasMin && hasMax && out.min[0] <= out.max[0] && out.min[1] <= out.max[1] &&
           out.min[2] <= out.max[2];
}

bool plane(json::Reader& r, Plane& out) {
    if (r.peek() != Kind::Object) {
        r.skip();
        return false;
    }
    r.beginObject();
    bool hasPoint = false, hasNormal = false, ok = true;
    std::string name;
    while (r.nextMember(name)) {
        if (name == "point") {
            ok &= hasPoint = point(r, out.point);
        } else if (name == "normal") {
            ok &= hasNormal = point(r, out.normal);
        } else {
            r.skip();
        }
    }
    return ok && hasPoint && hasNormal && nonZero(out.normal);
}

bool sourceIds(json::Reader& r, std::vector<u32>& out, u32 most) {
    if (r.peek() != Kind::Array) {
        r.skip();
        return false;
    }
    r.beginArray();
    bool ok = true;
    std::string id;
    while (r.nextItem()) {
        const bool read = text(r, id);
        const std::optional<u32> value = read ? sourceId(id) : std::nullopt;
        if (value && out.size() < most) {
            out.push_back(*value);
        } else {
            ok = false;
        }
    }
    return ok && !out.empty();
}

bool nameText(const std::string& name) {
    const usize count = characters(name);
    return count >= 1 && count <= 1024;
}

bool nameSteps(json::Reader& r, std::vector<NameStep>& out) {
    if (r.peek() != Kind::Array) {
        r.skip();
        return false;
    }
    r.beginArray();
    bool ok = true;
    while (r.nextItem()) {
        NameStep step;
        if (r.peek() == Kind::String) {
            ok &= r.string(step.name) && nameText(step.name);
        } else if (r.peek() == Kind::Array) {
            // [name, instance]
            r.beginArray();
            u32 count = 0;
            while (r.nextItem()) {
                double instance = -1.0;
                if (count == 0) {
                    ok &= text(r, step.name) && nameText(step.name);
                } else if (count == 1 && finite(r, instance) && instance >= 0.0 &&
                           instance == std::floor(instance) && instance < 4294967295.0) {
                    step.instance = u32(instance);
                } else {
                    if (count > 1) {
                        r.skip();
                    }
                    ok = false;
                }
                ++count;
            }
            ok &= count == 2;
        } else {
            r.skip();
            ok = false;
        }
        if (out.size() < kMaxPath) {
            out.push_back(std::move(step));
        } else {
            ok = false;
        }
    }
    return ok && !out.empty();
}

// A target, or why it is skipped.
bool target(json::Reader& r, Target& out, std::string& why) {
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "its target is not an object";
        return false;
    }
    r.beginObject();
    u32 forms = 0;
    bool ok = true;
    std::string unknown, name;
    while (r.nextMember(name)) {
        if (name == "occurrence") {
            ++forms;
            out.form = Target::Form::Occurrence;
            if (!sourceIds(r, out.path, kMaxPath)) {
                ok = false;
                why = "its occurrence is not 1 to 256 ids like \"#12\"";
            }
        } else if (name == "names") {
            ++forms;
            out.form = Target::Form::Names;
            if (!nameSteps(r, out.names)) {
                ok = false;
                why = "its names are not 1 to 256 names, or [name, number]";
            }
        } else if (name == "part") {
            ++forms;
            out.form = Target::Form::Part;
            std::string id;
            const bool read = text(r, id);
            const std::optional<u32> value = read ? sourceId(id) : std::nullopt;
            if (value) {
                out.part = *value;
            } else {
                ok = false;
                why = "its part is not an id like \"#55\"";
            }
        } else if (name == "faces") {
            if (!sourceIds(r, out.faces, kMaxFaces)) {
                ok = false;
                why = "its faces are not 1 to 4,096 ids like \"#8812\"";
            }
        } else {
            unknown = unknown.empty() ? name : unknown;
            r.skip();
        }
    }
    if (forms != 1) {
        why = forms > 1 ? "its target names more than one of occurrence, names and part"
              : unknown.empty()
                  ? "its target names none of occurrence, names and part"
                  : fmt("its target's form, {}, is not one this viewer knows", unknown);
        return false;
    }
    return ok;
}

bool tone(json::Reader& r, Tone& out) {
    std::string name;
    const bool read = text(r, name);
    const std::optional<Tone> found = read ? toneNamed(name) : std::nullopt;
    if (found) {
        out = *found;
    }
    return found.has_value();
}

bool emphasis(json::Reader& r, Emphasis& out, std::string& why) {
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "it is not an object";
        return false;
    }
    r.beginObject();
    bool hasTarget = false, hasTone = false, ok = true;
    std::string name;
    while (r.nextMember(name)) {
        if (name == "target") {
            hasTarget = true;
            ok &= target(r, out.target, why);
        } else if (name == "tone") {
            hasTone = tone(r, out.tone);
            if (!hasTone) {
                why = "its tone is not one of critical, caution, accent, note, partner, reference";
                ok = false;
            }
        } else {
            r.skip();
        }
    }
    if (ok && (!hasTarget || !hasTone)) {
        why = !hasTarget ? "it has no target" : "it has no tone";
        ok = false;
    }
    return ok;
}

// A detail view, {at, size, letter?}: false, with why, if it breaks the rules.
bool detail(json::Reader& r, DetailView& out, std::string& why) {
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "is not {at, size}";
        return false;
    }
    r.beginObject();
    bool at = false, size = false, ok = true;
    std::string name;
    while (r.nextMember(name)) {
        if (name == "at") {
            at = point(r, out.at);
            if (!at) {
                ok = false;
                why = "at is not a point";
            }
        } else if (name == "size") {
            size = finite(r, out.size) && out.size > 0.0 && out.size <= kMaxCoordinate;
            if (!size) {
                ok = false;
                why = "size is not a number above 0 and at most 1e9";
            }
        } else if (name == "letter") {
            const TextFault fault = sizedText(r, out.letter, 1, 3);
            const bool plain = std::ranges::all_of(out.letter, [](char c) {
                return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
            });
            if (fault != TextFault::None || !plain) {
                ok = false;
                why = fault == TextFault::NotString ? "letter is not a string"
                                                    : "letter is not 1 to 3 letters or digits";
            }
        } else {
            r.skip();
        }
    }
    if (ok && (!at || !size)) {
        ok = false;
        why = !at ? "has no at" : "has no size";
    }
    return ok;
}

// Reads a member of a view, `name`, if it is one: frame, from, section or detail. Whether it was;
// with a reason in `why`, and `ok` false, if it breaks the rules. `whose` names it in the reason:
// "its view's " for an item's view, "its " for a place.
bool viewMember(json::Reader& r, std::string_view name, ItemView& out, bool& ok, std::string& why,
                std::string_view whose) {
    if (name == "detail") {
        DetailView read;
        std::string reason;
        if (detail(r, read, reason)) {
            out.detail = std::move(read);
        } else {
            ok = false;
            why = fmt("{}detail {}", whose, reason);
        }
    } else if (name == "frame") {
        Box frame;
        if (box(r, frame)) {
            out.frame = frame;
        } else {
            ok = false;
            why = fmt("{}frame is not {{min, max}} with min no greater than max", whose);
        }
    } else if (name == "from") {
        Point from{};
        if (point(r, from) && nonZero(from)) {
            out.from = from;
        } else {
            ok = false;
            why = fmt("{}from is not a direction", whose);
        }
    } else if (name == "section") {
        if (r.peek() != Kind::Array) {
            r.skip();
            ok = false;
            why = fmt("{}section is not a list of planes", whose);
            return true;
        }
        r.beginArray();
        while (r.nextItem()) {
            Plane cut;
            if (plane(r, cut) && out.section.size() < kMaxPlanes) {
                out.section.push_back(cut);
            } else {
                ok = false;
                why = fmt("{}section is not up to six planes {{point, normal}}", whose);
            }
        }
    } else {
        return false;
    }
    return true;
}

bool view(json::Reader& r, ItemView& out, std::string& why) {
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "its view is not an object";
        return false;
    }
    r.beginObject();
    bool ok = true;
    std::string name;
    while (r.nextMember(name)) {
        if (!viewMember(r, name, out, ok, why, "its view's ")) {
            r.skip();
        }
    }
    return ok;
}

// Reads a place: its title, its view's members, and its emphasis, which go to `placed` with the
// place's number. At most `room` emphasis, the item's allowance left.
bool place(json::Reader& r, Place& out, u32 number, std::vector<Emphasis>& placed, u32 room,
           std::vector<std::string>& dropped, std::string& why) {
    // `number` is its place among the places kept, from 1; `out.index`, in the document.
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "it is not an object";
        return false;
    }
    r.beginObject();
    bool ok = true;
    std::string name;
    const usize first = placed.size();
    while (r.nextMember(name)) {
        if (name == "title") {
            const TextFault fault = sizedText(r, out.title, 1, 120);
            if (fault != TextFault::None) {
                ok = false;
                why = textProblem(fault, "title", "not 1 to 120 characters");
            }
        } else if (name == "emphasis") {
            if (r.peek() != Kind::Array) {
                r.skip();
                ok = false;
                why = "its emphasis is not a list";
                continue;
            }
            r.beginArray();
            u32 count = 0;
            while (r.nextItem()) {
                Emphasis read;
                read.index = count++;
                read.place = number;
                std::string reason;
                if (placed.size() - first >= room) {
                    r.skip();
                    ok = false;
                    why = "its item has more than 4,096 emphasis, its places' included";
                } else if (emphasis(r, read, reason)) {
                    placed.push_back(std::move(read));
                } else {
                    dropped.push_back(
                        fmt("places[{}].emphasis[{}]: {}", out.index, count - 1, reason));
                }
            }
            out.ownEmphasis = placed.size() > first;
        } else if (viewMember(r, name, out.view, ok, why, "its ")) {
            out.ownSection = out.ownSection || name == "section";
        } else {
            r.skip();
        }
    }
    if (ok && !out.view.frame && !out.ownEmphasis) {
        ok = false;
        why = "it has neither a frame nor emphasis";
    }
    if (!ok) {
        placed.resize(first);
    }
    return ok;
}

struct Counts {
    u32 labels = 0;
    u64 shapeVertices = 0;
};

// The names a `show` gives its members, as Overview and Aside count.
constexpr std::array<std::string_view, 3> kOverviews = {"everything", "label", "pin"};
constexpr std::array<std::string_view, 3> kAsides = {"faded", "pin", "nothing"};

// Reads a `show`: {overview, aside}, either or both, into `out`, and which it gave into `given`
// (bit 0 overview, bit 1 aside). A member not of the names above is left as it was, and said in
// `dropped`, so a later version's look shows as the default does here.
void show(json::Reader& r, Show& out, u8& given, std::vector<std::string>& dropped) {
    if (r.peek() != Kind::Object) {
        r.skip();
        dropped.push_back("show: it is not {overview, aside}");
        return;
    }
    r.beginObject();
    std::string name, value;
    while (r.nextMember(name)) {
        const bool overview = name == "overview";
        if (!overview && name != "aside") {
            r.skip();
            continue;
        }
        const std::span<const std::string_view> names =
            overview ? std::span<const std::string_view>(kOverviews) : kAsides;
        const auto at = text(r, value) ? std::find(names.begin(), names.end(), value) : names.end();
        if (at == names.end()) {
            dropped.push_back(
                fmt("show: its {} is not {}, {} or {}", name, names[0], names[1], names[2]));
            continue;
        }
        const u8 index = u8(at - names.begin());
        if (overview) {
            out.overview = Overview(index);
            given |= 1;
        } else {
            out.aside = Aside(index);
            given |= 2;
        }
    }
}

std::optional<Role> roleNamed(std::string_view name) {
    for (u32 k = 0; k < kRoleCount; ++k) {
        if (name == roleName(Role(k))) {
            return Role(k);
        }
    }
    return std::nullopt;
}

std::optional<Shape::Kind> kindNamed(std::string_view name) {
    static constexpr std::array<std::string_view, 7> kKinds = {
        "point", "polyline", "circle", "axis", "box", "mesh", "dimension"};
    for (u32 k = 0; k < kKinds.size(); ++k) {
        if (name == kKinds[k]) {
            return Shape::Kind(k);
        }
    }
    return std::nullopt;
}

// A list of numbers, at most `most` of them; integers only if asked.
bool numbers(json::Reader& r, std::vector<double>& out, usize most, bool integers) {
    if (r.peek() != Kind::Array) {
        r.skip();
        return false;
    }
    r.beginArray();
    bool ok = true;
    while (r.nextItem()) {
        double value = 0.0;
        const bool read =
            finite(r, value) &&
            (integers ? value >= 0.0 && value == std::floor(value) && value < 4294967296.0
                      : std::abs(value) <= kMaxCoordinate);
        if (read && out.size() < most) {
            out.push_back(value);
        } else {
            ok = false;
        }
    }
    return ok;
}

constexpr u32 kMaxPolylinePoints = 100'000;
constexpr u32 kMaxDimensionText = 64;

// A shape, or why it is skipped. Fields of other kinds are ignored, as unknown fields are.
bool shape(json::Reader& r, Shape& out, std::string& why) {
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "it is not an object";
        return false;
    }
    r.beginObject();
    // The fields every kind may have, read in any order before the kind is known.
    std::optional<Point> at, center, normal, from, to, min, max;
    std::vector<Point> points;
    std::vector<double> positions, triangles;
    std::optional<double> radius;
    std::string kindName;
    bool hasKind = false, ok = true;
    std::string name;
    const auto fail = [&](std::string_view reason) {
        if (ok) {
            why = reason;
        }
        ok = false;
    };
    const auto readPoint = [&](std::optional<Point>& into, std::string_view field) {
        Point p{};
        if (point(r, p)) {
            into = p;
        } else {
            fail(fmt("its {} is not a point", field));
        }
    };
    while (r.nextMember(name)) {
        if (name == "kind") {
            hasKind = text(r, kindName);
        } else if (name == "role") {
            std::string role;
            const bool read = text(r, role);
            const std::optional<Role> found = read ? roleNamed(role) : std::nullopt;
            if (found) {
                out.role = *found;
            } else {
                fail("its role is not one of feature, limit, measure, result");
            }
        } else if (name == "tone") {
            Tone value = Tone::Note;
            if (tone(r, value)) {
                out.tone = value;
            } else {
                fail("its tone is not one of critical, caution, accent, note, partner, reference");
            }
        } else if (name == "in") {
            Target frame;
            std::string reason;
            if (!target(r, frame, reason)) {
                fail(fmt("its in is not a target: {}", reason));
            } else if (!frame.faces.empty()) {
                fail("its in names faces, where a frame is a part's or a body's");
            } else {
                out.in = std::move(frame);
            }
        } else if (name == "at") {
            readPoint(at, name);
        } else if (name == "center") {
            readPoint(center, name);
        } else if (name == "normal") {
            readPoint(normal, name);
        } else if (name == "from") {
            readPoint(from, name);
        } else if (name == "to") {
            readPoint(to, name);
        } else if (name == "min") {
            readPoint(min, name);
        } else if (name == "max") {
            readPoint(max, name);
        } else if (name == "radius") {
            double value = 0.0;
            if (finite(r, value) && value > 0.0 && value <= kMaxCoordinate) {
                radius = value;
            } else {
                fail("its radius is not a number above 0 and at most 1e9");
            }
        } else if (name == "closed") {
            if (r.peek() == Kind::Bool) {
                r.boolean(out.closed);
            } else {
                r.skip();
                fail("its closed is not true or false");
            }
        } else if (name == "text") {
            if (const TextFault fault = sizedText(r, out.text, 0, kMaxDimensionText);
                fault != TextFault::None) {
                fail(textProblem(fault, "text", "longer than 64 characters"));
            }
        } else if (name == "points") {
            if (r.peek() != Kind::Array) {
                r.skip();
                fail("its points are not a list of points");
                continue;
            }
            r.beginArray();
            bool read = true;
            while (r.nextItem()) {
                Point p{};
                if (point(r, p) && points.size() < kMaxPolylinePoints) {
                    points.push_back(p);
                } else {
                    read = false;
                }
            }
            if (!read) {
                fail("its points are not 2 to 100,000 points");
            }
        } else if (name == "positions") {
            if (!numbers(r, positions, 3'000'000, false)) {
                fail("its positions are not up to 3,000,000 numbers");
            }
        } else if (name == "triangles") {
            if (!numbers(r, triangles, 6'000'000, true)) {
                fail("its triangles are not up to 6,000,000 indices");
            }
        } else {
            r.skip();
        }
    }
    if (!ok) {
        return false;
    }
    const std::optional<Shape::Kind> kind = hasKind ? kindNamed(kindName) : std::nullopt;
    if (!kind) {
        why = hasKind ? fmt("its kind, {}, is not one this viewer knows", kindName)
                      : "it has no kind";
        return false;
    }
    out.kind = *kind;
    const auto need =
        [&](std::initializer_list<std::pair<const std::optional<Point>*, const char*>> fields) {
            for (const auto& [field, label] : fields) {
                if (!field->has_value()) {
                    why = fmt("it has no {}", label);
                    return false;
                }
                out.points.push_back(**field);
            }
            return true;
        };
    switch (out.kind) {
    case Shape::Kind::Point:
        return need({{&at, "at"}});
    case Shape::Kind::Polyline:
        if (points.size() < 2) {
            why = "its points are not 2 to 100,000 points";
            return false;
        }
        out.points = std::move(points);
        return true;
    case Shape::Kind::Circle:
        if (!need({{&center, "center"}, {&normal, "normal"}})) {
            return false;
        }
        if (!nonZero(*normal)) {
            why = "its normal is zero";
            return false;
        }
        if (!radius) {
            why = "it has no radius";
            return false;
        }
        out.radius = *radius;
        return true;
    case Shape::Kind::Axis:
    case Shape::Kind::Dimension:
        if (!need({{&from, "from"}, {&to, "to"}})) {
            return false;
        }
        if (*from == *to) {
            why = "its from and to are the same point";
            return false;
        }
        return true;
    case Shape::Kind::Box:
        if (!need({{&min, "min"}, {&max, "max"}})) {
            return false;
        }
        if ((*min)[0] > (*max)[0] || (*min)[1] > (*max)[1] || (*min)[2] > (*max)[2]) {
            why = "its min is greater than its max";
            return false;
        }
        return true;
    case Shape::Kind::Mesh: {
        if (positions.size() < 9 || positions.size() % 3 != 0) {
            why = "its positions are not three or more points, three numbers each";
            return false;
        }
        if (triangles.size() < 3 || triangles.size() % 3 != 0) {
            why = "its triangles are not one or more, three indices each";
            return false;
        }
        const usize count = positions.size() / 3;
        out.points.resize(count);
        for (usize k = 0; k < count; ++k) {
            out.points[k] = {positions[3 * k], positions[3 * k + 1], positions[3 * k + 2]};
        }
        out.triangles.reserve(triangles.size());
        for (const double index : triangles) {
            if (index >= double(count)) {
                why = "a triangle's index is not less than the number of points";
                return false;
            }
            out.triangles.push_back(u32(index));
        }
        return true;
    }
    }
    return false;
}

// A fact: {key, value}, its key 1 to 60 characters, its value a string of 120 at most or a number.
bool fact(json::Reader& r, Fact& out, std::string& why) {
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "it is not an object";
        return false;
    }
    r.beginObject();
    bool hasKey = false, hasValue = false;
    std::string name;
    while (r.nextMember(name)) {
        if (name == "key") {
            hasKey = true;
            const TextFault fault = sizedText(r, out.key, 1, 60);
            if (fault != TextFault::None && why.empty()) {
                why = textProblem(fault, "key", "not 1 to 60 characters");
            }
        } else if (name == "value") {
            hasValue = true;
            if (r.peek() == Kind::Number) {
                double value = 0.0;
                if (finite(r, value)) {
                    // Whole numbers whole, as JSON writes them; others in their shortest form.
                    out.value = value == std::trunc(value) && std::abs(value) < 1e21
                                    ? fmt("{:.0f}", value)
                                    : fmt("{}", value);
                } else if (why.empty()) {
                    why = "its value is not a finite number";
                }
            } else if (const TextFault fault = sizedText(r, out.value, 0, 120);
                       fault != TextFault::None && why.empty()) {
                why = fault == TextFault::NotString ? "its value is not a string or a number"
                                                    : "its value is longer than 120 characters";
            }
        } else {
            r.skip();
        }
    }
    if (why.empty() && (!hasKey || !hasValue)) {
        why = !hasKey ? "it has no key" : "it has no value";
    }
    return why.empty();
}

// Reads item `index`, adding it to the layer, or listing why it is skipped.
void item(json::Reader& r, u32 index, Layer& layer, Counts& counts) {
    if (r.peek() != Kind::Object) {
        r.skip();
        layer.skipped.push_back(fmt("items[{}]: it is not an object.", index));
        return;
    }
    r.beginObject();
    Item out;
    std::string problem, name;
    std::vector<std::string> dropped; // emphasis skipped, each with its reason
    std::vector<Emphasis> placed;     // the places' emphasis, after the item's own
    bool hasId = false, hasTitle = false;
    const auto check = [&](bool ok, std::string_view why) {
        if (!ok && problem.empty()) {
            problem = why;
        }
    };
    while (r.nextMember(name)) {
        if (name == "id") {
            hasId = true;
            check(text(r, out.id) && validId(out.id),
                  "its id is not 1 to 64 letters, digits and . _ : -");
        } else if (name == "title") {
            hasTitle = true;
            const TextFault fault = sizedText(r, out.title, 1, 120);
            check(fault == TextFault::None, textProblem(fault, "title", "not 1 to 120 characters"));
        } else if (name == "label") {
            const TextFault fault = sizedText(r, out.label, 0, 256);
            check(fault == TextFault::None,
                  textProblem(fault, "label", "longer than 256 characters"));
        } else if (name == "body") {
            const TextFault fault = sizedText(r, out.body, 0, 4096);
            check(fault == TextFault::None,
                  textProblem(fault, "body", "longer than 4,096 characters"));
        } else if (name == "tone") {
            Tone value = Tone::Note;
            const bool ok = tone(r, value);
            check(ok, "its tone is not one of critical, caution, accent, note, partner, reference");
            if (ok) {
                out.tone = value;
            }
        } else if (name == "anchor") {
            Point anchor{};
            const bool ok = point(r, anchor);
            check(ok, "its anchor is not a point");
            if (ok) {
                out.anchor = anchor;
            }
        } else if (name == "emphasis" || name == "shapes") {
            if (r.peek() != Kind::Array) {
                r.skip();
                check(false, fmt("its {} is not a list", name));
                continue;
            }
            r.beginArray();
            u32 count = 0;
            while (r.nextItem()) {
                if (++count > kMaxPerItem) {
                    r.skip();
                    check(false, fmt("it has more than 4,096 {}", name));
                } else if (name == "shapes") {
                    Shape read;
                    read.index = count - 1;
                    std::string why;
                    if (shape(r, read, why)) {
                        counts.shapeVertices += read.points.size();
                        out.shapes.push_back(std::move(read));
                    } else {
                        dropped.push_back(fmt("shapes[{}]: {}", count - 1, why));
                    }
                } else {
                    Emphasis read;
                    read.index = count - 1;
                    std::string why;
                    if (emphasis(r, read, why)) {
                        out.emphasis.push_back(std::move(read));
                    } else {
                        dropped.push_back(fmt("emphasis[{}]: {}", count - 1, why));
                    }
                }
            }
        } else if (name == "places") {
            if (r.peek() != Kind::Array) {
                r.skip();
                check(false, "its places are not a list");
                continue;
            }
            r.beginArray();
            u32 count = 0;
            while (r.nextItem()) {
                if (++count > kMaxPlaces) {
                    r.skip();
                    check(false, "it has more than 256 places");
                    continue;
                }
                Place read;
                read.index = count - 1;
                std::string why;
                if (place(r, read, u32(out.places.size()) + 1, placed,
                          u32(kMaxPerItem - std::min<usize>(placed.size(), kMaxPerItem)), dropped,
                          why)) {
                    out.places.push_back(std::move(read));
                } else {
                    dropped.push_back(fmt("places[{}]: {}", count - 1, why));
                }
            }
        } else if (name == "view") {
            std::string why;
            check(view(r, out.view, why), why);
        } else if (name == "show") {
            show(r, out.show, out.showGiven, dropped);
        } else if (name == "group") {
            const TextFault fault = sizedText(r, out.group, 0, 60);
            check(fault == TextFault::None,
                  textProblem(fault, "group", "longer than 60 characters"));
        } else if (name == "facts") {
            if (r.peek() != Kind::Array) {
                r.skip();
                check(false, "its facts are not a list");
                continue;
            }
            r.beginArray();
            u32 count = 0;
            while (r.nextItem()) {
                if (++count > kMaxFacts) {
                    r.skip();
                    check(false, "it has more than 32 facts");
                    continue;
                }
                Fact read;
                std::string why;
                if (fact(r, read, why)) {
                    out.facts.push_back(std::move(read));
                } else {
                    dropped.push_back(fmt("facts[{}]: {}", count - 1, why));
                }
            }
        } else if (name == "reveal") {
            const bool ok = r.peek() == Kind::Bool;
            if (ok) {
                r.boolean(out.reveal);
            } else {
                r.skip();
            }
            check(ok, "its reveal is not true or false");
        } else {
            r.skip();
        }
    }
    check(hasId, "it has no id");
    check(hasTitle, "it has no title");
    check(out.emphasis.size() + placed.size() <= kMaxPerItem,
          "it has more than 4,096 emphasis, its places' included");
    out.emphasis.insert(out.emphasis.end(), std::make_move_iterator(placed.begin()),
                        std::make_move_iterator(placed.end()));
    const std::string who =
        hasId && validId(out.id) ? fmt("Item {}", out.id) : fmt("items[{}]", index);
    if (!problem.empty()) {
        layer.skipped.push_back(fmt("{}: {}.", who, problem));
        return;
    }
    for (const std::string& why : dropped) {
        layer.skipped.push_back(fmt("{}, {}.", who, why));
    }
    counts.labels += out.label.empty() ? 0 : 1;
    layer.items.push_back(std::move(out));
}

bool model(json::Reader& r, ModelRef& out) {
    if (r.peek() != Kind::Object) {
        r.skip();
        return false;
    }
    r.beginObject();
    bool ok = true, hasName = false;
    std::string name;
    while (r.nextMember(name)) {
        if (name == "name") {
            hasName = true;
            ok &= text(r, out.name) && characters(out.name) >= 1 && characters(out.name) <= 1024;
        } else if (name == "bytes") {
            double bytes = -1.0;
            const bool read = finite(r, bytes) && bytes >= 0.0 && bytes == std::floor(bytes) &&
                              bytes < 9007199254740992.0;
            ok &= read;
            if (read) {
                out.bytes = u64(bytes);
            }
        } else if (name == "hash") {
            std::string hex;
            const bool read = text(r, hex) && hex.size() == 32;
            std::array<u8, 16> hash{};
            bool digits = read;
            for (usize i = 0; digits && i < 32; ++i) {
                const char c = hex[i];
                const int nibble = c >= '0' && c <= '9'   ? c - '0'
                                   : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                                          : -1;
                digits = nibble >= 0;
                hash[i / 2] = u8(hash[i / 2] | (nibble << (i % 2 == 0 ? 4 : 0)));
            }
            ok &= digits;
            if (digits) {
                out.hash = hash;
            }
        } else {
            r.skip();
        }
    }
    return ok && hasName;
}

} // namespace

const char* toneName(Tone tone) {
    static constexpr const char* kNames[kToneCount] = {"critical", "caution", "accent",
                                                       "note",     "partner", "reference"};
    return kNames[std::min<u32>(u32(tone), kToneCount - 1)];
}

const char* roleName(Role role) {
    static constexpr const char* kNames[kRoleCount] = {"feature", "limit", "measure", "result"};
    return kNames[std::min<u32>(u32(role), kRoleCount - 1)];
}

Tone Item::markTone() const {
    if (tone) {
        return *tone;
    }
    Tone strongest = Tone::Note;
    bool any = false;
    for (const Emphasis& e : emphasis) {
        strongest = any ? std::min(strongest, e.tone) : e.tone;
        any = true;
    }
    return strongest;
}

bool readLayer(std::string_view document, Layer& layer, std::string& error,
               const LayerLimits& limits) {
    layer = {};
    json::Limits jsonLimits;
    jsonLimits.bytes = limits.bytes;
    jsonLimits.depth = limits.depth;
    jsonLimits.string = kMaxStringBytes;
    json::Reader r(document, jsonLimits);
    if (r.peek() != Kind::Object) {
        error = r.failed() ? r.error() : "A layer is a JSON object.";
        return false;
    }
    r.beginObject();
    bool hasSchema = false, hasId = false, hasTitle = false, hasItems = false;
    Counts counts;
    std::string name;
    while (r.nextMember(name)) {
        if (name == "schema") {
            std::string schema;
            if (!text(r, schema) || schema != kSchema) {
                error = fmt("This is not a layer: its schema is not \"{}\".", kSchema);
                return false;
            }
            hasSchema = true;
        } else if (name == "id") {
            if (!text(r, layer.id) || !validId(layer.id)) {
                error = "The layer's id is not 1 to 64 letters, digits and . _ : -.";
                return false;
            }
            hasId = true;
        } else if (name == "title") {
            if (const TextFault fault = sizedText(r, layer.title, 1, 120);
                fault != TextFault::None) {
                error = fault == TextFault::NotString
                            ? "The layer's title is not a string."
                            : "The layer's title is not 1 to 120 characters.";
                return false;
            }
            hasTitle = true;
        } else if (name == "model") {
            ModelRef ref;
            if (model(r, ref)) {
                layer.model = std::move(ref);
            } else {
                layer.skipped.push_back(
                    "The model: it is not {name, bytes, hash} as the reference gives it, so the "
                    "layer is taken to be for the file shown.");
            }
        } else if (name == "show") {
            u8 given = 0;
            std::vector<std::string> dropped;
            show(r, layer.show, given, dropped);
            for (const std::string& why : dropped) {
                layer.skipped.push_back(fmt("The layer's {}.", why));
            }
        } else if (name == "items") {
            if (r.peek() != Kind::Array) {
                error = "The layer's items are not a list.";
                return false;
            }
            hasItems = true;
            r.beginArray();
            u32 index = 0;
            while (r.nextItem()) {
                if (index == limits.items) {
                    error = fmt("The layer has more than {} items.", limits.items);
                    return false;
                }
                item(r, index++, layer, counts);
                if (counts.labels > limits.labels) {
                    error = fmt("The layer has more than {} labels.", limits.labels);
                    return false;
                }
                if (counts.shapeVertices > limits.shapeVertices) {
                    error =
                        fmt("The layer's shapes have more than {} points.", limits.shapeVertices);
                    return false;
                }
            }
        } else {
            r.skip();
        }
    }
    if (r.failed() || !r.atEnd()) {
        error = r.failed() ? r.error() : "There is text after the layer.";
        return false;
    }
    if (!hasSchema || !hasId || !hasTitle || !hasItems) {
        error = fmt("The layer has no {}.", !hasSchema  ? "schema"
                                            : !hasId    ? "id"
                                            : !hasTitle ? "title"
                                                        : "items");
        return false;
    }
    // An id names one item: later ones with the same id are skipped. Each shows as it says, else
    // as its layer does, whichever came first in the document.
    std::unordered_set<std::string> seen;
    std::vector<Item> unique;
    unique.reserve(layer.items.size());
    for (Item& candidate : layer.items) {
        if ((candidate.showGiven & 1) == 0) {
            candidate.show.overview = layer.show.overview;
        }
        if ((candidate.showGiven & 2) == 0) {
            candidate.show.aside = layer.show.aside;
        }
        if (seen.insert(candidate.id).second) {
            unique.push_back(std::move(candidate));
        } else {
            layer.skipped.push_back(
                fmt("Item {}: an item before it has the same id.", candidate.id));
        }
    }
    layer.items = std::move(unique);
    // The list's order: the items of no group, then each group's, in the order they first come.
    std::unordered_map<std::string_view, u32> rank; // a group's, from 1
    std::vector<u32> ranks(layer.items.size(), 0);
    for (u32 i = 0; i < layer.items.size(); ++i) {
        if (const std::string& group = layer.items[i].group; !group.empty()) {
            ranks[i] = rank.try_emplace(group, u32(rank.size()) + 1).first->second;
        }
    }
    layer.order.resize(layer.items.size());
    std::iota(layer.order.begin(), layer.order.end(), 0u);
    if (!rank.empty()) {
        std::stable_sort(layer.order.begin(), layer.order.end(),
                         [&](u32 a, u32 b) { return ranks[a] < ranks[b]; });
    }
    return true;
}

bool madeForAnother(const Layer& layer, const FileFacts& file) {
    if (!layer.model) {
        return false;
    }
    const ModelRef& made = *layer.model;
    return (!file.name.empty() && made.name != file.name) ||
           (made.bytes && file.bytes && *made.bytes != *file.bytes) ||
           (made.hash && file.hash && *made.hash != *file.hash);
}

u32 Report::count(Status status) const {
    return u32(std::count_if(outcomes.begin(), outcomes.end(),
                             [&](const Outcome& o) { return o.resolution.status == status; }) +
               std::count_if(shapes.begin(), shapes.end(),
                             [&](const ShapeOutcome& o) { return o.resolution.status == status; }));
}

Report resolveLayer(const Layer& layer, const Addresses& addresses, bool stale,
                    const FaceRecords& faceRecords, bool meshes) {
    Report report;
    report.stale = stale;
    for (u32 i = 0; i < layer.items.size(); ++i) {
        const Item& item = layer.items[i];
        for (u32 e = 0; e < item.emphasis.size(); ++e) {
            report.outcomes.push_back(
                {i, e, addresses.resolve(item.emphasis[e].target, stale, faceRecords)});
        }
        for (u32 k = 0; k < item.shapes.size(); ++k) {
            if (item.shapes[k].kind == Shape::Kind::Mesh && !meshes) {
                // Read and checked, but not drawn here: said, rather than passed over.
                Resolution unsupported;
                unsupported.status = Status::Unsupported;
                report.shapes.push_back({i, k, std::move(unsupported)});
                continue;
            }
            if (!item.shapes[k].in) {
                continue;
            }
            ShapeOutcome outcome{i, k, addresses.resolve(*item.shapes[k].in, stale)};
            // A frame is a part's or a body's: an assembly whose parts are placed apart has none.
            Resolution& r = outcome.resolution;
            if (r.status == Status::Ok &&
                std::any_of(r.nodes.begin(), r.nodes.end(),
                            [&](u32 node) { return !nodeFrame(addresses.model(), node); })) {
                r.status = Status::Unsupported;
                r.nodes.clear();
            }
            report.shapes.push_back(std::move(outcome));
        }
    }
    return report;
}

} // namespace geo::annotate
