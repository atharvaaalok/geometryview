#include "annotate/layer.h"

#include "base/json.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <unordered_set>

namespace geo::annotate {
namespace {

using Kind = json::Reader::Kind;

constexpr std::string_view kSchema = "geometryview.annotations/1";
constexpr u32 kMaxPath = 256;
constexpr u32 kMaxFaces = 4096;
constexpr u32 kMaxPerItem = 4096; // emphasis, and shapes
constexpr u32 kMaxPlanes = 6;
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
        const bool read = finite(r, value);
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
                  : std::format("its target's form, {}, is not one this viewer knows", unknown);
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
        if (name == "frame") {
            Box frame;
            if (box(r, frame)) {
                out.frame = frame;
            } else {
                ok = false;
                why = "its view's frame is not {min, max} with min no greater than max";
            }
        } else if (name == "from") {
            Point from{};
            if (point(r, from) && nonZero(from)) {
                out.from = from;
            } else {
                ok = false;
                why = "its view's from is not a direction";
            }
        } else if (name == "section") {
            if (r.peek() != Kind::Array) {
                r.skip();
                ok = false;
                why = "its view's section is not a list of planes";
                continue;
            }
            r.beginArray();
            while (r.nextItem()) {
                Plane cut;
                if (plane(r, cut) && out.section.size() < kMaxPlanes) {
                    out.section.push_back(cut);
                } else {
                    ok = false;
                    why = "its view's section is not up to six planes {point, normal}";
                }
            }
        } else {
            r.skip();
        }
    }
    return ok;
}

struct Counts {
    u32 labels = 0;
};

// Reads item `index`, adding it to the layer, or listing why it is skipped.
void item(json::Reader& r, u32 index, Layer& layer, Counts& counts) {
    if (r.peek() != Kind::Object) {
        r.skip();
        layer.skipped.push_back(std::format("items[{}]: it is not an object.", index));
        return;
    }
    r.beginObject();
    Item out;
    std::string problem, name;
    std::vector<std::string> dropped; // emphasis skipped, each with its reason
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
            check(text(r, out.title) && characters(out.title) >= 1 && characters(out.title) <= 120,
                  "its title is not 1 to 120 characters");
        } else if (name == "label") {
            check(text(r, out.label) && characters(out.label) <= 256,
                  "its label is longer than 256 characters");
        } else if (name == "body") {
            check(text(r, out.body) && characters(out.body) <= 4096,
                  "its body is longer than 4,096 characters");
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
                check(false, std::format("its {} is not a list", name));
                continue;
            }
            r.beginArray();
            u32 count = 0;
            while (r.nextItem()) {
                if (++count > kMaxPerItem) {
                    r.skip();
                    check(false, std::format("it has more than 4,096 {}", name));
                } else if (name == "shapes") {
                    r.skip(); // drawn from E3 on
                    ++out.shapes;
                } else {
                    Emphasis read;
                    read.index = count - 1;
                    std::string why;
                    if (emphasis(r, read, why)) {
                        out.emphasis.push_back(std::move(read));
                    } else {
                        dropped.push_back(std::format("emphasis[{}]: {}", count - 1, why));
                    }
                }
            }
        } else if (name == "view") {
            std::string why;
            check(view(r, out.view, why), why);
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
    const std::string who =
        hasId && validId(out.id) ? std::format("Item {}", out.id) : std::format("items[{}]", index);
    if (!problem.empty()) {
        layer.skipped.push_back(std::format("{}: {}.", who, problem));
        return;
    }
    for (const std::string& why : dropped) {
        layer.skipped.push_back(std::format("{}, {}.", who, why));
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
                error = std::format("This is not a layer: its schema is not \"{}\".", kSchema);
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
            if (!text(r, layer.title) || characters(layer.title) < 1 ||
                characters(layer.title) > 120) {
                error = "The layer's title is not 1 to 120 characters.";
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
                    error = std::format("The layer has more than {} items.", limits.items);
                    return false;
                }
                item(r, index++, layer, counts);
                if (counts.labels > limits.labels) {
                    error = std::format("The layer has more than {} labels.", limits.labels);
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
        error = std::format("The layer has no {}.", !hasSchema  ? "schema"
                                                    : !hasId    ? "id"
                                                    : !hasTitle ? "title"
                                                                : "items");
        return false;
    }
    // An id names one item: later ones with the same id are skipped.
    std::unordered_set<std::string> seen;
    std::vector<Item> unique;
    unique.reserve(layer.items.size());
    for (Item& candidate : layer.items) {
        if (seen.insert(candidate.id).second) {
            unique.push_back(std::move(candidate));
        } else {
            layer.skipped.push_back(
                std::format("Item {}: an item before it has the same id.", candidate.id));
        }
    }
    layer.items = std::move(unique);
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
                             [&](const Outcome& o) { return o.resolution.status == status; }));
}

Report resolveLayer(const Layer& layer, const Addresses& addresses, bool stale,
                    const FaceRecords& faceRecords) {
    Report report;
    report.stale = stale;
    for (u32 i = 0; i < layer.items.size(); ++i) {
        const Item& item = layer.items[i];
        for (u32 e = 0; e < item.emphasis.size(); ++e) {
            report.outcomes.push_back(
                {i, e, addresses.resolve(item.emphasis[e].target, stale, faceRecords)});
        }
    }
    return report;
}

} // namespace geo::annotate
