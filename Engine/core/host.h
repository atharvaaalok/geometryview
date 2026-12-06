// What the engine's core needs from the platform it runs on: time, frames, imports, and a way to
// tell the app what changed. The Mac engine provides it with a thread, a display link and import
// processes; the universal viewer will provide it with the browser's frame loop and Web Workers.
#pragma once

#include "base/types.h"
#include "engine.h"
#include "gallery/display.h"
#include "model/visibility.h"
#include "scene/segment.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace geo::engine {

/// How an import or refinement ended.
struct ImportResult {
    ImportResult() = default;
    ImportResult(bool ok, bool fromCache, std::string message, std::string blobPath)
        : ok(ok), fromCache(fromCache), message(std::move(message)), blobPath(std::move(blobPath)) {
    }

    bool ok = false;
    bool fromCache = false;
    std::string message;  // why it failed
    std::string blobPath; // its cache file, if it has one
    // What the host knows of the file itself, to tell whether a layer was made for it.
    std::optional<u64> sourceBytes;
    std::optional<std::array<u8, 16>> sourceHash; // XXH3-128, as the cache file's header keeps it
};

/// What the app reads of the selection, and the counts it shows.
struct Summary {
    GeoSelectionSummary selection{0, 0, 0, GEO_NO_NODE, GeoSelectFaces, 0, false};
    u32 selectedOccurrences = 0;
    u32 hiddenOccurrences = 0;
};

class Host {
public:
    virtual ~Host() = default;

    /// Monotonic seconds.
    virtual double now() const = 0;
    /// Whether the user asked for less motion, which makes camera flights and fades instant.
    virtual bool reduceMotion() const = 0;

    /// Starts or stops the frame clock, which calls `Core::frame` while running.
    virtual void runFrames(bool running) = 0;
    /// Calls `Core::refinementDue` after `delaySeconds`, replacing any earlier request.
    virtual void scheduleRefinement(double delaySeconds) = 0;

    /// Imports a file for the document `token`. Results arrive through the core's `addSegment`,
    /// `importProgress` and `importFinished`, on the core's own thread.
    virtual void startImport(u64 token, const std::string& path) = 0;
    /// Imports `definitions` of an open file again at `level`, finer, ending in
    /// `refinementFinished`. One runs at a time.
    virtual void startRefinement(u64 token, const std::string& path, u32 level,
                                 std::vector<u32> definitions) = 0;
    /// Whether this host can pack annotation meshes, with `packMeshes`. Where not, each mesh is
    /// reported `unsupported`.
    virtual bool packsMeshes() const { return false; }
    /// Packs annotation meshes, the bytes of a mesh request (format/mesh_request.h), into a scene
    /// document, as an import does a file: results arrive as an import's do, for `token`, and
    /// `cancelImport` abandons it.
    virtual void packMeshes(u64 token, std::vector<u8> request) {
        (void)token;
        (void)request;
    }
    /// Abandons a document's import, or the refinement, whose results are then ignored anyway.
    virtual void cancelImport(u64 token) = 0;
    virtual void cancelRefinement() = 0;
    /// Trims the cache to its budget, sparing the files open now.
    virtual void evictCache(std::vector<std::string> keep) = 0;
    /// Reads the face records of `definitions` from the cache file of the open file at `path`
    /// again, where the geometry keeps none in memory, as in the page, ending in the core's
    /// `facesRead` with `read`. Returns false where they can't be read; a host whose geometry keeps
    /// its face records in memory is never asked.
    virtual bool readFaces(u64 read, const std::string& path, std::vector<u32> definitions) {
        (void)read;
        (void)path;
        (void)definitions;
        return false;
    }

    /// Reads `length` bytes at `offset` of the open file at `path` itself, with `source`, or else
    /// of its cache file, ending in the core's `bytesRead` with `read`, never within this call.
    /// Returns false where they can't be read. Triangle mode reads a triangle's number in its file
    /// this way where its cache file isn't in memory, and its corners from the file.
    virtual bool readBytes(u64 read, const std::string& path, bool source, u64 offset, u32 length) {
        (void)read;
        (void)path;
        (void)source;
        (void)offset;
        (void)length;
        return false;
    }

    /// Tells the app something happened.
    virtual void emit(const GeoEvent& event) = 0;
    /// Hands the app a document's tree, or takes them all back when everything closes.
    virtual void publishModel(u32 document, std::shared_ptr<scene::Segment> model) = 0;
    virtual void clearModels() = 0;
    /// Each occurrence's swatch colour in global order, and each document's first occurrence.
    virtual void publishSwatches(std::vector<u32> swatches, std::vector<u32> bases) = 0;
    /// Each tree node's state, per document.
    virtual void publishNodeStates(std::vector<std::vector<model::NodeVisibility>> states) = 0;
    virtual void publishSummary(const Summary& summary) = 0;
    /// Triangle mode: the selected triangles, in the order clicked, and the one under the pointer.
    virtual void publishTriangles(std::vector<GeoTriangleInfo> selected,
                                  std::optional<GeoTriangleInfo> hovered) {
        (void)selected;
        (void)hovered;
    }
    /// The focused item's detail card as laid out, its height in points, and its facts as its Copy
    /// gives them (annotate::factsText); null once nothing is focused. Copy what you keep: it
    /// changes with the next layout. Optional.
    virtual void publishDetail(const gallery::Display* detail, float height,
                               std::string_view facts) {
        (void)detail;
        (void)height;
        (void)facts;
    }

    /// The Programs view as laid out, its height in points; null while no program declares
    /// anything. Copy what you keep. Optional.
    virtual void publishPrograms(const gallery::Display* programs, float height) {
        (void)programs;
        (void)height;
    }

    /// Notes memory use at a moment worth knowing, when tracing. Optional.
    virtual void traceMemory(const char* label) { (void)label; }
};

} // namespace geo::engine
