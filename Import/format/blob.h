// The on-disk cache format. A cache file is a header followed by segments. Each segment stands
// alone, so it can be mapped and shown as soon as it is written, which is how a file appears while
// it imports. Reading a finished file takes the same path: the header lists its segments.
//
// A segment is mapped read-only and wrapped directly in a Metal buffer, so geometry exists once in
// memory and is backed by a clean file. Segments start and end on 16 KB boundaries, the page size
// on Apple silicon. Everything is little-endian.
#pragma once

#include "base/types.h"
#include "format/gpu_records.h"

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace geo::format {

inline constexpr std::array<char, 8> kMagic = {'G', 'E', 'O', 'B', 'L', 'O', 'B', '\0'};
inline constexpr std::array<char, 8> kSegmentMagic = {'G', 'E', 'O', 'S', 'E', 'G', 'M', '\0'};
// 5: definitions say whether every face is planar (kDefinitionFlat).
// 6: the file's own ids: nodes and occurrences say what placed them, and models carry the tables
//    that name parts and the faces of merged bodies (ADR 0020).
inline constexpr u32 kVersion = 6;
// How a mesh file (STL) is made into a cache, apart from the format: a new revision imports every
// mesh file again, and leaves STEP files' caches be. Cache keys carry it for mesh files only, by
// their extension, and only above 0, so a key made before it is the same (ADR 0011).
// 1: noise islands join the surface around them (RegionOptions::islandTriangles).
// 2: triangles know their numbers in the file (SectionKind::TriangleSources). Neither 1 nor 2 was
//    released apart; 2 leaves out the caches development builds made at 1.
inline constexpr u32 kMeshImportRevision = 2;
inline constexpr usize kAlignment = 16384;
inline constexpr usize kMaxSegments = 512;
inline constexpr usize kMaxSections = 14;
inline constexpr usize kSectionAlignment = 16;
inline constexpr u32 kNoParent = 0xFFFFFFFF;
/// A triangle whose number in its file is not known.
inline constexpr u32 kNoTriangleSource = 0xFFFFFFFF;
/// A packed vertex whose point is not known.
inline constexpr u32 kNoVertexSource = 0xFFFFFFFF;

enum class SectionKind : u32 {
    // The model: what the file contains. A file has one model, usually ahead of its geometry.
    DefinitionInfos = 1,
    Occurrences = 2,
    Nodes = 3,
    Strings = 4,
    // Geometry for some of the model's definitions.
    Definitions = 5,
    Meshlets = 6,
    Vertices = 7,
    HighBits = 8,
    Triangles = 9,
    Faces = 10,
    ModelInfo = 11,
    EdgeSegments = 12,
    EdgeChunks = 13,
    // The file's own ids, in the model's segment. See "Source ids" below.
    Usages = 14,
    DefinitionSources = 15,
    BodyFaces = 16,
    FaceIds = 17,
    // A mesh file's: each triangle's number in the file, parallel to Triangles, or
    // kNoTriangleSource. Read on demand, a few at a time, and never by the GPU, so it is last in
    // its segment, and where it fills a page, it starts on one, and the segment's GPU bytes end
    // where it begins (gpuBytes).
    TriangleSources = 18,
    // A mesh request's (mesh_request.h): each packed vertex's point in its mesh, parallel to
    // Vertices, or kNoVertexSource. Read by the CPU alone, to colour a mesh by values given for
    // its points, so it trails the GPU's sections, before any TriangleSources (gpuBytes). Older
    // readers skip it.
    VertexSources = 19,
    // The model's: each face's kind of surface (SurfaceKind), one byte a face, definition by
    // definition in the model's order, each definition's faceCount of them. A file that says none
    // has none. Older readers skip it.
    FaceKinds = 20,
};

/// A face's kind of surface, as the file gives it (FaceKinds).
enum class SurfaceKind : u8 {
    Unknown = 0,
    Plane,
    Cylinder,
    Cone,
    Sphere,
    Torus,
    Revolution,
    Extrusion,
    BSpline,
    Offset,
    Other,
};

/// Its name in the protocol ("plane", "bspline", …), or empty for Unknown and any other value.
std::string_view surfaceKindName(u8 kind);

struct SegmentEntry {
    u64 offset;
    u64 size;
};
static_assert(sizeof(SegmentEntry) == 16);

struct Header {
    std::array<char, 8> magic;
    u32 version;
    u32 segmentCount;
    u64 fileSize;
    std::array<u8, 16> sourceHash;
    std::array<SegmentEntry, kMaxSegments> segments;
};
static_assert(sizeof(Header) <= kAlignment);
// The page reads the hash there from a cache file its importer wrote (Web/viewer/import-worker.js).
static_assert(offsetof(Header, sourceHash) == 24);

/// Offsets are from the start of the segment.
struct SectionEntry {
    u32 kind;
    u32 stride;
    u64 offset;
    u64 size;
};
static_assert(sizeof(SectionEntry) == 24);

struct SegmentHeader {
    std::array<char, 8> magic;
    u32 version;
    u32 sectionCount;
    u64 size;
    std::array<SectionEntry, kMaxSections> sections;
};

/// ModelInfo flags.
enum : u32 {
    /// Nodes and occurrences carry the file's ids (`sourceId`), and the model has its usages.
    kModelSourceIds = 1u << 0,
    /// FaceRecord::sourceId is the file's id for each face, and merged bodies have theirs.
    kModelFaceIds = 1u << 1,
    /// Each face is one of the file's own surfaces, as a STEP file's are, rather than a group of a
    /// mesh's triangles. A smooth edge between two of them is a tangent edge of the part. Caches
    /// written before this flag say so by kModelSourceIds or a Body node: see facesAreSurfaces.
    kModelSurfaceFaces = 1u << 2,
};

/// Facts about the whole model. Zero tolerances mean the geometry cannot be refined, as for a mesh.
struct ModelInfo {
    double linearDeflection; // of level 0, in model units
    double angularDeflection;
    u32 maxLevel;
    u32 flags;
    u32 reserved[2];
};
static_assert(sizeof(ModelInfo) == 32);

/// What the model knows about a definition before its geometry exists. The face count fixes pick
/// ids up front, so they stay valid as geometry arrives in any order.
struct DefinitionInfo {
    std::array<float, 3> boundsMin; // estimated until geometry arrives
    std::array<float, 3> boundsMax;
    u32 faceCount;
    u32 flags;
};
static_assert(sizeof(DefinitionInfo) == 32);

struct OccurrenceRecord {
    std::array<float, 12> transform; // three columns of a 3x4 matrix, then translation
    u32 definition;
    u32 node;
    u32 color;    // RGBA8, or 0 for none
    u32 sourceId; // the file's id for the body placed: in STEP, its solid; 0 if none
};
static_assert(sizeof(OccurrenceRecord) == 64);

enum class NodeKind : u32 { Assembly = 0, Part = 1, Body = 2 };

/// One row of the assembly tree, in depth-first order, so a subtree is a range of rows.
struct NodeRecord {
    u32 parent; // kNoParent for a root
    u32 subtreeEnd;
    u32 firstOccurrence;
    u32 occurrenceEnd;
    u32 nameOffset; // into the strings
    u32 nameLength;
    u32 kind;
    u32 sourceId; // the file's id for what placed this node (see "Source ids"); 0 if none
};
static_assert(sizeof(NodeRecord) == 32);

/// Geometry for one definition, at one tessellation level. Meshlets address vertices and triangles
/// relative to `firstVertex` and `firstTriangle`. Edge segments address the same vertices, and edge
/// chunks address segments relative to `firstEdgeSegment`.
struct DefinitionRecord {
    std::array<float, 3> boundsMin;
    std::array<float, 3> boundsMax;
    std::array<float, 3> decodeScale;
    std::array<float, 3> boundsScale;
    u32 definition; // index into the model's definitions
    u32 level;      // tessellation level, higher is finer
    u32 flags;
    u32 faceCount;
    u32 firstMeshlet;
    u32 meshletCount;
    u32 firstVertex;
    u32 vertexCount;
    u32 firstHighBits; // parallel to the definition's vertices, if it is wide
    u32 firstTriangle;
    u32 triangleCount;
    u32 firstFace;
    u32 firstEdgeChunk;
    u32 edgeChunkCount;
    u32 firstEdgeSegment;
    u32 edgeSegmentCount;
};
static_assert(sizeof(DefinitionRecord) == 112);

/// Per face: where it came from and its own colour.
struct FaceRecord {
    u32 sourceId; // the file's id for the face if the model has kModelFaceIds; else 0, or for a
                  // mesh its region number
    u32 color;    // RGBA8, or 0 for none
};
static_assert(sizeof(FaceRecord) == 8);

// ---- Source ids ---------------------------------------------------------------------------------
//
// So that others can name what a file names (ADR 0020), a model keeps the file's own ids, the
// numbers after # in STEP. A node's sourceId is the entity that placed it:
// - a root: its product definition (or, in a file without products, its representation);
// - a component: its assembly usage (NEXT_ASSEMBLY_USAGE_OCCURRENCE);
// - a body: the mapped item that placed it, the outermost if mapped more than once; otherwise its
//   solid. An occurrence's sourceId is always its solid.
// The path of sourceIds from a root names one node. Faces are named by their ADVANCED_FACE ids,
// which the definition's FaceRecords hold for one solid, its first (DefinitionSources). A body
// merged into a definition first seen as another solid has its own face ids; usually the file
// copied the first solid's records, so each of its face ids is the first solid's plus the
// difference of the two solids' ids. Where that does not hold, BodyFaces lists them.

/// Every assembly usage whose id is at most `last`, and above the run before's, places `product`, a
/// product definition's id. `last` rises from run to run. Only the ids of usages are looked up, so
/// a run spans the other records between them, and runs need no starts.
struct UsageRun {
    u32 last;
    u32 product;
};
static_assert(sizeof(UsageRun) == 8);

/// A merged solid's face ids, where they are not a shift of its definition's (see above):
/// `faceCount` ids from `firstFaceId` in FaceIds, in the definition's face order. Sorted by solid,
/// then definition.
struct BodyFaces {
    u32 solid;
    u32 definition;
    u32 firstFaceId;
    u32 faceCount;
};
static_assert(sizeof(BodyFaces) == 16);

/// The section kinds, as indices: SectionKind's values run from 1 to 20.
inline constexpr usize kSectionKinds = 21;

/// Where a section lies in its segment, whether or not its bytes are in memory.
struct SectionPlace {
    u64 offset = 0; // bytes from the start of the segment
    u64 count = 0;  // records

    bool operator==(const SectionPlace&) const = default;
};

/// Whether a viewer reads a section on the CPU. The rest only the GPU reads, so a segment streamed
/// to the GPU keeps only these in memory.
bool readOnCpu(SectionKind kind);

/// Where each section's bytes are in memory, by SectionKind: null for one held elsewhere.
using SectionBytes = std::array<const u8*, kSectionKinds>;

/// A validated view of a segment. Every span points into it, or into the memory holding its
/// sections; a section held only on the GPU has an empty span and its place below.
struct SegmentView {
    std::span<const ModelInfo> modelInfo; // one record, in the model's segment
    std::span<const DefinitionInfo> definitionInfos;
    std::span<const OccurrenceRecord> occurrences;
    std::span<const NodeRecord> nodes;
    std::span<const char> strings;

    std::span<const DefinitionRecord> definitions;
    std::span<const Meshlet> meshlets;
    std::span<const PackedVertex> vertices;
    std::span<const u32> highBits;
    std::span<const u32> triangles;
    std::span<const FaceRecord> faces;
    std::span<const EdgeSegment> edgeSegments;
    std::span<const EdgeChunk> edgeChunks;

    // The file's own ids, in the model's segment.
    std::span<const UsageRun> usages;
    std::span<const u32> definitionSources; // one per definition, or none
    std::span<const BodyFaces> bodyFaces;
    std::span<const u32> faceIds;
    // Each face's SurfaceKind, in the model's segment, where the file says.
    std::span<const u8> faceKinds;

    // A mesh file's triangles' numbers, parallel to `triangles`, where they are in memory.
    std::span<const u32> triangleSources;
    // A mesh request's vertices' points, parallel to `vertices`.
    std::span<const u32> vertexSources;

    /// Every section's place, by SectionKind, including those held only on the GPU.
    std::array<SectionPlace, kSectionKinds> places{};
    /// The bytes from the segment's start a renderer needs: all but the triangles' and the
    /// vertices' sources.
    u64 gpuSize = 0;

    bool hasModel() const { return !modelInfo.empty(); }
    u32 modelFlags() const { return hasModel() ? modelInfo[0].flags : 0; }
    /// Whether a model's faces are a file's own surfaces (kModelSurfaceFaces). True as well for
    /// caches written before that flag by a STEP import: every sliced one has kModelSourceIds,
    /// and a whole-file one has Body nodes, which no mesh import writes. False for meshes.
    bool facesAreSurfaces() const;
    u64 count(SectionKind kind) const { return places[usize(kind)].count; }
    u64 offset(SectionKind kind) const { return places[usize(kind)].offset; }
};

/// The bytes from a segment's start a renderer needs: up to its triangles' sources where they are
/// last and start on a page, as written; otherwise all of it.
u64 gpuBytes(const SegmentHeader& header, u64 size);

/// Validates a finished file's header and returns its segment table.
bool parseHeader(std::span<const u8> file, std::span<const SegmentEntry>& segments,
                 std::string& error);

/// Validates a header from the start of a file that may still be arriving: `prefix` holds at least
/// the header's 16 KB. Returns the segment table, checked against the size the header declares,
/// which is also returned, so each segment can be read as soon as its bytes are in.
bool parseHeaderPrefix(std::span<const u8> prefix, std::span<const SegmentEntry>& segments,
                       u64& fileSize, std::string& error);

/// Validates `bytes` as a segment and fills `view`. A cache file is untrusted input, because the
/// sandboxed helper that writes it parses untrusted files and could have been compromised. So every
/// size and offset the viewer relies on is checked here, and shaders clamp what is too costly to
/// check per element.
bool parseSegment(std::span<const u8> bytes, SegmentView& view, std::string& error);

/// Validates a segment whose sections are held apart: `header` is a copy of its header, `size` its
/// size, and `bytes` where each section is in memory. Every section's layout is checked against the
/// header; every section read on the CPU must be in memory, and is validated as parseSegment does.
bool parseSegmentParts(const SegmentHeader& header, u64 size, const SectionBytes& bytes,
                       SegmentView& view, std::string& error);

} // namespace geo::format
