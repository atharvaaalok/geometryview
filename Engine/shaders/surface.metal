// The surface pipeline: object-stage culling, wide mesh shading and shading.
//
// Rules that keep the Apple GPU's hidden surface removal working: no discard and no depth output on
// the opaque path, and varyings stay small. See Docs/PLAN.md. With a section open, the parity and
// cap draws come after the opaque surfaces, and the caps write depth.
#include "geometry.h"
#include "shared/gpu_types.h"
#include "sheet.h"
#include <metal_stdlib>
using namespace metal;

// The ghost pass reuses every stage, with this constant choosing which faces it keeps.
constant bool kGhostPass [[function_constant(0)]];
// With the ghost pass, the parts faded by an opacity of their own (kStateFaded) and not ghosted,
// drawn after the ghosts as they are, but writing pick ids: a faded part is picked as a solid one.
// Without it, the ghost pass keeps only the ghosts.
constant bool kFadedPass [[function_constant(15)]];
// Studio light with metal and roughness, rather than three flat bands.
constant bool kPhysical [[function_constant(1)]];
// The cast shadow: every solid face flattened onto the ground along the light.
constant bool kShadowPass [[function_constant(3)]];
// Section planes are on: geometry is clipped, and back faces seen through a cut are caps.
constant bool kSection [[function_constant(4)]];

// Classifying the shell: ids name occurrences rather than faces, and the peel pass keeps only the
// nearest surface of another part behind the one in front.
constant bool kOccurrenceIds [[function_constant(5)]];
constant bool kPeel [[function_constant(6)]];
// Which see-through layer this is. See ShellLayer.
constant uint kShellLayer [[function_constant(7)]];
// The opaque pass: each face is held back for the lines lying on it (decodeVertex).
constant bool kHoldsForLines [[function_constant(9)]];
// Each triangle's sides are inked, to show how the surface is tessellated (triangleInk).
constant bool kTriangleLines [[function_constant(10)]];
// A section's parity and cap passes. A cap shows where the view ray enters the kept region, and
// whether that point is inside a part is told by every surface behind it, out to infinity. So these
// passes are cut only by the planes the view enters through, never by those it leaves through, as
// the far sides of a box of planes are.
constant bool kCapPass [[function_constant(11)]];

// Whether a placed part lies wholly on the cut side of some section plane, so that none of it is
// kept: its box's reach along the normal, from its centre, is the normal in the part's own axes
// against the box's half sizes.
static inline bool cutAway(const device GpuDefinition& definition,
                           const device GpuOccurrence& occurrence, constant FrameUniforms& frame) {
    const float3 halfSize = definition.boundsScale * (65535.0 / 2.0);
    const float3 center = transformPoint(occurrence, definition.boundsMin + halfSize);
    for (uint k = 0; k < frame.sectionPlaneCount; ++k) {
        const float4 plane = frame.sectionPlanes[k];
        const float3 local = plane.x * occurrence.rows[0].xyz + plane.y * occurrence.rows[1].xyz +
                             plane.z * occurrence.rows[2].xyz;
        if (dot(plane.xyz, center) + plane.w > dot(abs(local), halfSize)) {
            return true;
        }
    }
    return false;
}

// Whether a section plane clips this pass.
static inline bool sectionClips(uint k, constant FrameUniforms& frame) {
    return k < frame.sectionPlaneCount && (!kCapPass || sectionEnters(frame.sectionPlanes[k], frame));
}
// How steep a face is reckoned at most, in depth across a pixel, when it is held back for lines.
constant float kSteepest = 8.0;
// How much more of that each rank of a tie is held back (heldBack): more than two faces of one
// plane differ by, whose normals are rounded apart where their parts are turned differently.
constant float kTieHold = 1.0 / 1024.0;
// How much steeper the far side of a part cut open is reckoned than it is (decodeVertex).
constant float kFarSteeper = 2.0;

// Set in a vertex's flags when its definition is not closed, or its closed part is opened by a
// hidden or ghosted face, so its back faces are its inside and a cut through it has no cap.
constant uint kFlagOpen = 0x80;
// Set when the occurrence is part of the see-through shell.
constant uint kFlagShell = 0x08;
// Set on a face ghosted on its own, in a part not ghosted whole. It keeps a skin in every ghost
// style: drawn as lines only, it would look hidden.
constant uint kFlagFaceGhost = 0x20;
// Set on an annotation's mesh.
constant uint kFlagAnnotation = 0x10;
// Set on a part or face an extension lights, as hover lights one (ADR 0023).
constant uint kFlagLit = 0x40;

// Where a point's shadow lands on the ground.
static inline float3 shadowOf(float3 p, constant FrameUniforms& frame) {
    const float height = p.z - frame.ground;
    return p + frame.lightTravel * (height / max(-frame.lightTravel.z, 1e-3));
}

struct SurfaceVertex {
    float4 position [[position]];
    float clip [[clip_distance, function_constant(kSection)]][kMaxSectionPlanes];
    // The depth as drawn, before the opaque pass holds faces back for lines (decodeVertex): what
    // picking, outlines and occlusion read.
    float depth [[center_no_perspective]];
    float3 normal;
    // How far along its map a drawing's field puts the point, 0 to 1, or below 0 for none.
    float field;
    uint id [[flat]];
    uint flags [[flat]]; // state flags in the low byte, the body's tag in the next, its look above
    uint place [[flat, function_constant(kCapPass)]]; // the body's in a cut (OccurrenceTie)
};

// What the fragment stage sees: the vertex without its clip distances.
struct SurfaceFragmentIn {
    float4 position [[position]];
    float depth [[center_no_perspective]];
    float3 normal;
    float field;
    uint id [[flat]];
    uint flags [[flat]];
    uint place [[flat, function_constant(kCapPass)]];
};

struct SurfaceOutput {
    float4 color [[color(kAttachmentColor)]];
    uint id [[color(kAttachmentId)]];
    float depth [[color(kAttachmentDepth)]];
    uint2 tags [[color(kAttachmentTags)]]; // the pipeline's write mask picks solid or ghost
};

// Indices only, to keep the payload small: in a run batch they are meshlets of `occurrence`, and
// in a packed batch they index the MeshletRefs.
struct Payload {
    uint visible[kBatchMeshlets];
    uint occurrence; // kNoOccurrence for a packed batch
    uint opened;     // 1 for the opened parts' batches: their back faces are their inside
};

constant uint kNoOccurrence = 0xFFFFFFFF;

static inline bool isVisible(const device Meshlet& m, const device GpuDefinition& definition,
                             const device GpuOccurrence& occurrence, constant FrameUniforms& frame,
                             bool opened) {
    const float3 center =
        boundsCenter(definition, occurrence, ushort3(m.centerX, m.centerY, m.centerZ));
    const float radius = float(m.radius) * definition.boundsStep;
    if (kShadowPass) {
        // Flattened along a light 75 degrees up, a sphere stretches by under 4%.
        return sphereInView(shadowOf(center, frame), radius * 1.05, frame);
    }
    if (!sphereInView(center, radius, frame)) {
        return false;
    }
    const float3 offset = center - frame.eye;
    if (kSection) {
        // Wholly on the cut side of a plane, it would be clipped away.
        for (uint k = 0; k < frame.sectionPlaneCount; ++k) {
            const float4 plane = frame.sectionPlanes[k];
            if (dot(plane.xyz, center) + plane.w > radius && sectionClips(k, frame)) {
                return false;
            }
        }
        // Counting the surfaces behind a cap needs all of every part reaching into what is kept,
        // but a part wholly cut away holds no cap, so it goes whole.
        if (kCapPass && cutAway(definition, occurrence, frame)) {
            return false;
        }
    }

    // An open surface shows both sides, so a normal cone proves nothing about it, nor about a part
    // opened by a hidden face; nor does it where back faces are drawn: as caps through a section,
    // and as the shell's far walls.
    if ((definition.flags & kDefinitionOpen) != 0 || opened || kSection ||
        kShellLayer == kShellBack) {
        return true;
    }
    const float3 axis = transformDirection(occurrence, float3(m.coneX, m.coneY, m.coneZ) / 127.0);
    const float cutoff = float(m.coneCutoff) / 127.0;
    if (frame.perspective != 0) {
        return dot(offset, axis) < cutoff * length(offset) + radius;
    }
    return dot(frame.forward, axis) < cutoff;
}

// Whether a pass draws anything of an occurrence. A face-level flag means faces must be checked one
// by one in the mesh stage.
static inline bool passKeeps(uint flags) {
    if ((flags & kStateHidden) != 0) {
        return false;
    }
    if (kShadowPass) {
        return (flags & (kStateGhost | kStateFaded)) == 0; // ghosts cast no shadow, nor fades
    }
    if (kGhostPass && kFadedPass) {
        return (flags & kStateFaded) != 0 && (flags & kStateGhost) == 0;
    }
    if (kGhostPass) {
        return (flags & (kStateGhost | kStateFaceGhost)) != 0;
    }
    return (flags & (kStateGhost | kStateFaded)) == 0;
}

[[object, max_total_threads_per_threadgroup(1),
  max_total_threadgroups_per_mesh_grid(kBatchMeshlets)]]
void surfaceObject(object_data Payload& payload [[payload]], mesh_grid_properties grid,
                   constant FrameUniforms& frame [[buffer(kBufferFrame)]],
                   const device GpuDefinition* definitions [[buffer(kBufferDefinitions)]],
                   const device GpuOccurrence* occurrences [[buffer(kBufferOccurrences)]],
                   const device Batch* batches [[buffer(kBufferBatches)]],
                   const device uint* openedBits [[buffer(kBufferOpened)]],
                   const device OccurrenceState* states [[buffer(kBufferOccurrenceState)]],
                   const device MeshletRef* refs [[buffer(kBufferMeshletRefs)]],
                   uint group [[threadgroup_position_in_grid]]) {
    // Each draw binds its batches from its own first one.
    const device Batch& batch = batches[group];
    // The opened parts' batches draw only them, and every other batch leaves them out. A part is
    // opened when its state says so and the bits made with this frame's batches agree: the state
    // is rewritten in place, so a frame in flight can see a part's new state with the old bits.
    // Then it draws as it was, once, rather than in neither list. Only a part with a hidden or
    // ghosted face reads its bit.
    const bool openedBatch = (batch.kind & kBatchOpened) != 0;
    const uint kind = batch.kind & ~uint(kBatchOpened);
    const auto drawnHere = [&](uint occurrence) {
        const uint flags = states[occurrence].flags;
        const bool opened = (flags & kStateOpened) != 0 &&
                            ((openedBits[occurrence / 32] >> (occurrence % 32)) & 1) != 0;
        return opened == openedBatch && passKeeps(flags);
    };
    uint count = 0;
    if (kind == kBatchRun) {
        if (drawnHere(batch.occurrence)) {
            const device GpuOccurrence& occurrence = occurrences[batch.occurrence];
            const device GpuDefinition& definition = definitions[occurrence.definition];
            for (uint i = 0; i < batch.count; ++i) {
                const uint index = batch.first + i;
                if (isVisible(definition.meshlets[index], definition, occurrence, frame,
                              openedBatch)) {
                    payload.visible[count++] = index;
                }
            }
        }
    } else {
        for (uint i = 0; i < batch.count; ++i) {
            const MeshletRef ref = refs[batch.first + i];
            if (!drawnHere(ref.occurrence)) {
                continue;
            }
            const device GpuOccurrence& occurrence = occurrences[ref.occurrence];
            const device GpuDefinition& definition = definitions[occurrence.definition];
            if (isVisible(definition.meshlets[ref.meshlet], definition, occurrence, frame,
                          openedBatch)) {
                payload.visible[count++] = batch.first + i;
            }
        }
    }
    payload.occurrence = kind == kBatchRun ? batch.occurrence : kNoOccurrence;
    payload.opened = openedBatch ? 1 : 0;
    grid.set_threadgroups_per_grid(uint3(count, 1, 1));
}

using SurfaceMesh = metal::mesh<SurfaceVertex, void, kMeshletMaxVertices, kMeshletMaxTriangles,
                                metal::topology::triangle>;

// A vertex's clip depth, held back for the lines on its face by the face's change in depth across
// `reach` pixels, as if it were `steeper` by that much more, and for the bodies that go before its
// own where their faces lie together, by its tie (render/ties.h).
//
// Two faces in one plane must come out at one depth however each is cut into triangles, so what is
// taken is the same all over a plane, or goes as the depth itself does: stored depth is then still
// linear across the screen, and every triangle of the plane agrees. In perspective that is stored
// depth's own slope, from the plane's distance to the eye. Sliding each vertex along its view ray
// instead was off by 250 to 1,900 times depth's precision from one triangle to another.
static inline float heldBack(float4 clip, float3 fromEye, float3 normal, float reach, float steeper,
                             uint occurrenceFlags, constant FrameUniforms& frame) {
    const float rank = float((occurrenceFlags >> kOccurrenceTieShift) & kMaxTieRank);
    const float give = as_type<half2>(occurrenceFlags).y;
    const float along = abs(dot(normal, frame.forward));
    const float across = sqrt(max(1.0 - along * along, 0.0));
    const float pixels = reach * (1.0 + kTieHold * rank) * frame.worldPerPixel;
    if (frame.perspective != 0) {
        const float plane = max(abs(dot(normal, fromEye)), 1e-6 * frame.steepAt);
        const float most = kSteepest / frame.steepAt;
        const float share = pixels * (clip.w * min(across / plane, most) + steeper) +
                            give * min(1.0 / plane, most) + rank * frame.tieStep;
        return clip.z * (1.0 - share);
    }
    const float steep = min(across / max(along, 1e-4), kSteepest) + steeper;
    const float back = pixels * steep + give / max(along, 1.0 / kSteepest);
    return clip.z - back / (frame.depthFar - frame.depthNear) - rank * frame.tieStep;
}

static inline SurfaceVertex
decodeVertex(const device Meshlet& m, const device GpuDefinition& definition,
             const device GpuOccurrence& occurrence, OccurrenceState state,
             const device uchar* faceStates, uint occurrenceIndex, uint look, bool opened,
             constant FrameUniforms& frame, constant StyleUniforms& style,
             const device uint* palette, uint index) {
    const uint vertexIndex = m.vertexOffset + index;
    const device PackedVertex& v = definition.vertices[vertexIndex];
    const float3 world = transformPoint(occurrence, decodePosition(definition, vertexIndex));
    const float3 normal = transformDirection(occurrence, decodeOctahedral(short2(v.octX, v.octY)));

    const uint face = m.faceBase + uint(v.localFace);
    const uint flags = faceFlags(state, faceStates, face);
    SurfaceVertex out;
    out.position = frame.viewProjection * float4(world, 1.0);
    // An opened part's inside, a face turned away from the eye, is drawn a hair behind where it
    // is. Where it lies on another part's face, as a shell resting on a lip or a sleeve around a
    // shaft, that face then shows, steadily, rather than the two taking turns pixel by pixel as the
    // view moves. By twice the chord error, which two parts' facets can cross by, and at least
    // half a pixel for depth precision. Only depth moves: the point slides along its own view ray,
    // so it covers the same pixels, and section planes cut it where they did. See ADR 0007.
    const float3 away = frame.perspective != 0 ? normalize(world - frame.eye) : frame.forward;
    float sink = 0.0;
    if (opened && !kShadowPass && dot(normal, away) > 0.0) {
        sink = max(definition.edgeLift * length(occurrence.rows[0].xyz),
                   kInsideSinkPixels * pixelWorldAt(world, frame));
        out.position = frame.viewProjection * float4(world + away * sink, 1.0);
    }
    // The depth picking, outlines and occlusion read: as drawn, before the hold below.
    float4 drawn = out.position;
    // Faces give way to the lines lying on them. A line is a band, and a face beside a crease that
    // rises toward the eye across it, as a groove's wall seen steeply does, would cover part of
    // the band, or all of it, seen edge on. So in the opaque pass each face is held back by its
    // own change in depth across the lines' reach: its slope to the view, from its normal, times
    // the reach. From the normal rather than the facet, so where two parts' faces lie together,
    // as a sleeve on a shaft, both are held back nearly alike; an opened part's inside, held back
    // half as far again, still lies behind the face it touches, as the sink above has it.
    //
    // A cut shows the far side of a closed part until its cap covers it. Where it meets a near face
    // at an edge, as that of a part let into another does, at about the same slope, a pixel of it
    // would show here and there along the line: it goes further behind.
    //
    // Ghosts and the see-through shell are not held back, but their ties are broken as well.
    if (kHoldsForLines || kGhostPass || kShellLayer != kShellNone) {
        const float reach = kHoldsForLines ? lineReach(style) * (sink > 0.0 ? 1.5 : 1.0) : 0.0;
        const bool far = kSection && (definition.flags & kDefinitionOpen) == 0 && !opened &&
                         dot(normal, away) > 0.0;
        out.position.z = heldBack(out.position, world - frame.eye, normal, reach,
                                  far ? kFarSteeper : 0.0, occurrence.flags, frame);
    }
    out.normal = frame.viewRotation * normal;
    out.id = occurrence.idBase + face + 1;
    // Neighbouring bodies have different tags, unless their indices differ by a multiple of 126.
    // One with no outline of its own has the quiet tag.
    const uint tag =
        (state.flags & kStateNoOutline) != 0 ? uint(kTagQuiet) : 1 + occurrenceIndex % kTagValues;
    const uint open = (definition.flags & kDefinitionOpen) != 0 || opened ? kFlagOpen : 0;
    const bool shell = (look & kLookShell) != 0;
    // A face an annotation tones takes its tone's look. A cap keeps the part's: it is the solid
    // cut, not the face behind it.
    const uint tone = faceTone(state, faceStates, face);
    if (tone != 0 && (kHoldsForLines || kGhostPass || kShellLayer != kShellNone)) {
        look = style.toneLooks + tone - 1;
    }
    const bool faceGhost = (flags & kStateGhost) != 0 && (state.flags & kStateGhost) == 0;
    const bool annotation = (occurrence.flags & kOccurrenceAnnotation) != 0;
    const bool litUp = faceLit(state, faceStates, face);
    out.flags = flags | open | (shell ? kFlagShell : 0) | (faceGhost ? kFlagFaceGhost : 0) |
                (annotation ? kFlagAnnotation : 0) | (litUp ? kFlagLit : 0) | tag << 8 |
                (look & kLookIndex) << 16;
    // A drawing's field: its look's second texel is where its values start in the palette. A part
    // with none that an extension lights in a colour of its own carries which in its place, as -1
    // less its index in FrameUniforms.litColors (-2 to -8): a value more to each vertex costs a
    // large model's every frame, lit or not.
    const uint litIndex = (state.flags & kStateLitColorMask) >> kStateLitColorShift;
    out.field = litUp && litIndex != 0 ? -1.0 - float(litIndex) : -1.0;
    if ((state.flags & kStateField) != 0) {
        out.field = as_type<float>(palette[palette[(look & kLookIndex) * 3 + 1] + vertexIndex]);
    }
    if (kOccurrenceIds) {
        out.id = occurrenceIndex + 1;
    }
    if (kCapPass) {
        out.place = (occurrence.flags >> kOccurrencePlaceShift) & (kCapPlaces - 1);
    }
    if (kSection) {
        for (uint k = 0; k < kMaxSectionPlanes; ++k) {
            const float4 plane = frame.sectionPlanes[k];
            out.clip[k] = sectionClips(k, frame) ? -(dot(plane.xyz, world) + plane.w) : 1.0;
        }
    }
    // Faces never share vertices, so moving all of a face's vertices to one point outside the view
    // removes exactly that face, with no discard and no per-primitive data. A faded part's faces
    // are the faded pass's, but those the person ghosts, which are the ghost pass's.
    const bool ghost = (flags & kStateGhost) != 0;
    const bool faded = (state.flags & kStateFaded) != 0 && !ghost;
    // While see-through fades the shell, opaque passes leave it out and the shell layers draw it.
    const bool fading = frame.seeThrough > 0.0;
    bool dropped = (flags & kStateHidden) != 0 ||
                   (kGhostPass ? (kFadedPass ? !faded : !ghost) : ghost || faded);
    if (kOccurrenceIds) {
        // Classifying draws one separate assembly at a time, without the shells already found,
        // and never an annotation's mesh.
        dropped = dropped || (shell && frame.excludeShells != 0) ||
                  (frame.classifyGroup != 0 && occurrence.shellGroup != frame.classifyGroup) ||
                  (occurrence.flags & kOccurrenceAnnotation) != 0;
    } else if (kShellLayer == kShellNone) {
        dropped = dropped || (shell && fading && !kGhostPass && !kShadowPass);
    } else {
        dropped = dropped || !shell || !fading;
    }
    // An annotation's mesh casts no shadow: the ground is the model's.
    dropped = dropped || (kShadowPass && (occurrence.flags & kOccurrenceAnnotation) != 0);
    if (dropped) {
        out.position = float4(0.0, 0.0, 2.0, 1.0);
        drawn = out.position;
    } else if (kShadowPass) {
        // Held at mid depth, since the flattened model can reach outside the depth range.
        const float4 clip = frame.viewProjection * float4(shadowOf(world, frame), 1.0);
        out.position = float4(clip.xy, 0.5 * clip.w, clip.w);
        drawn = out.position;
    }
    out.depth = drawn.z / drawn.w;
    return out;
}

// One thread per primitive. Threads run in SIMD groups, which is what makes mesh shading beat the
// classic pipeline. A serial loop in one thread was 2.5 times slower. See ADR 0001.
[[mesh, max_total_threads_per_threadgroup(kMeshletMaxTriangles)]]
void surfaceMesh(SurfaceMesh out, object_data const Payload& payload [[payload]],
                 constant FrameUniforms& frame [[buffer(kBufferFrame)]],
                 const device GpuDefinition* definitions [[buffer(kBufferDefinitions)]],
                 const device GpuOccurrence* occurrences [[buffer(kBufferOccurrences)]],
                 const device OccurrenceState* states [[buffer(kBufferOccurrenceState)]],
                 const device uchar* faceStates [[buffer(kBufferFaceState)]],
                 const device MeshletRef* refs [[buffer(kBufferMeshletRefs)]],
                 const device ushort* looks [[buffer(kBufferLooks)]],
                 constant StyleUniforms& style [[buffer(kBufferStyle)]],
                 const device uint* palette [[buffer(kBufferPalette)]],
                 uint index [[thread_index_in_threadgroup]],
                 uint group [[threadgroup_position_in_grid]]) {
    const MeshletRef ref = payload.occurrence != kNoOccurrence
                               ? MeshletRef{payload.occurrence, payload.visible[group]}
                               : refs[payload.visible[group]];
    const device GpuOccurrence& occurrence = occurrences[ref.occurrence];
    const device GpuDefinition& definition = definitions[occurrence.definition];
    const device Meshlet& m = definition.meshlets[ref.meshlet];
    const OccurrenceState state = states[ref.occurrence];

    if (index == 0) {
        out.set_primitive_count(m.triangleCount);
    }
    if (index < m.vertexCount) {
        out.set_vertex(index, decodeVertex(m, definition, occurrence, state, faceStates,
                                           ref.occurrence, uint(looks[ref.occurrence]),
                                           payload.opened != 0, frame, style, palette, index));
    }
    if (index < m.triangleCount) {
        // Clamped because a cache file is untrusted and per-index validation would read every page.
        const uint last = m.vertexCount - 1;
        const uint packed = definition.triangles[m.triangleOffset + index];
        out.set_index(index * 3 + 0, min(packed & 0xFF, last));
        out.set_index(index * 3 + 1, min((packed >> 8) & 0xFF, last));
        out.set_index(index * 3 + 2, min((packed >> 16) & 0xFF, last));
    }
}

// ---- Flat bands, after Colorfigures --------------------------------------------------------

// Three flat tones with a soft step between them. The step widens with the normal's rate of
// change, so curved parts stay smooth and flat faces keep crisp bands.
static inline float3 band3(float d, float hi, float lo, float soft, float3 light, float3 mid,
                           float3 dark) {
    const float a = smoothstep(hi - soft, hi + soft, d);
    const float b = smoothstep(lo - soft, lo + soft, d);
    return a > 0.0 ? mix(mid, light, a) : mix(dark, mid, b);
}

// ---- The studio, after step_viewer ----------------------------------------------------------
// Fixed to the camera, in view space with y up: a soft sky over a darker floor, light walls to
// either side, a key box above and to the right, a weaker fill to the left, a bright horizon strip
// and tall strip lights, which together make curved metal read as metal.

constant float3 kKey = float3(0.4537, 0.7059, 0.5440);
constant float3 kFill = float3(-0.7526, 0.1003, 0.6508);

// smoothstep that also runs downhill, when edge0 > edge1.
static inline float ramp(float edge0, float edge1, float x) {
    const float t = saturate((x - edge0) / (edge1 - edge0));
    return t * t * (3.0 - 2.0 * t);
}

static float3 studio(float3 d, float rough, constant StyleUniforms& s) {
    const float spread = mix(0.05, 0.55, rough);
    const float edge = mix(1.0, 0.3, s.sharpness);
    float3 c = mix(s.floor, s.sky, ramp(-0.35, 0.65, d.y));
    c += s.fill * ramp(0.2, 0.9, abs(d.x)) * (d.x > 0.0 ? 0.8 : 0.6);
    c *= 1.0 - 0.5 * ramp(0.15, 0.95, d.z) * (1.0 - abs(d.x));
    const float key =
        ramp(1.0 - spread * (0.9 + 0.8 * edge), 1.0 - spread * (0.9 - 0.75 * edge), dot(d, kKey));
    const float fill =
        ramp(1.0 - 2.2 * spread, 1.0 - 2.2 * spread * (1.0 - edge * 0.9), dot(d, kFill));
    const float q = (d.y - 0.16) / (0.06 + 0.32 * rough);
    const float strip = exp(-q * q);
    const float stripWidth = 0.07 + 0.3 * rough;
    const float stripEdge = stripWidth * mix(0.9, 0.25, s.sharpness);
    const float tall = ramp(0.98, 0.8, abs(d.y));
    const float right =
        ramp(stripWidth + stripEdge, stripWidth - stripEdge, abs(d.x - 0.62)) * tall;
    const float left = ramp(stripWidth + stripEdge, stripWidth - stripEdge, abs(d.x + 0.7)) * tall;
    const float3 white = float3(1.0, 0.99, 0.97);
    return c + s.key * key + s.fill * fill + s.band * strip +
           white * (s.strips.x * right + s.strips.y * left);
}

// Linear light to display values: exposure, then a gentle shoulder or a filmic curve.
static float3 tone(float3 c, constant StyleUniforms& s) {
    c *= s.exposure;
    const float3 shoulder = c / (1.0 + 0.22 * c);
    const float3 film = saturate((c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14));
    return pow(max(mix(shoulder, film, s.contrast), 0.0), 1.0 / 2.2);
}

static float3 irradiance(float3 n, constant StyleUniforms& s) {
    const float3 ambient = mix(s.floor, s.sky, 0.5 + 0.5 * n.y);
    const float wrap = max(0.0, (dot(n, kKey) + 0.35) / 1.35);
    return 0.75 * ambient + 0.4 * s.key * wrap * wrap + 0.15 * s.fill * max(dot(n, kFill), 0.0);
}

// A surface of base colour, metalness and roughness under the studio, in display values.
static float3 lit(float3 n, float3 v, float3 baseColor, float metal, float rough,
                  constant StyleUniforms& s) {
    const float3 base = pow(baseColor, 2.2);
    const float nv = saturate(dot(n, v));
    const float3 f0 = mix(float3(0.04), base, metal);
    const float3 fresnel = f0 + (1.0 - f0) * pow(1.0 - nv, 5.0) * (1.0 - 0.75 * rough);
    const float3 specular = studio(reflect(-v, n), rough, s) * fresnel;
    // Metals keep a little body colour, as a satin finish does, and less when polished.
    const float3 diffuse = base * irradiance(n, s) * mix(1.0, s.metalDiffuse, metal);
    return tone(diffuse + specular, s);
}

// The direction toward the eye at a pixel, in view space.
static inline float3 toEye(float2 pixel, constant FrameUniforms& frame) {
    if (frame.perspective == 0) {
        return float3(0.0, 0.0, 1.0);
    }
    const float2 ndc =
        float2(pixel.x / frame.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / frame.viewport.y * 2.0);
    return normalize(float3(-ndc.x * frame.tanHalfX, -ndc.y * frame.tanHalfY, 1.0));
}

static inline float3 texelColor(uint texel) {
    return unpack_unorm4x8_to_float(texel).rgb;
}

// ---- Section caps, after step_viewer ---------------------------------------------------------
// A back face seen through a cut is exactly where the view ray crossed the plane inside a closed
// part, so it is shaded as the cut surface, hatched in the plane's own coordinates.

// The view ray through a pixel, in world space.
static inline void viewRay(float2 pixel, constant FrameUniforms& frame, thread float3& origin,
                           thread float3& direction) {
    const float2 ndc =
        float2(pixel.x / frame.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / frame.viewport.y * 2.0);
    if (frame.perspective != 0) {
        origin = frame.eye;
        direction = normalize(frame.forward + frame.right * ndc.x * frame.tanHalfX +
                              frame.up * ndc.y * frame.tanHalfY);
    } else {
        origin =
            frame.eye + frame.right * ndc.x * frame.halfWidth + frame.up * ndc.y * frame.halfHeight;
        direction = frame.forward;
    }
}

// Coverage of one family of hatch lines, `q` counting lines. Lines crowded closer than a few
// pixels fade out rather than turn to moiré.
static inline float hatchLines(float q, float pixelsPerPoint) {
    const float perPixel = max(length(float2(dfdx(q), dfdy(q))), 1e-6);
    const float pixels = abs(fract(q) - 0.5) / perPixel;
    const float crowding = smoothstep(3.5 * pixelsPerPoint, 5.5 * pixelsPerPoint, 1.0 / perPixel);
    return crowding * saturate(0.4 * pixelsPerPoint + 0.5 - pixels);
}

// Hatch coverage at a pixel, on the plane the view ray entered the kept region through: 45 degree
// lines about 0.8 points wide. Each body's tag varies their direction and spacing, and crosses
// some, so cut parts side by side differ.
// The plane the view ray through a pixel entered the kept region through, and where.
static uint cutEntry(float2 pixel, constant FrameUniforms& frame, thread float3& world) {
    float3 origin, direction;
    viewRay(pixel, frame, origin, direction);
    uint entry = 0;
    float entryT = -INFINITY;
    for (uint k = 0; k < frame.sectionPlaneCount; ++k) {
        const float4 plane = frame.sectionPlanes[k];
        const float denominator = dot(plane.xyz, direction);
        if (denominator < 0.0) { // from the cut side into the kept side
            const float t = -(dot(plane.xyz, origin) + plane.w) / denominator;
            if (t > entryT) {
                entryT = t;
                entry = k;
            }
        }
    }
    world = origin + direction * (isfinite(entryT) ? entryT : 0.0);
    return entry;
}

// Whether the view ray through a pixel enters the kept region at all: where it crosses the last
// plane it enters through, it is inside every other plane. A ray that passes beside a box of planes
// crosses the near ones outside it, and has no cap.
static bool entryKept(float2 pixel, constant FrameUniforms& frame) {
    float3 world;
    (void)cutEntry(pixel, frame, world);
    const float tolerance = 1e-4 * max(1.0, length(world));
    for (uint k = 0; k < frame.sectionPlaneCount; ++k) {
        const float4 plane = frame.sectionPlanes[k];
        if (dot(plane.xyz, world) + plane.w > tolerance) {
            return false;
        }
    }
    return true;
}

static float capHatch(float2 pixel, uint tag, constant FrameUniforms& frame,
                      constant StyleUniforms& style) {
    float3 world;
    const float3 normal = frame.sectionPlanes[cutEntry(pixel, frame, world)].xyz;
    const float3 u =
        normalize(cross(normal, abs(normal.z) < 0.9 ? float3(0, 0, 1) : float3(1, 0, 0)));
    const float3 v = cross(normal, u);
    const float depth =
        frame.perspective != 0 ? max(dot(world - frame.eye, frame.forward), 1e-6) : 1.0;
    const float pixelWorld = frame.worldPerPixel * depth;
    const float sense = (tag & 1) != 0 ? 1.0 : -1.0;
    const float spacing =
        (6.0 + 2.0 * float(tag % 3)) * style.pixelsPerPoint * pixelWorld * 1.41421356;
    const float a = dot(world, u), b = dot(world, v);
    const float lines = hatchLines((a + sense * b) / spacing, style.pixelsPerPoint);
    const float crossing = hatchLines((a - sense * b) / spacing, style.pixelsPerPoint);
    return max(lines, tag % 4 == 0 ? crossing : 0.0);
}

// How much of its own depth a cap adds to the plane's: enough to order the back faces of bodies in
// one place, nearest first, which stand well apart (kTouching in render/ties.cpp), and a hair at
// most to see. Added, and so never behind the plane, where a wall that starts just behind the cut
// would show through.
constant float kCapDepthShare = 1.0 / 8192.0;
// A cap's margin over the plane, in pixels of the plane's tilt: what a wall cut off at the plane
// can reach past it, as corners are rounded to a 256th of a pixel.
constant float kCapMargin = 1.0 / 64.0;

struct CapDepth {
    float centre; // what picking, outlines and occlusion read, as everywhere (SurfaceVertex::depth)
    float sample; // what is stored
};

// A cap's depth: on the plane the pixel's ray entered the kept region through, nearer than
// everything behind the cut. Each of a pixel's samples has its own, or the cap would lie behind a
// wall that starts just behind a tilted cut, at the samples where the cut is nearer. Never behind
// the fragment's own depth, as [[depth(greater)]] promises. `sample` is from the pixel's centre.
static inline CapDepth capDepth(float4 position, float2 sample, constant FrameUniforms& frame) {
    float3 world;
    const float4 plane = frame.sectionDepths[cutEntry(position.xy, frame, world)];
    if (plane.w == 0.0) {
        return {position.z, position.z}; // the plane is seen edge on
    }
    const float2 ndc = float2(position.x / frame.viewport.x * 2.0 - 1.0,
                              1.0 - position.y / frame.viewport.y * 2.0);
    const float2 tilt = plane.xy * float2(2.0, -2.0) / frame.viewport; // across a pixel
    const float depth = dot(plane.xyz, float3(ndc, 1.0)) +
                        (abs(tilt.x) + abs(tilt.y)) * kCapMargin + position.z * kCapDepthShare;
    return {max(position.z, depth), max(position.z, depth + dot(tilt, sample))};
}

static SurfaceOutput shade(SurfaceFragmentIn in, bool frontFacing, constant FrameUniforms& frame,
                           constant StyleUniforms& style, const device uint* palette, float lines,
                           float hatch);

// A cut's hatching at a fragment, or 0 without a section. It reads screen derivatives, so it is
// taken first, where every pixel of a quad runs it: after a discard they are undefined, and the
// lines broke into dashes that changed from run to run.
static inline float cutHatch(SurfaceFragmentIn in, constant FrameUniforms& frame,
                             constant StyleUniforms& style) {
    return kSection ? capHatch(in.position.xy, (in.flags >> 8) & 0xFFu, frame, style) : 0.0;
}

// How much ink a pixel takes from its triangle's sides, from where it lies in the triangle: its
// distance in pixels to each side, and the triangle's width across that side, which says how
// crowded the lines are. Each triangle draws its half of a side it shares with another, so the
// line is whole where they meet. The coordinates are screen-linear, so distances are exact.
static inline float triangleInk(float3 bary, constant StyleUniforms& style) {
    const float3 perPixel = max(float3(length(float2(dfdx(bary.x), dfdy(bary.x))),
                                       length(float2(dfdx(bary.y), dfdy(bary.y))),
                                       length(float2(dfdx(bary.z), dfdy(bary.z)))),
                                float3(1e-6));
    const float3 away = bary / perPixel;  // to each side, the one opposite each corner
    const float3 across = 1.0 / perPixel; // from each side to the corner opposite it
    const float3 cover = saturate(0.5 * style.triangleLine + 0.5 - away);
    const float3 room = mix(float3(kTriangleCrowdedShare), float3(1.0),
                            smoothstep(kTriangleCrowding.x * style.pixelsPerPoint,
                                       kTriangleCrowding.y * style.pixelsPerPoint, across));
    const float3 ink = cover * room;
    return kTriangleInk * style.inkAlpha * max(ink.x, max(ink.y, ink.z));
}

fragment SurfaceOutput surfaceFragment(SurfaceFragmentIn in [[stage_in]],
                                       bool frontFacing [[front_facing]],
                                       float3 bary [[barycentric_coord, center_no_perspective,
                                                     function_constant(kTriangleLines)]],
                                       constant FrameUniforms& frame [[buffer(kBufferFrame)]],
                                       constant StyleUniforms& style [[buffer(kBufferStyle)]],
                                       const device uint* palette [[buffer(kBufferPalette)]],
                                       texture2d<uint> frontIds
                                       [[texture(kTexturePickIds), function_constant(kPeel)]],
                                       texture2d<float> frontDepths
                                       [[texture(kTexturePickDepths), function_constant(kPeel)]]) {
    // Taken first, where every pixel of a quad runs it, since it reads screen derivatives.
    const float lines = kTriangleLines ? triangleInk(bary, style) : 0.0;
    const float hatch = cutHatch(in, frame, style);
    if (kPeel) {
        // Only what lies behind the front surface, and belongs to another part, is kept.
        const uint2 p = uint2(in.position.xy);
        const float front = frontDepths.read(p).r;
        if (frontIds.read(p).r == in.id || in.position.z >= front - (1e-5 * front + 1e-7)) {
            discard_fragment();
        }
    }
    return shade(in, frontFacing, frame, style, palette, lines, hatch);
}

// Counts the closed surfaces behind the cut at each sample, by their bodies' places: every surface
// toggles the bit of its body's (render/ties.h). A body is crossed an odd number of times just
// where the point the ray enters the cut at is inside it. Bodies sharing a place never share space,
// so one of them at most holds that point: the bits left set are the bodies that do, however many,
// each by its own. Reading the attachment orders the fragments, as the Apple GPU's programmable
// blending does.
struct ParityOutput {
    uint code [[color(kAttachmentParity)]];
};

fragment ParityOutput parityFragment(SurfaceFragmentIn in [[stage_in]],
                                     uint code [[color(kAttachmentParity)]]) {
    return {code ^ 1u << in.place};
}

struct CapOutput {
    float4 color [[color(kAttachmentColor)]];
    uint id [[color(kAttachmentId)]];
    float depth [[color(kAttachmentDepth)]];
    uint2 tags [[color(kAttachmentTags)]];
    float stored [[depth(greater)]];
};

// The caps, drawn again by the body the cut plane lies inside, the first in place if it lies inside
// several: its back face, shaded as before, but on the plane, so a part touching it from behind can
// neither show through nor claim the cut.
fragment CapOutput capFragment(SurfaceFragmentIn in [[stage_in]], bool frontFacing [[front_facing]],
                               uint code [[color(kAttachmentParity)]],
                               constant FrameUniforms& frame [[buffer(kBufferFrame)]],
                               constant StyleUniforms& style [[buffer(kBufferStyle)]],
                               const device uint* palette [[buffer(kBufferPalette)]],
                               uint sample [[sample_id]]) {
    const float hatch = cutHatch(in, frame, style);
    if (code == 0 || ctz(code) != in.place || !entryKept(in.position.xy, frame)) {
        discard_fragment();
    }
    const SurfaceOutput s = shade(in, frontFacing, frame, style, palette, 0.0, hatch);
    const CapDepth depth = capDepth(in.position, get_sample_position(sample) - 0.5, frame);
    return {s.color, s.id, depth.centre, s.tags, depth.sample};
}

static SurfaceOutput shade(SurfaceFragmentIn in, bool frontFacing, constant FrameUniforms& frame,
                           constant StyleUniforms& style, const device uint* palette, float lines,
                           float hatch) {
    const uint flags = in.flags & 0x07u; // state, without the shell, face ghost and open bits
    uint tag = (in.flags >> 8) & 0xFFu;
    const uint look = in.flags >> 16;
    const bool selected = (flags & kStateSelected) != 0;
    const uint3 texels =
        selected ? style.selection.xyz
                 : uint3(palette[look * 3], palette[look * 3 + 1], palette[look * 3 + 2]);
    float3 t0 = texelColor(texels.x), t1 = texelColor(texels.y), t2 = texelColor(texels.z);
    if (in.field >= 0.0 && !selected) {
        // A drawing's field, through its map, whose colours start at the look's third texel: in
        // the style's bands, or a matte finish under its lights, as a painted part is.
        const float x = saturate(in.field) * 255.0;
        const uint i = min(uint(x), 254u);
        const float3 c = mix(texelColor(palette[texels.z + i]),
                             texelColor(palette[texels.z + i + 1]), x - float(i));
        t0 = c;
        t1 = kPhysical ? float3(0.0, 0.7, 0.0) : c * 0.84;
        t2 = kPhysical ? mix(c, float3(1.0), 0.2) : c * 0.58;
    }
    const float3 n = normalize(in.normal);

    // The inside of an open surface, seen from behind, is a little darker than its outside.
    float3 color;
    if (kPhysical) {
        const float3 v = toEye(in.position.xy, frame);
        color = frontFacing ? lit(n, v, t0, t1.x, t1.y, style)
                            : 0.82 * lit(-n, v, t0, t1.x, t1.y, style);
    } else {
        // Derivatives are taken before choosing a side, where every pixel of a quad runs them.
        const float outside = dot(n, style.lightExterior);
        const float inside = dot(-n, style.lightInterior);
        const float softOutside = clamp(1.5 * fwidth(outside), 0.02, 0.18);
        const float softInside = clamp(1.5 * fwidth(inside), 0.02, 0.18);
        color = frontFacing ? band3(outside, -0.15, -0.45, softOutside, t0, t1, t2)
                            : band3(inside, 0.6, 0.05, softInside, t0, t1, t2);
    }

    // A cut through a closed part: the cap, hatched, and tagged so outlines mark the cut.
    if (kSection && !frontFacing && (in.flags & kFlagOpen) == 0 && frame.sectionPlaneCount > 0) {
        const float3 fill = kPhysical ? t2 : t0;
        const float3 line = kPhysical ? mix(t2 * 0.6, style.ink, max(style.capInk, 0.15))
                                      : mix(t2, style.ink, max(style.capInk, 0.3));
        color = mix(fill, line, hatch);
        tag |= kTagCap;
    } else {
        // A cap is the cut's, not a triangle of the mesh, so only faces take the triangles' ink.
        color = mix(color, style.ink, lines);
    }

    const bool hovered = in.id >= frame.hoverFirst && in.id < frame.hoverEnd;
    const bool litUp = (in.flags & kFlagLit) != 0; // an extension's, as hover lights a part
    // In the extension's colour, if it gave one; hovered, in the style's.
    const uint litIndex = litUp && in.field < -1.5 ? min(uint(round(-1.0 - in.field)), 7u) : 0;
    const uint litColor = frame.litColors[litIndex / 4][litIndex % 4];
    const float3 lift = !hovered && litColor != 0 ? texelColor(litColor) : style.hover;
    if (kShellLayer == kShellBack) {
        // The shell's far walls lie under everything, over the sheet they are mixed into.
        const float3 wall = mix(color, style.sheetTop, 0.55);
        return {float4(mix(sheetColor(in.position.xy, frame, style), wall, 0.5 * frame.seeThrough),
                       1.0),
                in.id, in.position.z, uint2(0)};
    }
    if (kShellLayer == kShellFront) {
        if (hovered || litUp) {
            color = mix(color, lift, style.hoverAmount * (selected ? 0.5 : 1.0));
        }
        return {float4(color, 1.0 - 0.8 * frame.seeThrough), in.id, in.position.z,
                uint2(0, kTagShell | tag)};
    }
    if (kGhostPass) {
        // A faint skin over what lies behind, or none at all for a part ghosted as lines only. A
        // face ghosted on its own always has one. Hovered with the ghost tool held, it shows
        // enough to be clicked back.
        //
        // A part an extension fades by an opacity of its own has it in its look, and keeps its
        // colour; ghosted by the person too, it is a ghost, at that opacity of one. A drawing's
        // see-through mesh is a ghost, clicked through, drawn as its own look says.
        const float own = float(texels.x >> 24) / 255.0;
        const bool ownLook = kFadedPass || ((in.flags & kFlagAnnotation) != 0 && own < 1.0);
        if (!ownLook) {
            color = mix(color, style.sheetTop, 0.45);
        }
        const bool skin =
            ownLook || (style.ghostStyle & kGhostShell) != 0 || (in.flags & kFlagFaceGhost) != 0;
        float alpha = (ownLook ? 1.0 : skin ? style.ghostAlpha : 0.0) * own;
        if (hovered || litUp) {
            color = mix(color, lift, style.hoverAmount);
        }
        if (hovered && !kFadedPass) {
            alpha = max(alpha, style.ghostAlpha) * 1.6;
        }
        // The tag says whether the skin dims what is behind; the cap bit is kept.
        const uint value = tag & ~uint(kTagCap);
        const uint body =
            value == kTagQuiet ? uint(kGhostTagQuiet) : 1 + (value - 1) % kGhostTagValues;
        const uint ghostTag = (tag & kTagCap) | (skin ? kTagSkin : 0) | body;
        return {float4(color, alpha), in.id, in.position.z, uint2(ghostTag)};
    }
    if (hovered && frame.hoverHides != 0) {
        color = mix(color, style.hideTint, 0.6);
    } else if (hovered || litUp) {
        // On a selection hover lifts only half as much, so the selection stays readable.
        color = mix(color, lift, style.hoverAmount * (selected ? 0.5 : 1.0));
    }
    return {float4(color, 1.0), in.id, in.depth, uint2(tag)};
}

// The shadow mask: coverage only.
fragment float4 shadowFragment(SurfaceFragmentIn in [[stage_in]]) {
    return float4(1.0);
}

// Copies each pixel's ID and depth to memory the CPU reads directly, so hover and pivots need no
// GPU round trip, and its tags for the outlines. The attachments themselves stay memoryless.
// Sample 0 is enough for both.
struct ResolveTile {
    half4 color [[color(kAttachmentColor)]];
    uint id [[color(kAttachmentId)]];
    float depth [[color(kAttachmentDepth)]];
    half4 ink [[color(kAttachmentInk)]];
    uint2 tags [[color(kAttachmentTags)]];
};

// Also inks every sample from the ink attachment. Doing it here, in the pass's one tile dispatch,
// matters: any mid-pass step that reads the tiles after a million meshlets cost from 5 to over
// 100 ms. Creases and highlights were drawn before ghosts, so a ghost's skin in front, known from
// its tag, dims them; a ghost drawn as lines only does not, and ghosts' own dashed lines were
// drawn after and are not dimmed.
kernel void resolveTile(imageblock<ResolveTile, imageblock_layout_implicit> tile,
                        texture2d<uint, access::write> ids [[texture(kTexturePickIds)]],
                        texture2d<float, access::write> depths [[texture(kTexturePickDepths)]],
                        texture2d<uint, access::write> tags [[texture(kTextureTags)]],
                        constant StyleUniforms& style [[buffer(kBufferStyle)]],
                        constant FrameUniforms& frame [[buffer(kBufferFrame)]],
                        ushort2 pixel [[thread_position_in_threadgroup]],
                        ushort2 tileIndex [[threadgroup_position_in_grid]]) {
    const half ink = half(style.inkAlpha);
    const half skin = half(style.ghostAlpha);
    for (ushort s = 0; s < tile.get_num_samples(); ++s) {
        ResolveTile t = tile.read(pixel, s, imageblock_data_rate::sample);
        half solid = 1.0h - (1.0h - t.ink.r * ink) * (1.0h - t.ink.b);
        if ((t.tags.g & kTagShell) != 0) {
            solid *= half(0.8 * frame.seeThrough); // what shows through the faded shell
        } else if ((t.tags.g & kTagSkin) != 0) {
            solid *= 1.0h - skin;
        }
        const half ghost = t.ink.g * half(style.ghostLineAlpha) * ink;
        const half cover = 1.0h - (1.0h - solid) * (1.0h - ghost);
        if (cover > 0.0h) {
            // Over a clear background the ink brings its own coverage, premultiplied.
            t.color = mix(t.color, half4(half3(style.ink), 1.0h), cover);
            tile.write(t, pixel, s, imageblock_data_rate::sample);
        }
    }

    const uint2 position = uint2(tileIndex) * uint(kTileSize) + uint2(pixel);
    if (position.x >= ids.get_width() || position.y >= ids.get_height()) {
        return;
    }
    const ResolveTile sample = tile.read(pixel, 0, imageblock_data_rate::sample);
    ids.write(uint4(sample.id), position);
    depths.write(float4(sample.depth), position);
    tags.write(uint4(sample.tags, 0, 0), position);
}
