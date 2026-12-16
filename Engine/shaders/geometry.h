// Decoding and culling shared by every pass that draws a definition's geometry.
#pragma once

#include "shared/gpu_types.h"
#include <metal_stdlib>

static inline float3 transformPoint(const device GpuOccurrence& occurrence, float3 p) {
    const float4 h = float4(p, 1.0);
    return float3(metal::dot(occurrence.rows[0], h), metal::dot(occurrence.rows[1], h),
                  metal::dot(occurrence.rows[2], h));
}

static inline float3 transformDirection(const device GpuOccurrence& occurrence, float3 v) {
    return float3(metal::dot(occurrence.rows[0].xyz, v), metal::dot(occurrence.rows[1].xyz, v),
                  metal::dot(occurrence.rows[2].xyz, v));
}

static inline float3 decodeOctahedral(short2 encoded) {
    const float2 f = float2(encoded) / 32767.0;
    float3 n = float3(f, 1.0 - metal::abs(f.x) - metal::abs(f.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - metal::abs(n.yx)) * metal::sign(n.xy);
    }
    return metal::normalize(n);
}

// A vertex's position in definition space. Integers first, so a vertex at the same grid point
// decodes to the same float wherever it is read, which keeps shared edges watertight and puts
// feature edges exactly on their surfaces. See ADR 0004.
static inline float3 decodePosition(const device GpuDefinition& definition, uint vertexIndex) {
    const device PackedVertex& v = definition.vertices[vertexIndex];
    uint3 grid = uint3(v.x, v.y, v.z);
    if ((definition.flags & kDefinitionWide) != 0) {
        const uint high = definition.highBits[vertexIndex];
        grid |= uint3(high & 0xFF, (high >> 8) & 0xFF, (high >> 16) & 0xFF) << 16;
    }
    return float3(grid) * definition.decodeScale + definition.boundsMin;
}

// A sphere's centre in world space, from bounds stored on the definition's 16-bit bounds grid.
static inline float3 boundsCenter(const device GpuDefinition& definition,
                                  const device GpuOccurrence& occurrence, ushort3 gridCenter) {
    return transformPoint(occurrence,
                          float3(gridCenter) * definition.boundsScale + definition.boundsMin);
}

// Whether a sphere can touch the view.
static inline bool sphereInView(float3 center, float radius, constant FrameUniforms& frame) {
    const float3 offset = center - frame.eye;
    const float x = metal::abs(metal::dot(offset, frame.right));
    const float y = metal::abs(metal::dot(offset, frame.up));
    const float depth = metal::dot(offset, frame.forward);
    if (frame.perspective != 0) {
        return depth >= -radius && x <= depth * frame.tanHalfX + radius * frame.secHalfX &&
               y <= depth * frame.tanHalfY + radius * frame.secHalfY;
    }
    return x <= frame.halfWidth + radius && y <= frame.halfHeight + radius;
}

// How far one pixel spans in the world at p: the same everywhere in an orthographic view, and in
// proportion to depth in perspective.
static inline float pixelWorldAt(float3 p, constant FrameUniforms& frame) {
    return frame.perspective != 0
               ? frame.worldPerPixel * metal::max(metal::dot(p - frame.eye, frame.forward), 0.0)
               : frame.worldPerPixel;
}

// Whether the view enters the kept region through `plane`, rather than leaving through it: the same
// for every pixel, since from the kept side of a plane a ray can only leave through it.
static inline bool sectionEnters(float4 plane, constant FrameUniforms& frame) {
    return frame.perspective != 0 ? metal::dot(plane.xyz, frame.eye) + plane.w > 0.0
                                  : metal::dot(plane.xyz, frame.forward) < 0.0;
}

// The stored depth of the cut at a pixel: of the plane its ray enters the kept region through last.
// Where it enters through none, nearer than anything is.
static inline float cutDepthAt(float2 pixel, constant FrameUniforms& frame) {
    const float3 at =
        float3(pixel.x / frame.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / frame.viewport.y * 2.0, 1.0);
    float depth = 2.0;
    for (uint k = 0; k < frame.sectionPlaneCount; ++k) {
        // One seen edge on has no depth to speak of.
        if (frame.sectionDepths[k].w != 0.0 && sectionEnters(frame.sectionPlanes[k], frame)) {
            depth = metal::min(depth, metal::dot(frame.sectionDepths[k].xyz, at));
        }
    }
    return depth;
}

// The least an opened part's inside is drawn behind where it is, in pixels at its depth: enough
// for depth precision where it lies flat on another part's face.
constant float kInsideSinkPixels = 0.5;
// How far a line reaches either side of its middle, in pixels: half the widest of a style's crease,
// highlight and ghost line, and the pixel of soft edge (edges.metal). Opaque surfaces are held
// back by their slope across this many pixels (surface.metal).
static inline float lineReach(constant StyleUniforms& style) {
    return 0.5 * metal::max(metal::max(style.crease, style.highlight), style.ghostLine) + 1.0;
}

// Each triangle's sides, while they are shown (surface.metal): ink at this share of the style's,
// fading to kTriangleCrowdedShare of that where the lines crowd, from kTriangleCrowding's second
// width across a triangle down to its first, in points. A dense mesh seen whole then reads as a
// tint, darker where it is denser, and coming closer brings each triangle out.
constant float kTriangleInk = 0.45;
constant float kTriangleCrowdedShare = 0.35;
constant float2 kTriangleCrowding = float2(1.5, 4.0);

// The flags a face shows: its occurrence's own, combined with any of its own, without its tone.
static inline uint faceFlags(OccurrenceState state, const device uchar* faceStates, uint face) {
    return (state.flags | uint(faceStates[state.facePage + face])) &
           (kStateHidden | kStateGhost | kStateSelected);
}

// Whether an extension lights the face, or its whole occurrence (ADR 0023).
static inline bool faceLit(OccurrenceState state, const device uchar* faceStates, uint face) {
    return (state.flags & kStateLit) != 0 ||
           (uint(faceStates[state.facePage + face]) & kFaceLit) != 0;
}

// The tone code an annotation gives a face, 0 for none.
static inline uint faceTone(OccurrenceState state, const device uchar* faceStates, uint face) {
    return (uint(faceStates[state.facePage + face]) >> kFaceToneShift) & kFaceToneCodes;
}
