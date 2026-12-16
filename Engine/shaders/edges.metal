// Feature edges as screen-space quads, one SIMD group of segments per mesh threadgroup. Each
// segment reads the state of the faces on its sides to decide what it is: a crease on something
// solid, a highlight around a hovered or selected face, or a dashed line of a ghost. Coverage goes
// to the ink attachment, keeping the larger value, so overlapping quads at a joint never ink twice.
// The tile resolve at the end of the pass inks the colour from it.
#include "geometry.h"
#include "noise.h"
#include "shared/gpu_types.h"
#include <metal_stdlib>
using namespace metal;

// The ghost-lines pass draws ghosts' dashed edges, after ghosts' skins. The other pass draws
// creases and highlights, before them.
constant bool kGhostLinePass [[function_constant(2)]];
// Section planes are on, so lines are clipped with the surfaces.
constant bool kSection [[function_constant(4)]];

constant uint kNoOccurrence = 0xFFFFFFFF;
// Edges of a chunk smaller than this on screen, in pixels of radius, would only blot it with ink,
// so they are left out; the outline from the tags still draws the part's shape. This is also what
// keeps a million small parts cheap.
constant float kMinChunkPixels = 3.0;
constant uint kInked = 1;       // a crease, or a ghost's line
constant uint kHighlighted = 2; // around a hovered or selected face
constant uint kTangent = 4;     // where two of a part's surfaces meet smoothly, drawn lightly

struct EdgePayload {
    uint visible[kBatchMeshlets]; // edge chunks of the run's occurrence, or indices of refs
    uint occurrence;
};

struct EdgeVertex {
    float4 position [[position]];
    float clip [[clip_distance, function_constant(kSection)]][kMaxSectionPlanes];
    float across [[center_no_perspective]]; // pixels from the line's middle, signed
    float along [[center_no_perspective]];  // pixels along the edge's chain, for dashes
    uint kind [[flat]];
};

struct EdgeFragmentIn {
    float4 position [[position]];
    float across [[center_no_perspective]];
    float along [[center_no_perspective]];
    uint kind [[flat]];
};

struct InkOutput {
    float4 ink [[color(kAttachmentInk)]];
};

// Whether a sphere comes within its radius of a plane the view enters through.
static inline bool comesToCut(float3 center, float radius, constant FrameUniforms& frame) {
    for (uint k = 0; k < frame.sectionPlaneCount; ++k) {
        const float4 plane = frame.sectionPlanes[k];
        if (abs(dot(plane.xyz, center) + plane.w) < radius && sectionEnters(plane, frame)) {
            return true;
        }
    }
    return false;
}

// Whether a line from `a` to `b` lies on a plane the view enters through, to within a small part of
// its `lift`.
static inline bool liesOnCut(float3 a, float3 b, float lift, constant FrameUniforms& frame) {
    for (uint k = 0; k < frame.sectionPlaneCount; ++k) {
        const float4 plane = frame.sectionPlanes[k];
        const float off = max(abs(dot(plane.xyz, a) + plane.w), abs(dot(plane.xyz, b) + plane.w));
        if (off < lift / 16.0 && sectionEnters(plane, frame)) {
            return true;
        }
    }
    return false;
}

// The wobble the composite applies to everything it samples, so lines follow it. See noise.h.
static inline float2 wobbleOffset(float2 pixel, constant StyleUniforms& style) {
    if (style.wobble <= 0.0) {
        return float2(0.0);
    }
    const float2 q = pixel / style.wobblePeriod;
    return style.wobble * 2.0 *
           float2(valueNoise(q) - 0.5, valueNoise(q + float2(17.0, 9.0)) - 0.5);
}

[[object, max_total_threads_per_threadgroup(1),
  max_total_threadgroups_per_mesh_grid(kBatchMeshlets)]]
void edgeObject(object_data EdgePayload& payload [[payload]], mesh_grid_properties grid,
                constant FrameUniforms& frame [[buffer(kBufferFrame)]],
                constant StyleUniforms& style [[buffer(kBufferStyle)]],
                const device GpuDefinition* definitions [[buffer(kBufferDefinitions)]],
                const device GpuOccurrence* occurrences [[buffer(kBufferOccurrences)]],
                const device Batch* batches [[buffer(kBufferBatches)]],
                const device OccurrenceState* states [[buffer(kBufferOccurrenceState)]],
                const device MeshletRef* refs [[buffer(kBufferMeshletRefs)]],
                uint group [[threadgroup_position_in_grid]]) {
    // Whether this pass can draw anything of an occurrence. Faces are checked one by one later.
    const auto keeps = [&](uint flags, const device GpuOccurrence& occurrence) {
        // A drawing's mesh drawn with its own edges, or none, has none here.
        if ((flags & (kStateHidden | kStateNoEdges)) != 0) {
            return false;
        }
        if (kGhostLinePass) {
            return (style.ghostStyle & kGhostLines) != 0 &&
                   (flags & (kStateGhost | kStateFaceGhost | kStateFaded)) != 0;
        }
        if (style.crease > 0.0 || (flags & (kStateSelected | kStateFaceSelected)) != 0) {
            return true;
        }
        // Without creases only highlights draw: a selected part, or the one under the pointer.
        const uint first = occurrence.idBase + 1;
        const uint end = first + definitions[occurrence.definition].faceCount;
        return frame.hoverEnd > frame.hoverFirst && frame.hoverFirst < end && frame.hoverEnd > first;
    };
    const auto inView = [&](const device GpuOccurrence& occurrence, uint chunk) {
        const device GpuDefinition& definition = definitions[occurrence.definition];
        const device EdgeChunk& c = definition.edgeChunks[chunk];
        const float3 center =
            boundsCenter(definition, occurrence, ushort3(c.centerX, c.centerY, c.centerZ));
        const float radius = float(c.radius) * definition.boundsStep;
        const float pixelWorld =
            frame.perspective != 0
                ? frame.worldPerPixel * max(dot(center - frame.eye, frame.forward), radius)
                : frame.worldPerPixel;
        return radius >= kMinChunkPixels * pixelWorld && sphereInView(center, radius, frame);
    };

    const device Batch& batch = batches[group]; // bound from the draw's own first batch
    uint count = 0;
    if (batch.kind == kBatchRun) {
        const device GpuOccurrence& occurrence = occurrences[batch.occurrence];
        if (keeps(states[batch.occurrence].flags, occurrence)) {
            for (uint i = 0; i < batch.count; ++i) {
                if (inView(occurrence, batch.first + i)) {
                    payload.visible[count++] = batch.first + i;
                }
            }
        }
    } else {
        for (uint i = 0; i < batch.count; ++i) {
            const MeshletRef ref = refs[batch.first + i];
            if (keeps(states[ref.occurrence].flags, occurrences[ref.occurrence]) &&
                inView(occurrences[ref.occurrence], ref.meshlet)) {
                payload.visible[count++] = batch.first + i;
            }
        }
    }
    payload.occurrence = batch.kind == kBatchRun ? batch.occurrence : kNoOccurrence;
    grid.set_threadgroups_per_grid(uint3(count, 1, 1));
}

// A segment is a quad, or two in a chunk that comes to a cut, so that it can bend where it nears
// it.
using EdgeMesh = metal::mesh<EdgeVertex, void, kEdgeChunkSegments * 6, kEdgeChunkSegments * 4,
                             metal::topology::triangle>;

// One thread per segment. A segment that draws nothing still emits its triangles, collapsed outside
// the view.
[[mesh, max_total_threads_per_threadgroup(kEdgeChunkSegments)]]
void edgeMesh(EdgeMesh out, object_data const EdgePayload& payload [[payload]],
              constant FrameUniforms& frame [[buffer(kBufferFrame)]],
              constant StyleUniforms& style [[buffer(kBufferStyle)]],
              const device GpuDefinition* definitions [[buffer(kBufferDefinitions)]],
              const device GpuOccurrence* occurrences [[buffer(kBufferOccurrences)]],
              const device OccurrenceState* states [[buffer(kBufferOccurrenceState)]],
              const device uchar* faceStates [[buffer(kBufferFaceState)]],
              const device MeshletRef* refs [[buffer(kBufferMeshletRefs)]],
              uint index [[thread_index_in_threadgroup]],
              uint group [[threadgroup_position_in_grid]]) {
    const MeshletRef ref = payload.occurrence != kNoOccurrence
                               ? MeshletRef{payload.occurrence, payload.visible[group]}
                               : refs[payload.visible[group]];
    const device GpuOccurrence& occurrence = occurrences[ref.occurrence];
    const device GpuDefinition& definition = definitions[occurrence.definition];
    const device EdgeChunk& chunk = definition.edgeChunks[ref.meshlet];
    const uint segments = min(chunk.segmentCount, uint(kEdgeChunkSegments));
    // Toward the eye by the floor, or by the definition's chord error where that is more and the
    // segment has a face on one side only. A segment between two faces lies on both faces'
    // triangles exactly, and needs only the floor: a line has width, which a concave crease's
    // faces would cut into. Where only one face meets it, the facets beside it on a curved face
    // can sit a hair in front, and the line would show in dashes. No more than that, or the
    // edges of what is just behind show through: the far side of a part thinner than the lift,
    // such as a fan blade at its edges.
    const float chordError = definition.edgeLift * metal::length(occurrence.rows[0].xyz);
    const auto liftOf = [&](float3 p, float chordLift) {
        return max(chordLift, frame.edgeFloor * style.pixelsPerPoint * pixelWorldAt(p, frame));
    };
    // A line is held short of a cut from twice its lift behind it.
    bool nearCut = false;
    if (kSection) {
        const float3 center = boundsCenter(definition, occurrence,
                                           ushort3(chunk.centerX, chunk.centerY, chunk.centerZ));
        nearCut = comesToCut(
            center, float(chunk.radius) * definition.boundsStep + 4.0 * liftOf(center, chordError),
            frame);
    }
    const uint joints = nearCut ? 3 : 2; // each two vertices, one to either side of the line
    if (index == 0) {
        out.set_primitive_count(segments * (joints - 1) * 2);
    }
    if (index >= segments) {
        return;
    }
    const uint first = index * joints * 2;
    for (uint quad = 0; quad < joints - 1; ++quad) {
        const uint corner = first + quad * 2, at = (index * (joints - 1) + quad) * 6;
        out.set_index(at + 0, corner);
        out.set_index(at + 1, corner + 1);
        out.set_index(at + 2, corner + 2);
        out.set_index(at + 3, corner + 2);
        out.set_index(at + 4, corner + 1);
        out.set_index(at + 5, corner + 3);
    }

    // A cache file is untrusted, so what it says is clamped rather than read out of bounds.
    const EdgeSegment segment = definition.edgeSegments[chunk.firstSegment + index];
    const uint lastFace = max(definition.faceCount, 1u) - 1;
    const uint lastVertex = max(definition.vertexCount, 1u) - 1;
    const uint edgeClass = segment.faceB >> kEdgeClassShift;
    const uint faceA = min(segment.faceA, lastFace);
    const uint rawB = segment.faceB & kEdgeNoFace;
    const uint faceB = rawB == kEdgeNoFace ? faceA : min(rawB, lastFace);

    const OccurrenceState state = states[ref.occurrence];
    const uint flagsA = faceFlags(state, faceStates, faceA);
    const uint flagsB = faceFlags(state, faceStates, faceB);
    const bool shownA = (flagsA & kStateHidden) == 0;
    const bool shownB = (flagsB & kStateHidden) == 0;
    // A part faded by an opacity of its own has a ghost's lines, as it is drawn with the ghosts.
    const bool faded = (state.flags & kStateFaded) != 0;
    const bool solidA = shownA && !faded && (flagsA & kStateGhost) == 0;
    const bool solidB = shownB && !faded && (flagsB & kStateGhost) == 0;
    const bool solid = solidA || solidB;
    // The rim of a hidden or ghosted face, the border of what it opened, is drawn even where the
    // faces meet smoothly; elsewhere a smooth edge is drawn only as a highlight.
    const bool rim = solidA != solidB;
    // A smooth edge between two of a part's own surfaces, as a STEP file's faces are, is a tangent
    // edge, drawn thinner and lighter than a crease, as CAD drawings draw it. A mesh's smooth
    // edges are only where its triangles were grouped, and stay undrawn.
    const bool tangent = edgeClass == kEdgeSmooth && !rim &&
                         (definition.flags & kDefinitionTangentEdges) != 0 && style.tangent > 0.0;
    const uint idA = occurrence.idBase + faceA + 1, idB = occurrence.idBase + faceB + 1;
    const bool hovered = (shownA && idA >= frame.hoverFirst && idA < frame.hoverEnd) ||
                         (shownB && idB >= frame.hoverFirst && idB < frame.hoverEnd);
    const bool selected =
        (shownA && (flagsA & kStateSelected) != 0) || (shownB && (flagsB & kStateSelected) != 0);

    uint kind = 0;
    if (kGhostLinePass) {
        kind = !solid && (shownA || shownB) && (edgeClass != kEdgeSmooth || shownA != shownB)
                   ? kInked
                   : 0;
    } else {
        kind = (solid && (edgeClass != kEdgeSmooth || rim) && style.crease > 0.0 ? kInked : 0) |
               (solid && tangent ? kTangent : 0) | (hovered || selected ? kHighlighted : 0);
    }

    EdgeVertex v;
    v.position = float4(0.0, 0.0, 2.0, 1.0);
    v.across = 0.0;
    v.along = 0.0;
    v.kind = 0;
    if (kSection) {
        for (uint k = 0; k < kMaxSectionPlanes; ++k) {
            v.clip[k] = 1.0;
        }
    }

    float3 a = transformPoint(occurrence, decodePosition(definition, min(segment.a, lastVertex)));
    float3 b = transformPoint(occurrence, decodePosition(definition, min(segment.b, lastVertex)));
    // Arc length, so dashes keep their size and run on across segments.
    const float scale = metal::length(occurrence.rows[0].xyz);
    float alongA = segment.along * scale;
    // In perspective, a segment reaching behind the camera is cut where it crosses the near plane.
    // A long straight edge is one segment, and close to a part its far end can be behind the eye:
    // left out whole, it vanished from end to end.
    if (frame.perspective != 0) {
        const float near = frame.depthNear * 1.001;
        const float wa = dot(a - frame.eye, frame.forward), wb = dot(b - frame.eye, frame.forward);
        if (wa < near && wb < near) {
            kind = 0;
        } else if (wa < near) {
            const float3 cut = mix(a, b, (near - wa) / (wb - wa));
            alongA += distance(a, cut);
            a = cut;
        } else if (wb < near) {
            b = mix(a, b, (near - wa) / (wb - wa));
        }
    }
    const float chordLift = rawB == kEdgeNoFace ? chordError : 0.0;
    const auto lift = [&](float3 p) {
        const float3 toward = frame.perspective != 0 ? normalize(frame.eye - p) : -frame.forward;
        return p + toward * liftOf(p, chordLift);
    };

    // A line lifted toward the eye must not come through a cut it lies behind. There a body may
    // hold the cut, whose cap is drawn on it, and the line would show through its solid: a dot
    // where an edge of another body runs away from the cut, or all of one that runs along close
    // behind. So the line ends at the cut, and goes half way to it at most, which still lifts it
    // off its own faces where no cap hides them. Elsewhere it keeps its lift, as does one on the
    // cut itself, such as the rim of a face cut along.
    const bool held =
        nearCut && !liesOnCut(a, b, min(liftOf(a, chordLift), liftOf(b, chordLift)), frame);
    bool2 ends = bool2(false); // at the cut, so not drawn on past it
    for (uint k = 0; held && k < frame.sectionPlaneCount; ++k) {
        const float4 plane = frame.sectionPlanes[k];
        const float overA = dot(plane.xyz, a) + plane.w, overB = dot(plane.xyz, b) + plane.w;
        if (!sectionEnters(plane, frame) || (overA > 0.0) == (overB > 0.0)) {
            continue; // one wholly cut away is clipped below
        }
        const float3 cut = mix(a, b, overA / (overA - overB));
        if (overA > 0.0) {
            alongA += distance(a, cut);
            a = cut;
            ends.x = true;
        } else {
            b = cut;
            ends.y = true;
        }
    }
    const float alongB = alongA + distance(a, b);
    const float4 clipA = frame.viewProjection * float4(lift(a), 1.0);
    const float4 clipB = frame.viewProjection * float4(lift(b), 1.0);
    if (kind == 0 || clipA.w <= 1e-6 || clipB.w <= 1e-6) {
        for (uint k = 0; k < joints * 2; ++k) {
            out.set_vertex(first + k, v);
        }
        return;
    }

    const float2 halfViewport = 0.5 * frame.viewport;
    const float2 screenA = clipA.xy / clipA.w * halfViewport;
    const float2 screenB = clipB.xy / clipB.w * halfViewport;
    const float2 span = screenB - screenA;
    const float length = metal::length(span);
    const float2 direction = length > 1e-4 ? span / length : float2(1.0, 0.0);
    const float2 normal = float2(-direction.y, direction.x);
    const float inked = kGhostLinePass ? style.ghostLine : style.crease;
    const float lined = (kind & kInked) != 0 ? inked : (kind & kTangent) != 0 ? style.tangent : 0.0;
    const float width = max(lined, (kind & kHighlighted) != 0 ? style.highlight : 0.0);
    const float halfWidth = 0.5 * width + 1.0; // a pixel more, for the soft edge

    // How near the cut a point of the line may be drawn, told at its middle, since a tilted cut
    // falls away across its width.
    const auto pixelAt = [&](float2 s) {
        return float2(s.x + halfViewport.x, halfViewport.y - s.y);
    };
    const auto shortOf = [&](float2 s, float unlifted) {
        return 0.5 * max(cutDepthAt(pixelAt(s), frame) - unlifted, 0.0);
    };
    // The middle joint: where the line, going on from its lifted end, comes to what the cut allows.
    float bend = 1.0;              // along the segment, in the world
    float2 unlifted = float2(0.0); // the ends' stored depths
    if (held) {
        const float4 atA = frame.viewProjection * float4(a, 1.0);
        const float4 atB = frame.viewProjection * float4(b, 1.0);
        unlifted = float2(atA.z / atA.w, atB.z / atB.w);
        const float overA = clipA.z / clipA.w - unlifted.x - shortOf(screenA, unlifted.x);
        const float overB = clipB.z / clipB.w - unlifted.y - shortOf(screenB, unlifted.y);
        if ((overA > 0.0) != (overB > 0.0)) {
            const float t = overA / (overA - overB); // along it on the screen
            bend = t * clipA.w / mix(clipB.w, clipA.w, t);
        }
    }

    v.kind = kind;
    for (uint k = 0; k < joints * 2; ++k) {
        const uint joint = k >> 1;
        const float t = joint == 0 ? 0.0 : joint == joints - 1 ? 1.0 : bend;
        const float side = (k & 1) != 0 ? 1.0 : -1.0;
        float4 clip = mix(clipA, clipB, t);
        const float along = t * clipB.w / clip.w; // on the screen
        const float2 middle = mix(screenA, screenB, along);
        // An end reaches past its corner, to join the next segment's.
        const float past = t == 0.0 ? (ends.x ? 0.0 : -0.5) : t == 1.0 ? (ends.y ? 0.0 : 0.5) : 0.0;
        float2 s = middle + direction * past * halfWidth + normal * side * halfWidth;
        // The composite samples at pixel + wobble, so a boundary appears shifted by minus the
        // wobble there; lines move with it.
        const float2 wobble = wobbleOffset(pixelAt(s), style);
        s -= float2(wobble.x, -wobble.y);
        if (held) {
            const float most =
                cutDepthAt(pixelAt(s), frame) - shortOf(middle, mix(unlifted.x, unlifted.y, along));
            clip.z = min(clip.z, most * clip.w);
        }
        v.position = float4(s / halfViewport * clip.w, clip.z, clip.w);
        v.across = side * halfWidth;
        v.along = mix(alongA / pixelWorldAt(a, frame), alongB / pixelWorldAt(b, frame), along);
        if (kSection) {
            const float3 at = mix(a, b, t);
            for (uint p = 0; p < kMaxSectionPlanes; ++p) {
                const float4 plane = frame.sectionPlanes[p];
                v.clip[p] = p < frame.sectionPlaneCount ? -(dot(plane.xyz, at) + plane.w) : 1.0;
            }
        }
        out.set_vertex(first + k, v);
    }
}

fragment InkOutput edgeFragment(EdgeFragmentIn in [[stage_in]],
                                constant StyleUniforms& style [[buffer(kBufferStyle)]]) {
    const float distance = abs(in.across);
    const auto cover = [&](float width) {
        return 1.0 - smoothstep(0.5 * width - 0.5, 0.5 * width + 0.5, distance);
    };
    // Ghost lines are dashed, 4 on and 3 off in points: the drafting sign for what is behind.
    const float period = 7.0 * style.pixelsPerPoint;
    const float phase = fract(in.along / period);
    const float soft = fwidth(in.along / period);
    float4 ink = float4(0.0);
    if (kGhostLinePass) {
        ink.g = (in.kind & kInked) != 0
                    ? cover(style.ghostLine) *
                          (1.0 - smoothstep(4.0 / 7.0 - soft, 4.0 / 7.0 + soft, phase))
                    : 0.0;
    } else {
        // A tangent's lighter ink goes where a crease's would, so where the two meet, the larger
        // value kept by the blend is the crease's.
        ink.r = (in.kind & kInked) != 0     ? cover(style.crease)
                : (in.kind & kTangent) != 0 ? style.tangentInk * cover(style.tangent)
                                            : 0.0;
        ink.b = (in.kind & kHighlighted) != 0 ? cover(style.highlight) : 0.0;
    }
    return {ink};
}
