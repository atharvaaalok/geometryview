#include "annotate/appearances.h"

#include "annotate/read.h"
#include "base/fmt.h"
#include "base/json.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace geo::annotate {
namespace {

using Kind = json::Reader::Kind;

constexpr usize kMaxStringBytes = 4 * 4096;
constexpr u8 kOpaque = 255;

// One target, or a list of them.
bool targets(json::Reader& r, std::vector<AppearanceItem::Named>& out, u32 most, std::string& why,
             bool& over) {
    const auto one = [&]() {
        AppearanceItem::Named named;
        if (!target(r, named.target, why, &named.document)) {
            return false;
        }
        if (out.size() == most) {
            why = "it names too many targets";
            over = true;
            return false;
        }
        out.push_back(std::move(named));
        return true;
    };
    if (r.peek() == Kind::Object) {
        return one();
    }
    if (r.peek() != Kind::Array) {
        why = "its targets are not a list";
        r.skip();
        return false;
    }
    r.beginArray();
    while (r.nextItem()) {
        if (!one()) {
            while (r.nextItem()) {
                r.skip();
            }
            return false;
        }
    }
    if (out.empty()) {
        why = "it names nothing";
        return false;
    }
    return true;
}

// Reads one item. False, with why, for an item to skip; its members are read whatever happens.
bool item(json::Reader& r, AppearanceItem& out, u32 mostTargets, std::string& why, bool& over) {
    if (r.peek() != Kind::Object) {
        why = "it is not an object";
        r.skip();
        return false;
    }
    r.beginObject();
    std::optional<u32> alpha;
    std::string name;
    while (r.nextMember(name)) {
        if (!why.empty()) {
            r.skip();
        } else if (name == "targets" || name == "target") {
            if (!out.targets.empty()) {
                why = "it gives both target and targets";
                r.skip();
            } else {
                targets(r, out.targets, mostTargets, why, over);
            }
        } else if (name == "colour" || name == "color") {
            std::string text;
            const std::optional<u32> color =
                annotate::text(r, text) ? colorNamed(text) : std::optional<u32>();
            if (!color) {
                why = "its colour is not \"#rrggbb\" or \"#rrggbbaa\"";
            } else {
                out.color = *color | 0xFF000000u;
                alpha = *color >> 24;
            }
        } else if (name == "tone") {
            std::string text;
            const std::optional<Tone> tone =
                annotate::text(r, text) ? toneNamed(text) : std::optional<Tone>();
            if (!tone) {
                why = "its tone is not one of the tones";
            } else {
                out.tone = *tone;
            }
        } else if (name == "opacity") {
            double value = 0;
            if (!finite(r, value) || value < 0.0 || value > 1.0) {
                why = "its opacity is not from 0 to 1";
            } else {
                out.opacity = float(value);
            }
        } else if (name == "lit" && r.peek() == Kind::String) {
            // Lit in a colour of its own, rather than the style's hover colour.
            std::string text;
            const std::optional<u32> color =
                annotate::text(r, text) ? colorNamed(text) : std::optional<u32>();
            if (!color) {
                why = "its lit is not true, false or \"#rrggbb\"";
            } else {
                out.lit = true;
                out.litColor = *color & 0x00FFFFFFu;
            }
        } else if (name == "hidden" || name == "lit" || name == "quiet") {
            bool value = false;
            if (r.peek() != Kind::Bool || !r.boolean(value)) {
                why = name == "lit" ? "its lit is not true, false or \"#rrggbb\""
                                    : fmt("its {} is not true or false", name);
                r.skip();
            } else {
                (name == "hidden" ? out.hidden : name == "lit" ? out.lit : out.quiet) = value;
            }
        } else {
            r.skip();
        }
    }
    if (!why.empty()) {
        return false;
    }
    if (out.targets.empty()) {
        why = "it names nothing";
        return false;
    }
    // The colour's alpha is its opacity, unless one is given.
    if (!out.opacity && alpha && *alpha != kOpaque) {
        out.opacity = float(*alpha) / 255.0f;
    }
    if (!out.color && !out.tone && !out.opacity && !out.quiet && !out.hidden && !out.lit) {
        why = "it gives nothing: a colour, tone, opacity, quiet, hidden or lit";
        return false;
    }
    const bool faces = std::any_of(out.targets.begin(), out.targets.end(),
                                   [](const auto& n) { return !n.target.faces.empty(); });
    if (faces && (out.color || out.opacity || out.quiet)) {
        why = "a face takes a tone, hidden or lit; a colour, an opacity and quiet are a part's";
        return false;
    }
    return true;
}

void problemJson(std::string& out, u32 item, u32 target, const Resolution& r) {
    out += fmt("{{\"item\": {}, \"target\": {}, \"status\": ", item, target);
    json::writeString(out, statusName(r.status));
    if (r.status == Status::Missing || r.status == Status::Ambiguous) {
        out += fmt(", \"step\": {}", r.step);
    }
    if (r.status == Status::Ambiguous) {
        out += fmt(", \"count\": {}", r.count);
    }
    if (!r.missingFaces.empty()) {
        out += fmt(", \"missingFaces\": {}", r.missingFaces.size());
    }
    if (!r.unreadFaces.empty()) {
        out += fmt(", \"unreadFaces\": {}", r.unreadFaces.size());
    }
    out += "}";
}

json::Limits jsonLimits(usize bytes) {
    json::Limits limits;
    limits.bytes = bytes;
    limits.depth = 32;
    limits.string = kMaxStringBytes;
    return limits;
}

u32 targetCount(const Appearance& appearance) {
    u32 count = 0;
    for (const AppearanceItem& item : appearance.items) {
        count += u32(item.targets.size());
    }
    return count;
}

} // namespace

bool readAppearance(std::string_view text, Appearance& out, std::string& error,
                    const AppearanceLimits& limits) {
    out = {};
    if (text.size() > limits.bytes) {
        error = fmt("An appearance is at most {} bytes.", limits.bytes);
        return false;
    }
    json::Reader r(text, jsonLimits(limits.bytes));
    if (r.peek() != Kind::Object) {
        error = r.failed() ? r.error() : "An appearance is a JSON object.";
        return false;
    }
    r.beginObject();
    bool hasId = false, hasItems = false;
    u32 targetsLeft = limits.targets;
    std::string name;
    while (r.nextMember(name)) {
        if (name == "id") {
            if (!annotate::text(r, out.id) || !validId(out.id)) {
                error = "The appearance's id is not 1 to 64 letters, digits and . _ : -.";
                return false;
            }
            hasId = true;
        } else if (name == "items") {
            if (r.peek() != Kind::Array) {
                error = "The appearance's items are not a list.";
                return false;
            }
            hasItems = true;
            r.beginArray();
            u32 index = 0;
            while (r.nextItem()) {
                if (index == limits.items) {
                    error = fmt("The appearance has more than {} items.", limits.items);
                    return false;
                }
                AppearanceItem given;
                std::string why;
                bool over = false;
                const bool read = item(r, given, targetsLeft, why, over);
                if (r.failed()) {
                    break;
                }
                if (over) {
                    error =
                        fmt("The appearance's items name more than {} targets.", limits.targets);
                    return false;
                }
                if (read) {
                    targetsLeft -= u32(given.targets.size());
                    out.items.push_back(std::move(given));
                } else {
                    out.items.emplace_back(); // keeps the items' places: applied to nothing
                    out.skipped.push_back(fmt("Item {}: {}.", index, why));
                }
                ++index;
            }
        } else {
            r.skip();
        }
    }
    if (r.failed() || !r.atEnd()) {
        error = r.failed() ? r.error() : "There is more after the appearance.";
        return false;
    }
    if (!hasId || !hasItems) {
        error = !hasId ? "The appearance has no id." : "The appearance has no items.";
        return false;
    }
    return true;
}

bool readAppearances(std::string_view text, std::vector<Appearance>& out, std::string& error,
                     const AppearanceLimits& limits) {
    out.clear();
    if (text.size() > limits.bytes) {
        error = fmt("Appearances are at most {} bytes.", limits.bytes);
        return false;
    }
    json::Reader r(text, jsonLimits(limits.bytes));
    if (r.peek() != Kind::Array) {
        error = r.failed() ? r.error() : "Appearances are a JSON list.";
        return false;
    }
    r.beginArray();
    AppearanceLimits left = limits;
    while (r.nextItem()) {
        std::string_view one;
        if (!r.raw(one)) {
            break;
        }
        Appearance appearance;
        if (!readAppearance(one, appearance, error, left)) {
            error = fmt("Appearance {}: {}", out.size(), error);
            return false;
        }
        left.items -= std::min(left.items, u32(appearance.items.size()));
        left.targets -= std::min(left.targets, targetCount(appearance));
        out.push_back(std::move(appearance));
    }
    if (r.failed() || !r.atEnd()) {
        error = r.failed() ? r.error() : "There is more after the appearances.";
        return false;
    }
    return true;
}

void apply(model::FaceState& state, const Applied& applied) {
    const u32 count = state.occurrenceCount();
    for (u32 o = 0; o < std::min<usize>(applied.alpha.size(), count); ++o) {
        if (applied.alpha[o] == 0) {
            state.set({o, model::Target::kWholeOccurrence}, kStateHidden, true);
        } else if (applied.alpha[o] != kOpaque) {
            // Fainter, as its look's alpha says, and still picked: a hover answer that fades the
            // part under the pointer leaves it there. What the person ghosted stays a ghost.
            state.setFaded(o);
        }
    }
    for (u32 o = 0; o < std::min<usize>(applied.flags.size(), count); ++o) {
        if ((applied.flags[o] & Applied::kHidden) != 0) {
            state.set({o, model::Target::kWholeOccurrence}, kStateHidden, true);
        }
        if ((applied.flags[o] & Applied::kLit) != 0) {
            state.setLit(o, model::Target::kWholeOccurrence,
                         o < applied.litColor.size() ? applied.litColor[o] : 0);
        }
    }
    for (const Applied::Face& face : applied.faces) {
        if (face.occurrence >= count) {
            continue;
        }
        if (face.tone != 0) {
            state.setFaceTone(face.occurrence, face.face, face.tone);
        }
        if ((face.flags & Applied::kHidden) != 0) {
            state.set({face.occurrence, face.face}, kStateHidden, true);
        }
        if ((face.flags & Applied::kLit) != 0) {
            state.setLit(face.occurrence, face.face, face.litColor);
        }
    }
}

Resolution Appearances::resolve(const AppearanceItem::Named& named,
                                const scene::Scene& scene) const {
    if (named.document >= scene.documentCount() || !scene.document(named.document).hasModel()) {
        Resolution missing;
        missing.status = Status::Missing;
        return missing;
    }
    const scene::Document& document = scene.document(named.document);
    const format::SegmentView& model = document.model();
    if (addresses_.size() < scene.documentCount()) {
        addresses_.resize(scene.documentCount());
    }
    std::unique_ptr<Addresses>& addresses = addresses_[named.document];
    if (!addresses || &addresses->model() != &model) {
        addresses = std::make_unique<Addresses>(model);
    }
    // Faces are found where the geometry keeps them in memory.
    const FaceRecords records = [&document](u32 definition) {
        const format::DefinitionRecord* geometry = document.geometry(definition);
        const scene::Segment* segment = document.geometrySegment(definition);
        const std::span<const format::FaceRecord> faces =
            segment != nullptr ? segment->view().faces : std::span<const format::FaceRecord>();
        if (geometry != nullptr && geometry->firstFace <= faces.size() &&
            geometry->faceCount <= faces.size() - geometry->firstFace) {
            return faces.subspan(geometry->firstFace, geometry->faceCount);
        }
        return std::span<const format::FaceRecord>();
    };
    return addresses->resolve(named.target, false, records);
}

std::string Appearances::set(std::string owner, Appearance appearance, const scene::Scene& scene) {
    std::string report = "{\"appearance\": ";
    json::writeString(report, appearance.id);
    report += fmt(", \"items\": {}", appearance.items.size());
    std::string problems;
    u32 applied = 0;
    for (u32 i = 0; i < appearance.items.size(); ++i) {
        const AppearanceItem& item = appearance.items[i];
        bool any = false;
        for (u32 t = 0; t < item.targets.size(); ++t) {
            const Resolution r = resolve(item.targets[t], scene);
            const bool faces = !item.targets[t].target.faces.empty();
            if (r.status == Status::Ok && (!faces || !r.faces.empty())) {
                any = true;
            }
            if (r.status != Status::Ok || !r.missingFaces.empty() || !r.unreadFaces.empty()) {
                problems += problems.empty() ? "" : ", ";
                problemJson(problems, i, t, r);
            }
        }
        applied += any ? 1 : 0;
    }
    report += fmt(", \"applied\": {}", applied);
    if (!problems.empty()) {
        report += ", \"problems\": [" + problems + "]";
    }
    if (!appearance.skipped.empty()) {
        report += ", \"skipped\": [";
        for (usize k = 0; k < appearance.skipped.size(); ++k) {
            report += k > 0 ? ", " : "";
            json::writeString(report, appearance.skipped[k]);
        }
        report += "]";
    }
    report += "}";
    // Set again, it goes after every other, so it wins where they give the same thing.
    std::erase_if(shown_, [&](const Entry& s) {
        return s.owner == owner && s.appearance.id == appearance.id;
    });
    shown_.push_back({std::move(owner), std::move(appearance)});
    return report;
}

bool Appearances::clear(std::string_view owner, std::string_view id) {
    const usize before = shown_.size();
    std::erase_if(shown_, [&](const Entry& s) {
        return s.owner == owner && (id.empty() || s.appearance.id == id);
    });
    return shown_.size() != before;
}

namespace {
constexpr u32 kLitOwn = 1u << 24; // a lit field's value: lit in the colour in its low 24 bits
} // namespace

Applied Appearances::compose(const scene::Scene& scene) const {
    Applied out;
    const u32 count = scene.occurrenceCount();
    if (shown_.empty() || count == 0) {
        return out;
    }
    // Each field is painted on its own, a node at a time, in the order it was last given there:
    // a node named again costs nothing more, and a later item wins over an earlier one, field by
    // field, wherever their nodes nest.
    enum Field : u32 { kPaint, kAlpha, kHidden, kLit, kFields };
    struct Given {
        u32 order[kFields] = {};
        u32 value[kFields] = {};
    };
    struct FaceGiven {
        u32 occurrence, face, order;
        u8 tone;
        std::optional<bool> hidden, lit;
        std::optional<u32> litColor;
    };
    // Each colour lit in, its place in out.litColors plus one; past their room, the style's.
    const auto litIndex = [&](std::optional<u32> color) -> u8 {
        if (!color) {
            return 0;
        }
        const auto found = std::find(out.litColors.begin(), out.litColors.end(), *color);
        if (found != out.litColors.end()) {
            return u8(found - out.litColors.begin() + 1);
        }
        if (out.litColors.size() >= Applied::kLitColors) {
            return 0;
        }
        out.litColors.push_back(*color);
        return u8(out.litColors.size());
    };
    std::vector<u32> painted[kFields]; // per field, sized only once something gives it
    std::vector<FaceGiven> faces;
    for (u32 d = 0; d < scene.documentCount(); ++d) {
        if (!scene.document(d).hasModel()) {
            continue;
        }
        const format::SegmentView& model = scene.document(d).model();
        const u32 base = scene.occurrenceBase(d);
        if (base >= count) {
            continue;
        }
        const u32 span = std::min(u32(model.occurrences.size()), count - base);
        std::unordered_map<u32, Given> nodes;
        u32 order = 0;
        for (const Entry& entry : shown_) {
            for (const AppearanceItem& item : entry.appearance.items) {
                ++order;
                u32 values[kFields] = {};
                bool gives[kFields] = {};
                if (item.color) {
                    gives[kPaint] = true;
                    values[kPaint] = Applied::kPaintColor | (*item.color & 0x00FFFFFFu);
                } else if (item.tone) {
                    gives[kPaint] = true;
                    values[kPaint] = Applied::kPaintTone | toneCode(*item.tone);
                } else if (item.quiet) {
                    // The quiet look is a tone's with no tone's code; not quiet, its own.
                    gives[kPaint] = true;
                    values[kPaint] = *item.quiet ? Applied::kPaintTone : 0u;
                }
                if (item.opacity) {
                    gives[kAlpha] = true;
                    values[kAlpha] = u32(std::lround(*item.opacity * 255.0f));
                }
                if (item.hidden) {
                    gives[kHidden] = true;
                    values[kHidden] = *item.hidden ? 1 : 0;
                }
                if (item.lit) {
                    // 1 for the style's colour; a colour of its own above its low 24 bits.
                    gives[kLit] = true;
                    values[kLit] = !*item.lit ? 0u : item.litColor ? kLitOwn | *item.litColor : 1u;
                }
                for (const AppearanceItem::Named& named : item.targets) {
                    if (named.document != d) {
                        continue;
                    }
                    const Resolution r = resolve(named, scene);
                    if (r.status != Status::Ok) {
                        continue;
                    }
                    if (!named.target.faces.empty()) {
                        for (const FaceRef& face : r.faces) {
                            if (face.occurrence < span) {
                                faces.push_back(
                                    {base + face.occurrence, face.face, order,
                                     u8(item.tone ? toneCode(*item.tone) : 0), item.hidden,
                                     item.lit,
                                     item.lit && *item.lit ? item.litColor : std::nullopt});
                            }
                        }
                        continue;
                    }
                    for (const u32 n : r.nodes) {
                        if (n >= model.nodes.size()) {
                            continue;
                        }
                        Given& given = nodes[n];
                        for (u32 f = 0; f < kFields; ++f) {
                            if (gives[f]) {
                                given.order[f] = order;
                                given.value[f] = values[f];
                            }
                        }
                    }
                }
            }
        }
        for (u32 f = 0; f < kFields; ++f) {
            std::vector<std::pair<u32, u32>> ordered; // (order, node)
            for (const auto& [n, given] : nodes) {
                if (given.order[f] != 0) {
                    ordered.emplace_back(given.order[f], n);
                }
            }
            if (ordered.empty()) {
                continue;
            }
            std::sort(ordered.begin(), ordered.end());
            std::vector<u32>& field = painted[f];
            if (field.empty()) {
                field.assign(count, f == kAlpha ? kOpaque : 0);
            }
            for (const auto& [_, n] : ordered) {
                const u32 first = std::min(model.nodes[n].firstOccurrence, span);
                const u32 end = std::min(model.nodes[n].occurrenceEnd, span);
                if (first < end) {
                    std::fill(field.begin() + base + first, field.begin() + base + end,
                              nodes[n].value[f]);
                }
            }
        }
    }
    out.paint = std::move(painted[kPaint]);
    if (!painted[kAlpha].empty() && std::any_of(painted[kAlpha].begin(), painted[kAlpha].end(),
                                                [](u32 a) { return a != kOpaque; })) {
        out.alpha.assign(painted[kAlpha].begin(), painted[kAlpha].end());
    }
    const bool hidden =
        std::any_of(painted[kHidden].begin(), painted[kHidden].end(), [](u32 v) { return v != 0; });
    const bool lit =
        std::any_of(painted[kLit].begin(), painted[kLit].end(), [](u32 v) { return v != 0; });
    if (hidden || lit) {
        out.flags.assign(count, 0);
        for (u32 o = 0; o < count; ++o) {
            out.flags[o] = u8((hidden && painted[kHidden][o] != 0 ? Applied::kHidden : 0) |
                              (lit && painted[kLit][o] != 0 ? Applied::kLit : 0));
            if (lit && (painted[kLit][o] & kLitOwn) != 0) {
                if (out.litColor.empty()) {
                    out.litColor.assign(count, 0);
                }
                out.litColor[o] = litIndex(painted[kLit][o] & 0x00FFFFFFu);
            }
        }
    }
    // Faces: by occurrence and face, each field the last given; a face given nothing in the end
    // is left out.
    std::stable_sort(faces.begin(), faces.end(), [](const FaceGiven& a, const FaceGiven& b) {
        return a.occurrence != b.occurrence ? a.occurrence < b.occurrence : a.face < b.face;
    });
    for (usize k = 0; k < faces.size();) {
        usize end = k;
        Applied::Face face{faces[k].occurrence, faces[k].face, 0, 0};
        bool faceHidden = false, faceLit = false;
        std::optional<u32> faceColor;
        for (; end < faces.size() && faces[end].occurrence == face.occurrence &&
               faces[end].face == face.face;
             ++end) {
            const FaceGiven& given = faces[end];
            face.tone = given.tone != 0 ? given.tone : face.tone;
            faceHidden = given.hidden.value_or(faceHidden);
            if (given.lit) {
                faceLit = *given.lit;
                faceColor = given.litColor;
            }
        }
        face.flags = u8((faceHidden ? Applied::kHidden : 0) | (faceLit ? Applied::kLit : 0));
        face.litColor = faceLit ? litIndex(faceColor) : 0;
        if (face.tone != 0 || face.flags != 0) {
            out.faces.push_back(face);
        }
        k = end;
    }
    return out;
}

} // namespace geo::annotate
