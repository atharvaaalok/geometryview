#include "annotate/layer_set.h"

#include "base/json.h"

#include <algorithm>
#include <string>

namespace geo::annotate {
namespace {

// A report lists at most this many targets that did not resolve, and this many things skipped,
// then how many more there were, so a report stays small whatever the layer.
constexpr usize kMaxListed = 1000;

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
    for (const Outcome& outcome : report.outcomes) {
        const Resolution& r = outcome.resolution;
        unread += r.unreadFaces.size();
        if (r.status == Status::Ok) {
            continue;
        }
        if (listed == kMaxListed) {
            ++more;
            continue;
        }
        ++listed;
        out.item().open('{');
        out.key("item").text(layer.items[outcome.item].id);
        out.key("emphasis").number(layer.items[outcome.item].emphasis[outcome.emphasis].index);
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
    }
    out.close(']');
    if (more != 0) {
        out.key("moreProblems").number(more);
    }
    if (unread != 0) {
        // Faces this viewer has not read yet, so neither found nor missing.
        out.key("unreadFaces").number(unread);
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
                                     const scene::Scene& scene) {
    const u32 d = shown.document;
    const scene::Document& document = scene.document(d);
    if (addresses_.size() <= d) {
        addresses_.resize(d + 1);
    }
    if (!addresses_[d]) {
        addresses_[d] = std::make_unique<Addresses>(document.model());
    }
    // Face records are read where the geometry keeps them in memory.
    const FaceRecords records = [&document](u32 definition) {
        const format::DefinitionRecord* geometry = document.geometry(definition);
        const scene::Segment* segment = document.geometrySegment(definition);
        if (geometry == nullptr || segment == nullptr) {
            return std::span<const format::FaceRecord>();
        }
        const std::span<const format::FaceRecord> faces = segment->view().faces;
        if (geometry->firstFace > faces.size() ||
            geometry->faceCount > faces.size() - geometry->firstFace) {
            return std::span<const format::FaceRecord>();
        }
        return faces.subspan(geometry->firstFace, geometry->faceCount);
    };
    const bool stale = madeForAnother(shown.layer, files[d].facts);
    shown.report = resolveLayer(shown.layer, *addresses_[d], stale, records);
    return {shown.layer.id, reportJson(shown.layer, d, *shown.report)};
}

} // namespace geo::annotate
