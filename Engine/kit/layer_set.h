// The annotation layers shown on what is open. Each is attached to one open file: the one its model
// names, else the first. It resolves once that file has finished opening, giving a report of how
// its targets resolved (Docs/api/annotations-1.md, "The report"). Layers last until everything
// closes.
#pragma once

#include "base/types.h"
#include "kit/layer.h"
#include "kit/names.h"
#include "scene/scene.h"

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace geo::kit {

/// What is known of an open file.
struct OpenFile {
    FileFacts facts;
    bool ready = false; // it has finished opening, its model and geometry all here
};

/// Face records read again from a file, where its geometry keeps none in memory: those of the
/// definitions asked for.
struct ReadFaces {
    std::vector<u32> definitions;                       // sorted
    std::vector<std::vector<format::FaceRecord>> faces; // parallel: empty where not found

    /// `definition`'s records, or none if they were not read.
    std::span<const format::FaceRecord> of(u32 definition) const;
};

/// Face records some layers need from a file, which its geometry doesn't keep in memory.
struct FaceRequest {
    u32 document = 0;
    std::vector<u32> definitions; // sorted
    std::vector<u32> layers;      // asking, by place among the layers shown
};

class LayerSet {
public:
    /// A layer's report, as JSON, to hand on.
    struct Reported {
        std::string id;
        std::string json;
    };

    /// Reads a document and shows it, replacing a layer with the same id. Returns its report at
    /// once if the document is refused (nothing then changes) or if its file is ready; otherwise
    /// the report comes from `resolveReady` once the file is.
    std::optional<Reported> set(std::string_view text, std::span<const OpenFile> files,
                                const scene::Scene& scene);
    /// Takes away the layer `id`, or every layer if `id` is empty. Returns whether any was shown.
    bool clear(std::string_view id);
    /// Shows or hides the layer `id`: hidden, it tones nothing and its items can't be focused, and
    /// it keeps its place and its report. Returns whether anything changed.
    bool setShown(std::string_view id, bool shown);
    /// The layers and their items as the Annotations card lists them, as JSON:
    /// {"layers": [{"id", "title", "shown", "resolved", "items": [{"id", "title", "tone",
    /// "problem"}]}]}, `problem` where a target of the item did not resolve.
    std::string listJson() const;
    /// Resolves the layers whose files have become ready, and returns their reports.
    std::vector<Reported> resolveReady(std::span<const OpenFile> files, const scene::Scene& scene);
    /// For the layers resolved whose faces could not be read, the geometry keeping no face records
    /// in memory, as in the page: the records they need, once per layer, by file.
    std::vector<FaceRequest> askForFaces();
    /// The layers of `request` wait on the read `read`: their reports come from `facesRead`,
    /// rather than with their faces unread. Returns their ids.
    std::vector<std::string> awaitFaces(const FaceRequest& request, u64 read);
    /// The read `read` has ended, with `faces`, which may be empty: resolves the layers that waited
    /// on it again, and returns their reports.
    std::vector<Reported> facesRead(u64 read, const ReadFaces& faces,
                                    std::span<const OpenFile> files, const scene::Scene& scene);
    /// Everything has closed: every layer goes, and with them what was read of the files.
    void closeAll();
    /// Whether meshes can be drawn, which takes an importer to pack them: where not, layers
    /// resolved from now on report each as `unsupported`. Not, at first.
    void setMeshesDrawn(bool drawn) { meshes_ = drawn; }

    bool empty() const { return layers_.empty(); }
    usize size() const { return layers_.size(); }

    struct Shown {
        Layer layer;
        u32 document = 0;
        std::optional<Report> report; // once resolved
        bool askedForFaces = false;   // once only
        u64 readingFaces = 0;         // the read it waits on
        bool hidden = false;
    };
    const std::vector<Shown>& layers() const { return layers_; }

private:
    Reported resolve(Shown& shown, std::span<const OpenFile> files, const scene::Scene& scene,
                     const ReadFaces* read = nullptr);

    std::vector<Shown> layers_;
    std::vector<std::unique_ptr<Addresses>> addresses_; // per document, made on first need
    bool meshes_ = false;
};

/// A refused document's report: why, and its id if it got that far.
std::string refusalJson(std::string_view id, std::string_view why);
/// A resolved layer's report.
std::string reportJson(const Layer& layer, u32 document, const Report& report);

} // namespace geo::kit
