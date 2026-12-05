// Names a model's nodes and faces as the file names them (ADR 0020, decision 4): a node by the
// file's ids along its path from a root, or by names; every placement of a product or a solid; and
// faces by their ids. Every target resolves, or says why it did not. Nothing is guessed: a target
// that matches nothing, or more than one thing where one was meant, names nothing.
//
// The indexes are built on first use, so a model nobody names costs nothing.
#pragma once

#include "base/types.h"
#include "format/blob.h"

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace geo::annotate {

/// How a target fared. The names are those of Docs/api/annotations-1.md.
enum class Status : u8 {
    Ok,
    Missing,     // nothing has that id or name; `step` says where a path failed
    Ambiguous,   // a bare name matched several siblings; `count` says how many
    Stale,       // missing, in a layer made for another version of the file
    Unsupported, // the file keeps no ids of that kind
};
const char* statusName(Status status);

/// One step of a path by names: a name, and which of the siblings of that name, counting from 0 in
/// tree order, or kOnly for a name that must be the only one.
struct NameStep {
    static constexpr u32 kOnly = 0xFFFFFFFF;
    std::string name;
    u32 instance = kOnly;
};

/// What a target names: exactly one of `path`, `names` or `part`, and optionally faces of it.
struct Target {
    enum class Form : u8 { Occurrence, Names, Part };
    Form form = Form::Occurrence;
    std::vector<u32> path;       // Occurrence: the file's ids from a root
    std::vector<NameStep> names; // Names
    u32 part = 0;                // Part: a product definition's id, or a solid's
    std::vector<u32> faces;      // the faces' ids, or none for the whole of what is named
};

/// A face of an occurrence, as the engine numbers them: the face's index in the occurrence's
/// definition.
struct FaceRef {
    u32 occurrence;
    u32 face;
    bool operator==(const FaceRef&) const = default;
};

struct Resolution {
    Status status = Status::Ok;
    u32 step = 0;  // Missing or Ambiguous, by a path: the step that failed, from 0
    u32 count = 0; // Ambiguous: how many siblings matched there
    /// The nodes named, in tree order. A node names its whole subtree.
    std::vector<u32> nodes;
    /// With faces asked for: those found, by occurrence then face. Faces of the same id on several
    /// placements are each listed.
    std::vector<FaceRef> faces;
    /// The face ids asked for that no occurrence named has.
    std::vector<u32> missingFaces;
    /// The face ids not found because some body's face records are not in memory: its geometry has
    /// not arrived, or lives only on the GPU. Neither found nor missing.
    std::vector<u32> unreadFaces;
    /// The definitions whose face records those need, sorted.
    std::vector<u32> unreadDefinitions;
};

/// The frame of what `node` places: the transform of the geometry under it, if all of it shares
/// one, as a part's bodies do. An assembly whose parts are placed apart has none.
std::optional<std::array<float, 12>> nodeFrame(const format::SegmentView& model, u32 node);

/// A definition's face records, as its geometry gives them; empty if it has not arrived.
using FaceRecords = std::function<std::span<const format::FaceRecord>(u32 definition)>;

class Addresses {
public:
    /// `model` must outlive this.
    explicit Addresses(const format::SegmentView& model);

    /// Whether nodes and occurrences carry the file's ids.
    const format::SegmentView& model() const { return model_; }
    bool hasSourceIds() const { return (model_.modelFlags() & format::kModelSourceIds) != 0; }
    /// Whether faces carry the file's ids.
    bool hasFaceIds() const { return (model_.modelFlags() & format::kModelFaceIds) != 0; }

    /// A node's address: the file's ids from its root to it. Empty without source ids.
    std::vector<u32> pathOf(u32 node) const;

    /// What `target` names. `stale` says the layer was made for another version of the file, so a
    /// target that names nothing is Stale rather than Missing. `faceRecords` is needed only for a
    /// target with faces.
    Resolution resolve(const Target& target, bool stale = false,
                       const FaceRecords& faceRecords = {}) const;

    /// The node one path names: Ok with one node, or Missing or Ambiguous.
    Resolution byPath(std::span<const u32> path) const;
    Resolution byNames(std::span<const NameStep> names) const;
    /// Every placement of a product, by its product definition's id, or of a solid, by its id.
    Resolution byPart(u32 id) const;

    /// The product definition an assembly usage places. For an id that is not a usage's, any
    /// product or 0.
    u32 productOfUsage(u32 usage) const;

private:
    const format::NodeRecord& node(u32 n) const { return model_.nodes[n]; }
    /// A node's parent, so that roots sort first: 0 for a root, else the parent plus one.
    u32 parentKey(u32 n) const;
    void buildPathIndex() const;
    void buildPartIndex() const;
    /// The child of `parent` (kNoParent for the roots) placed by `id`: by its sourceId, or for a
    /// body by its solid. Otherwise fills `out` with why not, and returns false.
    bool childById(u32 parent, u32 id, u32 step, Resolution& out, u32& child) const;
    void resolveFaces(std::span<const u32> faceIds, const FaceRecords& faceRecords,
                      Resolution& out) const;
    /// The index of the face with id `id` in occurrence `o`'s definition, or 0xFFFFFFFF.
    u32 faceOf(u32 o, u32 id, const FaceRecords& faceRecords) const;

    const format::SegmentView& model_;

    // Built on first use, then only read. Not safe to use from two threads at once.
    mutable bool pathIndexed_ = false;
    mutable std::vector<u32> childStart_; // by parentKey: where its children start in children_
    // Each parent's children as (sourceId, node), sorted: by id, then in tree order.
    mutable std::vector<std::pair<u32, u32>> children_;
    mutable bool partIndexed_ = false;
    mutable std::vector<std::pair<u32, u32>> nodesOfProduct_;   // (product, node), sorted
    mutable std::vector<std::pair<u32, u32>> occurrenceSolids_; // (solid, occurrence), sorted
    // A definition's face ids, sorted, with each face's index: built per definition when asked.
    mutable std::vector<std::vector<std::pair<u32, u32>>> facesById_;
};

} // namespace geo::annotate
