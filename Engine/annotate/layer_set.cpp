#include "annotate/layer_set.h"

#include "annotate/marks.h"

#include "base/json.h"
#include "render/labels.h"

#include <algorithm>
#include <span>
#include <string>
#include <unordered_set>

namespace geo::annotate {
namespace {

// A report lists at most this many targets that did not resolve, overlaps and things skipped, then
// how many more there were, so a report stays small whatever the layer.
constexpr usize kMaxListed = 1000;

// Counts at positions, added to and summed in logarithmic time (a Fenwick tree).
class Counts {
public:
    explicit Counts(usize size) : tree_(size + 1, 0) {}
    void add(usize at, i32 by) {
        for (++at; at < tree_.size(); at += at & (~at + 1)) {
            tree_[at] += by;
        }
    }
    // The sum over [0, end).
    i64 before(usize end) const {
        i64 sum = 0;
        for (; end > 0; end &= end - 1) {
            sum += tree_[end];
        }
        return sum;
    }
    i64 within(usize first, usize end) const { return before(end) - before(first); }

private:
    std::vector<i32> tree_;
};

// Which of `shown`'s targets tone what an earlier one already does, its own or a layer's shown
// before it on the same file. Whole targets are ranges of occurrences: two meet where one covers
// the other's first, or the other's first lies in the one, so ranges need not nest. Logarithmic
// in the occurrences per range and per face.
void findOverlaps(std::span<const LayerSet::Shown> before, LayerSet::Shown& shown,
                  const format::SegmentView& model) {
    const usize span = model.occurrences.size();
    Counts covering(span + 1); // +1 at a range's first, -1 at its end
    Counts firsts(span);       // +1 at a range's first
    Counts faced(span);        // +1 at an occurrence for each face of it toned
    std::unordered_set<u64> faces;
    const auto visit = [&](const LayerSet::Shown& layer, bool record) {
        const Report& report = *layer.report;
        for (u32 i = 0; i < report.outcomes.size(); ++i) {
            const Outcome& outcome = report.outcomes[i];
            const Resolution& r = outcome.resolution;
            const Emphasis& emphasis = layer.layer.items[outcome.item].emphasis[outcome.emphasis];
            if (r.status != Status::Ok || emphasis.place != 0) {
                continue; // a place's tones show only there, alone: they meet nothing
            }
            bool met = false;
            if (!emphasis.target.faces.empty()) {
                for (const FaceRef& face : r.faces) {
                    met = met || (face.occurrence < span &&
                                  (covering.before(face.occurrence + 1) > 0 ||
                                   faces.contains(u64(face.occurrence) << 32 | face.face)));
                }
                for (const FaceRef& face : r.faces) {
                    if (face.occurrence < span &&
                        faces.insert(u64(face.occurrence) << 32 | face.face).second) {
                        faced.add(face.occurrence, 1);
                    }
                }
            } else {
                for (const u32 n : r.nodes) {
                    const u32 first = std::min<u32>(model.nodes[n].firstOccurrence, u32(span));
                    const u32 end = std::min<u32>(model.nodes[n].occurrenceEnd, u32(span));
                    met = met || (first < end &&
                                  (covering.before(first + 1) > 0 ||
                                   firsts.within(first, end) > 0 || faced.within(first, end) > 0));
                }
                for (const u32 n : r.nodes) {
                    const u32 first = std::min<u32>(model.nodes[n].firstOccurrence, u32(span));
                    const u32 end = std::min<u32>(model.nodes[n].occurrenceEnd, u32(span));
                    if (first < end) {
                        covering.add(first, 1);
                        covering.add(end, -1);
                        firsts.add(first, 1);
                    }
                }
            }
            if (record && met) {
                shown.report->overlaps.push_back(i);
            }
        }
    };
    for (const LayerSet::Shown& earlier : before) {
        if (earlier.document == shown.document && earlier.report) {
            visit(earlier, false);
        }
    }
    visit(shown, true);
}

// Writes a report's JSON straight out: a tree of json::Values would cost the page's engine more
// code than a report needs.
class Writer {
public:
    explicit Writer(std::string& out) : out_(out) {}

    void open(char bracket) {
        out_ += bracket;
        first_ = true;
    }
    void close(char bracket) {
        out_ += bracket;
        first_ = false;
    }
    // A member's name, and the comma before it if it is not the first.
    Writer& key(std::string_view name) {
        separate();
        json::writeString(out_, name);
        out_ += ':';
        first_ = true; // its value takes no comma
        return *this;
    }
    // An array's next item.
    Writer& item() {
        separate();
        first_ = true;
        return *this;
    }
    void text(std::string_view value) {
        json::writeString(out_, value);
        first_ = false;
    }
    void number(u64 value) {
        out_ += std::to_string(value);
        first_ = false;
    }
    void flag(bool value) {
        out_ += value ? "true" : "false";
        first_ = false;
    }
    void ids(std::span<const u32> values) {
        open('[');
        for (const u32 id : values.first(std::min(values.size(), kMaxListed))) {
            item().text("#" + std::to_string(id));
        }
        close(']');
    }

private:
    void separate() {
        if (!first_) {
            out_ += ',';
        }
    }

    std::string& out_;
    bool first_ = true;
};

// The open file a layer is for: the first whose name its model gives, else the first open.
u32 fileFor(const Layer& layer, std::span<const OpenFile> files) {
    if (layer.model) {
        for (u32 f = 0; f < files.size(); ++f) {
            if (files[f].facts.name == layer.model->name) {
                return f;
            }
        }
    }
    return 0;
}

} // namespace

std::string refusalJson(std::string_view id, std::string_view why) {
    std::string text;
    Writer out(text);
    out.open('{');
    if (!id.empty()) {
        out.key("layer").text(id);
    }
    out.key("refused").text(why);
    out.close('}');
    return text;
}

std::string reportJson(const Layer& layer, u32 document, const Report& report) {
    std::string text;
    Writer out(text);
    out.open('{');
    out.key("layer").text(layer.id);
    out.key("title").text(layer.title);
    out.key("file").number(document);
    out.key("stale").flag(report.stale);
    out.key("items").number(layer.items.size());

    out.key("targets").open('{');
    for (const Status status :
         {Status::Ok, Status::Missing, Status::Ambiguous, Status::Stale, Status::Unsupported}) {
        out.key(statusName(status)).number(report.count(status));
    }
    out.close('}');

    out.key("problems").open('[');
    usize listed = 0, more = 0, unread = 0;
    // A target of an item's emphasis, or of one of its places', or the frame `in` of one of its
    // shapes. `place` is the place's number, from 1; 0 for none.
    const auto problem = [&](u32 item, const char* what, u32 index, const Resolution& r,
                             u32 place = 0) {
        unread += r.unreadFaces.size();
        if (r.status == Status::Ok) {
            return;
        }
        if (listed == kMaxListed) {
            ++more;
            return;
        }
        ++listed;
        out.item().open('{');
        out.key("item").text(layer.items[item].id);
        if (place != 0) {
            out.key("place").number(layer.items[item].places[place - 1].index);
        }
        out.key(what).number(index);
        out.key("status").text(statusName(r.status));
        if (r.missingFaces.empty() && r.status != Status::Unsupported) {
            out.key("step").number(r.step); // where the path failed
        }
        if (r.status == Status::Ambiguous) {
            out.key("count").number(r.count);
        }
        if (!r.missingFaces.empty()) {
            out.key("faces").ids(r.missingFaces);
        }
        out.close('}');
    };
    for (const Outcome& outcome : report.outcomes) {
        const Emphasis& emphasis = layer.items[outcome.item].emphasis[outcome.emphasis];
        problem(outcome.item, "emphasis", emphasis.index, outcome.resolution, emphasis.place);
    }
    for (const ShapeOutcome& outcome : report.shapes) {
        problem(outcome.item, "shape", layer.items[outcome.item].shapes[outcome.shape].index,
                outcome.resolution);
    }
    out.close(']');
    if (more != 0) {
        out.key("moreProblems").number(more);
    }
    if (unread != 0) {
        // Faces this viewer has not read yet, so neither found nor missing.
        out.key("unreadFaces").number(unread);
    }
    out.key("overlaps").open('[');
    for (usize k = 0; k < std::min(report.overlaps.size(), kMaxListed); ++k) {
        const Outcome& outcome = report.outcomes[report.overlaps[k]];
        out.item().open('{');
        out.key("item").text(layer.items[outcome.item].id);
        out.key("emphasis").number(layer.items[outcome.item].emphasis[outcome.emphasis].index);
        out.close('}');
    }
    out.close(']');
    if (report.overlaps.size() > kMaxListed) {
        out.key("moreOverlaps").number(report.overlaps.size() - kMaxListed);
    }
    // Text the labels can't draw all of: characters their atlas lacks, drawn as question marks. An
    // item's label, as far as its pin shows it, then its dimensions' values.
    usize lacking = 0;
    const auto lacks = [](const std::vector<u32>& codes) {
        u32 count = 0;
        for (const u32 c : codes) {
            count += render::labelCell(c) ? 0 : 1;
        }
        return count;
    };
    const auto list = [&](u32 item, std::optional<u32> shape, u32 count) {
        if (count == 0) {
            return;
        }
        if (lacking++ == 0) {
            out.key("missingGlyphs").open('[');
        }
        if (lacking <= kMaxListed) {
            out.item().open('{');
            out.key("item").text(layer.items[item].id);
            if (shape) {
                out.key("shape").number(*shape);
            } else {
                out.key("label").flag(true);
            }
            out.key("count").number(count);
            out.close('}');
        }
    };
    for (u32 i = 0; i < layer.items.size(); ++i) {
        list(i, std::nullopt, lacks(shownLabel(layer.items[i].label)));
        for (const Shape& shape : layer.items[i].shapes) {
            if (shape.kind == Shape::Kind::Dimension) {
                list(i, shape.index, lacks(render::codePoints(shape.text)));
            }
        }
    }
    if (lacking != 0) {
        out.close(']');
        if (lacking > kMaxListed) {
            out.key("moreMissingGlyphs").number(lacking - kMaxListed);
        }
    }
    out.key("skipped").open('[');
    for (usize k = 0; k < std::min(layer.skipped.size(), kMaxListed); ++k) {
        out.item().text(layer.skipped[k]);
    }
    out.close(']');
    if (layer.skipped.size() > kMaxListed) {
        out.key("moreSkipped").number(layer.skipped.size() - kMaxListed);
    }
    out.close('}');
    return text;
}

std::optional<LayerSet::Reported>
LayerSet::set(std::string_view text, std::span<const OpenFile> files, const scene::Scene& scene) {
    Shown shown;
    std::string error;
    if (!readLayer(text, shown.layer, error)) {
        return Reported{shown.layer.id, refusalJson(shown.layer.id, error)};
    }
    if (files.empty()) {
        return Reported{shown.layer.id,
                        refusalJson(shown.layer.id, "No model is open to show the layer on.")};
    }
    shown.document = fileFor(shown.layer, files);
    const auto same = std::find_if(layers_.begin(), layers_.end(),
                                   [&](const Shown& s) { return s.layer.id == shown.layer.id; });
    Shown& placed = same != layers_.end() ? (*same = std::move(shown), *same)
                                          : layers_.emplace_back(std::move(shown));
    if (!files[placed.document].ready) {
        return std::nullopt;
    }
    return resolve(placed, files, scene);
}

std::span<const format::FaceRecord> ReadFaces::of(u32 definition) const {
    const auto found = std::lower_bound(definitions.begin(), definitions.end(), definition);
    const usize at = usize(found - definitions.begin());
    return found != definitions.end() && *found == definition && at < faces.size()
               ? std::span<const format::FaceRecord>(faces[at])
               : std::span<const format::FaceRecord>();
}

std::vector<FaceRequest> LayerSet::askForFaces() {
    std::vector<FaceRequest> requests;
    for (u32 l = 0; l < layers_.size(); ++l) {
        Shown& shown = layers_[l];
        if (!shown.report || shown.askedForFaces) {
            continue;
        }
        std::vector<u32> unread;
        for (const Outcome& outcome : shown.report->outcomes) {
            const std::vector<u32>& definitions = outcome.resolution.unreadDefinitions;
            unread.insert(unread.end(), definitions.begin(), definitions.end());
        }
        if (unread.empty()) {
            continue;
        }
        shown.askedForFaces = true;
        // Few layers are shown, so their files are found by looking.
        auto request = std::find_if(requests.begin(), requests.end(), [&](const FaceRequest& r) {
            return r.document == shown.document;
        });
        if (request == requests.end()) {
            request = requests.insert(requests.end(), FaceRequest{shown.document, {}, {}});
        }
        request->definitions.insert(request->definitions.end(), unread.begin(), unread.end());
        request->layers.push_back(l);
    }
    for (FaceRequest& request : requests) {
        std::vector<u32>& definitions = request.definitions;
        std::sort(definitions.begin(), definitions.end());
        definitions.erase(std::unique(definitions.begin(), definitions.end()), definitions.end());
    }
    return requests;
}

std::vector<std::string> LayerSet::awaitFaces(const FaceRequest& request, u64 read) {
    std::vector<std::string> waiting;
    for (const u32 l : request.layers) {
        if (l < layers_.size()) {
            layers_[l].readingFaces = read;
            waiting.push_back(layers_[l].layer.id);
        }
    }
    return waiting;
}

std::vector<LayerSet::Reported> LayerSet::facesRead(u64 read, const ReadFaces& faces,
                                                    std::span<const OpenFile> files,
                                                    const scene::Scene& scene) {
    std::vector<Reported> reports;
    for (Shown& shown : layers_) {
        if (read != 0 && shown.readingFaces == read) {
            shown.readingFaces = 0;
            reports.push_back(resolve(shown, files, scene, &faces));
        }
    }
    return reports;
}

bool LayerSet::setShown(std::string_view id, bool shown) {
    bool changed = false;
    for (Shown& s : layers_) {
        if (s.layer.id == id && s.hidden == shown) {
            s.hidden = !shown;
            changed = true;
        }
    }
    return changed;
}

std::string LayerSet::listJson() const {
    std::string text;
    Writer out(text);
    out.open('{');
    out.key("layers").open('[');
    std::vector<u8> problem;
    for (const Shown& shown : layers_) {
        const Layer& layer = shown.layer;
        out.item().open('{');
        out.key("id").text(layer.id);
        out.key("title").text(layer.title.empty() ? layer.id : layer.title);
        out.key("shown").flag(!shown.hidden);
        // Resolved once its report is out: not while its file opens, or its faces are read.
        out.key("resolved").flag(shown.report.has_value() && shown.readingFaces == 0);
        problem.assign(layer.items.size(), 0);
        if (shown.report) {
            for (const Outcome& outcome : shown.report->outcomes) {
                if (outcome.resolution.status != Status::Ok && outcome.item < problem.size()) {
                    problem[outcome.item] = 1;
                }
            }
            for (const ShapeOutcome& outcome : shown.report->shapes) {
                if (outcome.resolution.status != Status::Ok && outcome.item < problem.size()) {
                    problem[outcome.item] = 1;
                }
            }
        }
        // In the list's order, each with its group and label, for the list to head and search.
        out.key("items").open('[');
        for (usize k = 0; k < layer.items.size(); ++k) {
            const u32 i = layer.listed(k);
            const Item& item = layer.items[i];
            out.item().open('{');
            out.key("id").text(item.id);
            out.key("title").text(item.title);
            out.key("tone").text(toneName(item.markTone()));
            out.key("problem").flag(problem[i] != 0);
            if (!item.group.empty()) {
                out.key("group").text(item.group);
            }
            if (!item.label.empty()) {
                out.key("label").text(item.label);
            }
            out.close('}');
        }
        out.close(']');
        out.close('}');
    }
    out.close(']');
    out.close('}');
    return text;
}

bool LayerSet::clear(std::string_view id) {
    const usize before = layers_.size();
    std::erase_if(layers_, [&](const Shown& s) { return id.empty() || s.layer.id == id; });
    return layers_.size() != before;
}

std::vector<LayerSet::Reported> LayerSet::resolveReady(std::span<const OpenFile> files,
                                                       const scene::Scene& scene) {
    std::vector<Reported> reports;
    for (Shown& shown : layers_) {
        if (!shown.report && shown.document < files.size() && files[shown.document].ready) {
            reports.push_back(resolve(shown, files, scene));
        }
    }
    return reports;
}

void LayerSet::closeAll() {
    layers_.clear();
    addresses_.clear();
}

LayerSet::Reported LayerSet::resolve(Shown& shown, std::span<const OpenFile> files,
                                     const scene::Scene& scene, const ReadFaces* read) {
    const u32 d = shown.document;
    const scene::Document& document = scene.document(d);
    if (addresses_.size() <= d) {
        addresses_.resize(d + 1);
    }
    if (!addresses_[d]) {
        addresses_[d] = std::make_unique<Addresses>(document.model());
    }
    // Face records are read where the geometry keeps them in memory, else from what was read of
    // the file again.
    const FaceRecords records = [&document, read](u32 definition) {
        const format::DefinitionRecord* geometry = document.geometry(definition);
        const scene::Segment* segment = document.geometrySegment(definition);
        const std::span<const format::FaceRecord> faces =
            segment != nullptr ? segment->view().faces : std::span<const format::FaceRecord>();
        if (geometry != nullptr && geometry->firstFace <= faces.size() &&
            geometry->faceCount <= faces.size() - geometry->firstFace) {
            return faces.subspan(geometry->firstFace, geometry->faceCount);
        }
        return read != nullptr ? read->of(definition) : std::span<const format::FaceRecord>();
    };
    const bool stale = madeForAnother(shown.layer, files[d].facts);
    shown.report = resolveLayer(shown.layer, *addresses_[d], stale, records, meshes_);
    const std::span<const Shown> before(layers_.data(), usize(&shown - layers_.data()));
    findOverlaps(before, shown, document.model());
    return {shown.layer.id, reportJson(shown.layer, d, *shown.report)};
}

} // namespace geo::annotate
