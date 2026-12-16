// Runtime records shared by the renderer and its shaders. This header compiles as both C++ and
// Metal Shading Language, so the two can never disagree about a layout.
#pragma once

#include "format/gpu_records.h"
#ifdef __METAL_VERSION__
#include <simd/simd.h>
#else
#include "base/simd.h"
#include <cstddef>
#endif

#ifdef __METAL_VERSION__
#define GEO_DEVICE_POINTER(Type) const device Type*
#else
#define GEO_DEVICE_POINTER(Type) uint64_t
#endif

enum SurfaceLimits : unsigned {
    kBatchMeshlets = 32,
    // One dispatch of 120k threadgroups was seen to draw nothing, so draws stay well below that.
    kMaxBatchesPerDraw = 4096,
    kTileSize = 16, // 4x MSAA does not support 32x32 tiles
};

// Section planes cut the model; caps are drawn where the cut opens a closed part.
enum SectionLimits : unsigned {
    kMaxSectionPlanes = 6,
};

// The body tag's top bit, set on section caps, so outlines can tell a cut face from its part.
enum TagBits : unsigned {
    kTagCap = 0x80,   // in red: a section cap
    kTagShell = 0x80, // in green: the see-through shell, rather than a ghost
    kTagValues = 126, // tags run from 1 to this
    // A body with no outline of its own, a drawing's mesh drawn with `outline: false` or its own
    // edges (kStateNoOutline): a line at its border is the other body's, drawn only where that one
    // is in front.
    kTagQuiet = 127,
    // In green, below the shell bit: a ghost with a skin, which dims what is behind it. A ghost's
    // own tag then runs from 1 to kGhostTagValues, or is kGhostTagQuiet.
    kTagSkin = 0x40,
    kGhostTagValues = 62,
    kGhostTagQuiet = 63,
};

// An occurrence's look index has its top bit set when the occurrence is part of the shell that
// see-through fades.
enum LookBits : uint32_t {
    kLookShell = 0x8000,
    kLookIndex = 0x7FFF,
};

// Above a face's own flags, bits 3 to 5 of its byte carry the tone an annotation layer gives it,
// 0 for none, and the face takes that tone's look (ADR 0020). Only a composed copy of the state
// the renderer is given has them.
enum FaceToneBits : uint32_t {
    kFaceToneShift = 3,
    kFaceToneCodes = 0x7,
    // Above the tone, a face an extension lights, as hover lights a part (ADR 0023).
    kFaceLit = 1u << 6,
};

// The see-through layers, drawn in turn by the surface functions.
enum ShellLayer : uint32_t {
    kShellNone = 0,  // opaque surfaces, leaving out the shell while it is faded
    kShellBack = 1,  // the shell's far walls, held behind everything
    kShellDepth = 2, // the shell's nearest front faces, into depth only
    kShellFront = 3, // those faces again, blended once
};

enum BufferIndex : unsigned {
    kBufferFrame = 0,
    kBufferDefinitions = 1,
    kBufferOccurrences = 2,
    kBufferBatches = 3, // bound from a draw's own first batch
    kBufferOpened = 4,  // a bit per occurrence: opened, so drawn with the opened batches
    kBufferOccurrenceState = 5,
    kBufferFaceState = 6,
    kBufferMeshletRefs = 7,
    kBufferStyle = 8,
    kBufferPalette = 9, // three RGBA8 texels per look
    kBufferLooks = 10,  // a 16-bit look per occurrence
    kBufferMarks = 11,  // annotation marks, MarkSegment
    kBufferCount = 12,
};

enum TextureIndex : unsigned {
    kTexturePickIds = 0,
    kTexturePickDepths = 1,
    kTextureTags = 2,
    kTextureAo = 3,     // half resolution
    kTextureShadow = 4, // half resolution
};

enum AttachmentIndex : unsigned {
    kAttachmentColor = 0,
    kAttachmentId = 1,
    kAttachmentDepth = 2,
    // Ink coverage of feature edges, kept apart from colour so overlapping segments take the
    // larger coverage rather than inking twice: r creases, g ghost lines, b highlights.
    kAttachmentInk = 3,
    // Which body a pixel shows, as a small tag that differs between neighbours: r for solid
    // surfaces and g for ghosts in front of them. Outlines are drawn where tags change.
    kAttachmentTags = 4,
    // With a section open, which closed bodies the cut plane lies inside at each sample: every
    // surface behind the cut toggles the bit of its body's place (OccurrenceTie), and the bits that
    // end set are the places of those that hold the point.
    kAttachmentParity = 5,
};

// One per definition. Geometry is addressed directly, so a scene can span several mapped files.
struct GpuDefinition {
    GEO_DEVICE_POINTER(Meshlet) meshlets;
    GEO_DEVICE_POINTER(PackedVertex) vertices;
    GEO_DEVICE_POINTER(uint32_t) highBits;
    GEO_DEVICE_POINTER(uint32_t) triangles;
    GEO_DEVICE_POINTER(EdgeSegment) edgeSegments;
    GEO_DEVICE_POINTER(EdgeChunk) edgeChunks;
    simd_float3 boundsMin;
    simd_float3 decodeScale;
    simd_float3 boundsScale;
    float boundsStep; // the largest component of boundsScale
    uint32_t flags;
    uint32_t vertexCount; // for clamping what a cache file says, which is untrusted
    uint32_t faceCount;
    // How far its edges move toward the eye, in its own units: twice its tessellation's chord
    // error, so a line on a curved face is not hidden by the facets beside it. Zero when flat.
    float edgeLift;
};

// One placed instance of a definition.
struct GpuOccurrence {
    simd_float4 rows[3]; // a 3x4 transform by rows
    uint32_t definition;
    uint32_t idBase;     // pick ids of this occurrence start here
    uint32_t shellGroup; // which separate assembly see-through classifies it with, 0 for none
    uint32_t flags;      // OccurrenceFlags, and above them the occurrence's tie
};

// Set by the renderer in each definition's flags, above those a cache file gives (gpu_records.h),
// and cleared from what the file says: the definition's faces are a file's own surfaces, so its
// smooth edges are tangent edges, drawn lightly (scene::Document::surfaceFaces).
enum RendererDefinitionFlags : uint32_t {
    kDefinitionTangentEdges = 1u << 31,
};

enum OccurrenceFlags : uint32_t {
    // An annotation layer's mesh, drawn as a part is, but never classified for see-through.
    kOccurrenceAnnotation = 1u << 0,
};

// An occurrence's tie (render/ties.h), in its flags above the one it has of its own. From the first
// shift, its place in a cut: the bit its closed surfaces toggle in a section's count, which no body
// sharing its space toggles. From the next, its rank in a byte, and how far it gives way along its
// normals, in world units, as a half float in the top two.
enum OccurrenceTie : uint32_t {
    kOccurrencePlaceShift = 3,
    kCapPlaces = 32,
    kOccurrenceTieShift = 8,
    kMaxTieRank = 0xFF,
};

// Flags shared by occurrences and faces. A face shows its own flags combined with its occurrence's.
enum StateFlags : uint32_t {
    kStateHidden = 1u << 0,
    kStateGhost = 1u << 1,
    kStateSelected = 1u << 2,
    // Occurrence only, and only in a composed copy: lit as hover lights a part, as an extension's
    // appearance gives it (ADR 0023). A face's is kFaceLit.
    kStateLit = 1u << 3,
    // Occurrence only: some face has its own flag, so the per-face page must be read.
    kStateFaceHidden = 1u << 4,
    kStateFaceGhost = 1u << 5,
    kStateFaceSelected = 1u << 6,
    // Occurrence only, and only in a composed copy: a drawing's mesh coloured by its field, whose
    // look says where its values and its map are in the palette (LookState::setMeshFields).
    kStateField = 1u << 7,
    // Occurrence only, and only in a composed copy: fainter by an opacity of its own, which its
    // look holds, as an extension's appearance or a drawing's mesh gives it. Drawn with the ghosts,
    // blended, but picked as a solid part is; where the person ghosts it too, the two multiply.
    kStateFaded = 1u << 8,
    // Occurrence only, and only in a composed copy: a drawing's mesh drawn with `cap: false`,
    // opened as a part with a face hidden is (below), though none is.
    kStateOpen = 1u << 9,
    // Occurrence only, and only in a composed copy: the edge pass draws none of its edges, as for
    // a drawing's mesh whose edges are its own strokes, or none.
    kStateNoEdges = 1u << 10,
    // Occurrence only, and only in a composed copy: no outline of its own (kTagQuiet).
    kStateNoOutline = 1u << 11,
    // A composed copy's, with kStateLit or a face lit: which of FrameUniforms.litColors lights it,
    // 0 for the style's hover colour.
    kStateLitColorShift = 12,
    kStateLitColorMask = 0x7u << 12,
    // A closed part with a face hidden or ghosted is opened: its inside shows through the gap, so
    // it draws both sides, as an open surface does, and has no cap where a section cuts it.
    kStateOpened = kStateFaceHidden | kStateFaceGhost | kStateOpen,
};

// Per occurrence: its own flags, and where its per-face bytes start. Occurrences with no face-level
// change point at a shared page of zeros.
struct OccurrenceState {
    uint32_t flags;
    uint32_t facePage;
};

// Up to kBatchMeshlets meshlets, culled together by one object thread. A large definition's
// batches cover consecutive meshlets of one occurrence. Small definitions' meshlets are packed from
// many occurrences into shared batches through MeshletRefs, so a million one-meshlet parts need
// 31k object threadgroups rather than a million, and the driver memory that scales with them.
enum BatchKind : uint32_t {
    kBatchRun = 0,    // meshlets [first, first + count) of `occurrence`
    kBatchPacked = 1, // MeshletRefs [first, first + count)
    // Or'd into a kind: a batch of the opened parts' list, drawn as open surfaces are. The closed
    // batches leave those parts out, and these draw only them.
    kBatchOpened = 1u << 8,
};

struct Batch {
    uint32_t kind;
    uint32_t occurrence;
    uint32_t first;
    uint32_t count;
};

struct MeshletRef {
    uint32_t occurrence;
    uint32_t meshlet;
};

// The view cube and scale bar, drawn over the model at the end of the main pass.
enum OverlayLimits : unsigned {
    kOverlayMaxQuads = 48,
    kAtlasWidth = 512,
    kAtlasLabelWidth = 144, // the label region's shape on a cube face, 3 to 1
    kAtlasLabelHeight = 48, // one row per cube face
    kAtlasGlyphWidth = 28,
    kAtlasGlyphHeight = 48, // one strip of cells below the labels
    kAtlasHeight = 6 * 48 + 48,
};

// Pick ids at and above this are the view cube's faces, far above any model's.
enum CubeIds : uint32_t {
    kCubeIdBase = 0xFFFFFF00u,
};

// Annotation marks (ADR 0020, decision 6): lines in a tone's colour, each stroke a screen-space
// quad, drawn after the ghosts in two passes against the scene's depth: where hidden, in the
// role's hidden pattern, then where seen, solid. Pick ids from kMarkIdBase are marks', one an
// annotation item, below the cube's.
enum MarkIds : uint32_t {
    kMarkIdBase = 0xFF000000u,
};

// FrameUniforms.markFocus while the item focused has no marks: every item's are another's.
enum MarkFocus : uint32_t {
    kMarkFocusElsewhere = 0xFFFFFFFFu,
};

// MarkSegment.flags: the tone, the role, and which stroke of its shape this is.
enum MarkFlags : uint32_t {
    kMarkToneMask = 0x7u, // annotate::Tone
    kMarkRoleShift = 3,   // annotate::Role, two bits
    kMarkRoleMask = 0x3u << 3,
    kMarkStrokeShift = 5, // MarkStroke, three bits
    kMarkStrokeMask = 0x7u << 5,
    kMarkSecond = 1u << 8, // the second of a pair of strokes: a cross's or an arrow's
    // A line's stroke runs on smoothly into the one before it, or after it, so it isn't carried
    // past that end to cover the joint, which would draw the joint twice and stretch its pattern.
    kMarkSmoothA = 1u << 9,
    kMarkSmoothB = 1u << 10,
    // Its item's disclosure: its strokes are left out while nothing is focused (its overview is
    // less than everything), or while another item is (its overview or its aside is less).
    kMarkHideIdle = 1u << 11,
    kMarkHideAside = 1u << 12,
    // An extension's drawing (ADR 0023): its own look, in MarkSegment.width, color and look, and
    // none of the kit's focus, so never left out or stepped back while an item is focused.
    kMarkOwn = 1u << 13,
    // With kMarkOwn: its colour is its tone's, with color's alpha as its opacity.
    kMarkToneColor = 1u << 14,
    // With kMarkOwn: anchored on the view, a and b in points from its top left, over the model.
    kMarkView = 1u << 15,
    // With kMarkOwn, in place of kMarkHideIdle: a dimension's line or arrow, drawn outside where
    // its line is too short on screen for its arrows inside (DimensionArrows).
    kMarkDimension = 1u << 11,
    // With kMarkOwn: it stands off its points on screen (MarkStand), square to the line from a to
    // b, toward the side facing up the screen, by its offset: a dimension's, or a line's.
    kMarkStandShift = 16, // MarkStand, two bits
    kMarkStandMask = 0x3u << 16,
    kMarkOffsetShift = 18, // its offset, in quarter points, signed, in the fourteen bits above
};

// How a stroke stands off its points (kMarkStandMask).
enum MarkStand : uint32_t {
    kStandNone = 0,
    kStandLine = 1,  // both ends moved by the offset
    kStandFromA = 2, // an extension line out from a, from a gap off it to just past the offset
    kStandFromB = 3, // the same from b
};

enum MarkStroke : uint32_t {
    kStrokeLine = 0,  // from a to b, in the role's pattern
    kStrokeCross = 1, // a point's ×, about a, two strokes
    kStrokeAxis = 2,  // a centre line from a to b, carried a little past both ends
    kStrokeEndOn = 3, // an axis from a to b seen end on: a centre cross, two strokes about a
    kStrokeArrow = 4, // an arrowhead at a, pointing away from b, two strokes
    kStrokeDot = 5,   // a point drawn as a shape about a, `width` points across (MarkDotShape)
    kStrokeNone = 7,  // draws nothing: a MarkPattern among the segments
};

// An own mark's look word (MarkSegment.look): its pattern, how it shows where the model hides it,
// a dot's shape, and how far it is lifted toward the eye.
enum MarkLookBits : uint32_t {
    kMarkPatternMask = 0xFFFFu, // its MarkPattern's place in the marks buffer, plus one; 0 solid
    kMarkHiddenShift = 16,      // MarkHidden, two bits
    kMarkHiddenMask = 0x3u << 16,
    kMarkDotShift = 18, // MarkDotShape, two bits
    kMarkDotMask = 0x3u << 18,
    kMarkBiasShift = 20, // toward the eye, in quarter points, twelve bits
    kMarkBiasMask = 0xFFFu << 20,
};

// A dimension's arrows (kStrokeArrow), in points: each kArrowPoints long, turned 18 degrees either
// side of its line. Two fit inside a line at least kArrowsInsidePoints long on screen, with room
// between them; in a shorter one, a drawing's go outside it, pointing in, and its line runs on
// kDimensionStubPoints past each (kMarkDimension).
enum DimensionArrows : uint32_t {
    kArrowPoints = 9,
    kArrowsInsidePoints = 22,
    kDimensionStubPoints = 6,
};

// How an own mark shows where the model hides it.
enum MarkHidden : uint32_t {
    kHiddenDashed = 0, // dashed, at half its opacity, as the style draws a hidden line
    kHiddenHide = 1,   // not at all
    kHiddenFaint = 2,  // in its own pattern, at a third of its opacity
    kHiddenOver = 3,   // as where seen, over the model
};

enum MarkDotShape : uint32_t {
    kDotDisc = 0,
    kDotSquare = 1,
    kDotDiamond = 2,
};

enum MarkRole : uint32_t {
    kRoleFeature = 0,
    kRoleLimit = 1,
    kRoleMeasure = 2,
    kRoleResult = 3,
};

struct MarkSegment {
    simd_float4 a;  // xyz in world units, then the length along its line to a
    simd_float4 b;  // xyz in world units; w is its width in points, with kMarkOwn, 0 for its role's
    uint32_t flags; // MarkFlags
    uint32_t mark;  // its item among the marks: its pick id less kMarkIdBase
    uint32_t color; // with kMarkOwn: RGBA8, red in the low byte, not premultiplied
    uint32_t look;  // with kMarkOwn: MarkLookBits
};

// A dash pattern an own mark gives (its look's kMarkPatternMask), kept at the start of the marks
// buffer, before the segments, where it draws nothing: up to four stretches on, each from a start
// to an end in points, over a period.
struct MarkPattern {
    simd_float4 on0; // the first two stretches: start, end, start, end
    simd_float4 on1; // the next two; an end at or before its start is none
    uint32_t flags;  // kStrokeNone << kMarkStrokeShift, as a segment's
    float period;    // points; 0 for none, solid
    // A dimension's side (protocol-2.md, "A dimension"): a unit direction in the world, which it
    // stands off toward on screen in place of up, as two snorm16 each: x and y, then z and 1. All
    // 0 for none.
    uint32_t sideXY;
    uint32_t sideZ;
};
#if !defined(__METAL_VERSION__)
static_assert(sizeof(MarkPattern) == sizeof(MarkSegment) &&
                  offsetof(MarkPattern, flags) == offsetof(MarkSegment, flags),
              "a pattern stands among the segments");
#endif

// Triangle mode (ADR 0021): a mesh's triangle lit up, hovered or selected, drawn as a tinted fill
// and its three sides. Its corners are in its definition's space, placed by its occurrence.
struct TriangleMark {
    simd_float4 a, b, c; // xyz; w unused
    uint32_t occurrence; // global index
    uint32_t flags;      // TriangleMarkFlags; none for a mark not drawn
    uint32_t pad0;
    uint32_t pad1;
};

enum TriangleMarkFlags : uint32_t {
    kTriangleMarkHovered = 1u << 0,
    kTriangleMarkSelected = 1u << 1,
};

// A ray test for the triangle under the pointer, on the GPU, since a streamed scene keeps no
// triangles in memory: the line through `origin`, the point drawn at the pixel, along `direction`,
// both in definition space. Of the triangles of `face` it meets, the one nearest `origin` wins.
// No vec3s, so WGSL lays it out the same.
struct TriangleQuery {
    simd_float4 origin;    // xyz; w unused
    simd_float4 direction; // xyz, unit; w unused
    uint32_t face;         // within the definition
    uint32_t occurrence;   // global index
    uint32_t definition;   // global index
    uint32_t meshletCount; // the definition's, as drawn
    uint32_t serial;       // echoed by the answer
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
};

// What the test found. `best` and `winner` are reduced atomically: the winning distance's bits,
// a float at least 0, then the least triangle at that distance, within the definition's.
struct TriangleAnswer {
    uint32_t best;   // ~0 for none
    uint32_t winner; // ~0 for none
    uint32_t serial;
    uint32_t found; // 1 when a triangle was found, and `mark` is it
    TriangleMark mark;
};

// Threads in a ray test's workgroup, one meshlet each.
#define TRIANGLE_QUERY_GROUP 64

enum OverlayBufferIndex : unsigned {
    kOverlayUniforms = 0,
    kOverlayQuads = 1,
};

// A focused item's detail view (ADR 0022 #7), drawn after the composite: its finished frame, pixel
// for pixel, into `rect` of the view, from the top left.
struct DetailUniforms {
    simd_float4 rect;     // left, top, right, bottom, whole pixels
    simd_float2 viewport; // pixels
    simd_float2 pad;
};

// A screen-space rectangle in pixels, from the top left. Solid if uv.z < 0, else coverage from the
// atlas region uv.xy to uv.zw tints it.
struct OverlayQuad {
    simd_float2 origin;
    simd_float2 size;
    simd_float4 uv;
    simd_float4 color;
};

struct OverlayUniforms {
    simd_float3x3 viewRotation; // world to view, so the cube turns with the camera
    simd_float2 viewport;       // pixels
    simd_float2 cubeCenter;     // pixels
    float cubeHalf;             // half the cube's edge, in pixels
    float lineWidth;            // the ink edge, in pixels
    uint32_t cubeHover;         // face index plus one, or zero
    uint32_t quadCount;
};

// Labels, drawn after the composite, in pixels from the view's top left: glyphs from the labels'
// glyph atlas (render/label_glyphs.h), each a quad of its cell, and shapes drawn exactly, from
// their distance: pins, counts' discs and leaders. Halos draw first, every one's, then ink, so no
// halo covers its neighbour's ink.
enum LabelBufferIndex : unsigned {
    kLabelUniforms = 0,
    kLabelGlyphs = 1,
    kMaxLabelGlyphs = 65536, // drawn in a frame; a layout leaves the rest out
};

// What a quad whose cell is kLabelShapeBase or more draws, in place of a glyph. The first six are
// the tones' pins, in the order of the tones, strongest first: a tone shows by its shape as well
// as its colour.
enum LabelShape : uint32_t {
    kLabelShapeBase = 0x10000,
    kLabelTriangle = kLabelShapeBase, // its point up
    kLabelDiamond,
    kLabelSquare,
    kLabelCircle, // a count's disc too
    kLabelHexagon,
    kLabelRing,
    kLabelLine, // a leader, from `origin` to `end`
};

struct LabelGlyph {
    simd_float2 origin; // a glyph: its cell's top left; a shape: its centre; a line: its start
    simd_float2 end;    // a line: its end
    float scale;        // a glyph: pixels to its atlas's; a shape: its radius; a line: half-width
    float haloWidth;    // pixels round its ink that its halo reaches
    uint32_t cell;      // a glyph: its place in the atlas, in code point order; else a LabelShape
    uint32_t ink;       // RGBA8, red in the low byte, not premultiplied
    uint32_t halo;      // the ring round it, the same, or 0 for none
    // A glyph: its ink's bounds in the cell, kLabelInkBounds (label_glyphs.h). A shape: the colour
    // of its outline, half its halo's width inside its edge; 0 for none.
    uint32_t bounds;
};

struct LabelUniforms {
    simd_float2 viewport;  // pixels
    simd_float2 atlasSize; // atlas pixels
    simd_float2 cellSize;  // atlas pixels
    float range;           // atlas pixels the field holds either side of an edge, where it is 0, 1
    uint32_t columns;      // cells to an atlas row
    uint32_t glyphCount;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
};

// How ghosts draw: bit 0 a faint skin, bit 1 dashed edges.
enum GhostStyle : uint32_t {
    kGhostShell = 1,
    kGhostLines = 2,
    kGhostBoth = 3,
};

// What a render style sets for every shader, in encoded colour and in pixels. Built when the style
// or the display scale changes, not per frame.
struct StyleUniforms {
    simd_float3 sheetTop;
    simd_float3 sheetBottom;
    simd_float3 gridColor;
    simd_float3 grainTint;
    simd_float3 ink;
    simd_float3 hover;
    simd_float3 hideTint;
    simd_float3 shadowColor;
    simd_float3 lightExterior; // view space, for flat bands
    simd_float3 lightInterior; // view space, for the inside of an opened part
    simd_float3 sky;           // the studio, in linear radiance
    simd_float3 floor;
    simd_float3 key;
    simd_float3 band;
    simd_float3 fill;
    simd_uint4 selection; // three palette texels, as for a body
    simd_float2 strips;
    float vignette;
    float gridAlpha;
    float gridPitch; // pixels, or 0 for none
    float grain;     // 0 to 1
    float inkAlpha;
    float silhouette; // ink widths, pixels
    float partLine;
    float crease;
    float highlight;
    float ghostInk; // a ghost's outline, as a share of the ink
    float ghostAlpha;
    float ghostLineAlpha;
    float hoverAmount;
    float ao; // strength, 0 for none
    float shadowAlpha;
    float shadowSoft;   // blur radius, pixels
    float wobble;       // amplitude, pixels
    float wobblePeriod; // pixels
    float pixelsPerPoint;
    float sharpness;
    float exposure;
    float contrast;
    uint32_t ghostStyle;
    uint32_t shadowOn;
    float capInk;       // 0 hatches caps in the part's own dark tone, 1 in ink
    float metalDiffuse; // the share of diffuse light a metal keeps
    float fold;         // the ink of a body folding in front of itself, 0 for none
    float ghostLine;    // the width of a ghost's dashed lines, pixels
    float sheetAlpha;   // 1 for an opaque sheet; 0 leaves the background clear, premultiplied
    float triangleLine; // the width of each triangle's sides, while they are shown, pixels
    uint32_t toneLooks; // where annotation tones' looks start in the palette, then the quiet look
    // A tangent edge, where two of a part's surfaces meet smoothly: its width in pixels, 0 for
    // none, and its ink as a share of a crease's.
    float tangent;
    float tangentInk;
    // Each annotation tone's colour for marks, RGBA8 with red in the low byte (ToneTable.swatches).
    simd_uint4 toneSwatches[2];
};

struct FrameUniforms {
    simd_float4x4 viewProjection;
    simd_float3x3 viewRotation; // world to view, for lighting
    simd_float3 eye;
    simd_float3 right;
    simd_float3 up;
    simd_float3 forward;
    float halfWidth; // orthographic half extents
    float halfHeight;
    float tanHalfX; // perspective half-angle tangents
    float tanHalfY;
    float secHalfX; // reciprocal cosines, for sphere tests
    float secHalfY;
    uint32_t perspective;
    // Hover covers a range of ids, so a whole body or part lights up in those selection modes.
    uint32_t hoverFirst;
    uint32_t hoverEnd;
    uint32_t ghostPickable; // ghosts write ids, while the ghost tool is held, so a click restores
    uint32_t hoverHides;    // the hide tool is held, so hover shows what a click would hide
    simd_float2 viewport;   // pixels
    // How far every edge moves toward the eye at least, in points of depth at its distance: enough
    // for a line's own width across a concave crease, and for depth precision. Each definition
    // adds its chord error (GpuDefinition.edgeLift).
    float edgeFloor;
    float worldPerPixel; // orthographic, or at unit depth in perspective
    float depthNear;     // for turning stored depth back into distance
    float depthFar;
    float aoRadius;     // world units
    uint32_t aoSamples; // fewer while the view moves
    // The cast shadow: a high sun whose bearing follows the camera, so the shadow always falls
    // toward the viewer's lower left, onto a ground just below the model.
    simd_float3 lightTravel; // unit direction the light travels
    float ground;            // height of the ground along z
    float shadowVisibility;  // full from above, gone from below the ground
    // World planes: where dot(xyz, p) + w > 0 is cut away.
    simd_float4 sectionPlanes[kMaxSectionPlanes];
    // Each plane's stored depth across the screen, for drawing caps on the plane itself:
    // depth = x * ndc.x + y * ndc.y + z, where w is 1; w is 0 for a plane seen edge on.
    simd_float4 sectionDepths[kMaxSectionPlanes];
    uint32_t sectionPlaneCount;
    float seeThrough;       // k: 0 solid, 1 fully see-through
    uint32_t excludeShells; // classifying: leave out parts already found to be shell
    uint32_t classifyGroup; // classifying: draw only the occurrences of this group, or all for 0
    // Where this frame samples each pixel, from its centre, in pixels with y down. Zero but in
    // the WebGPU renderer's jittered samples, whose shaders move what Metal evaluates once per
    // pixel back to the centre.
    simd_float2 sampleOffset;
    // The annotation item focused, as MarkSegment.mark plus one, kMarkFocusElsewhere for one with
    // no marks, or 0: other items' marks step back, or show as their aside says.
    uint32_t markFocus;
    // 1 while the item focused is a drawing's (draw.focus): every other item's marks step back,
    // the drawings' too, but those on the view.
    uint32_t markFocusDrawn;
    // The colours extensions light parts in (kStateLitColorMask), RGBA8 with red in the low byte,
    // four to a vector: the first unused, a part lit without one taking the style's hover colour.
    simd_uint4 litColors[2];
    // How far behind a body of one rank the next is drawn (render/ties.h): in stored depth in an
    // orthographic view, or as a share of the distance in perspective. A little more than depths
    // of one plane differ by, worked out from different triangles.
    float tieStep;
    // In perspective, the distance at which a face is held back as steeply as any may be: nearer
    // ones by less, in proportion, so that the limit, too, is one for all of a plane.
    float steepAt;
};
