// Triangle mode (ADR 0021). The ray test for the triangle under the pointer, in three dispatches
// of a thread per meshlet of the definition: each meets the line or not, and if it does, tests its
// triangles of the face drawn there, keeping its nearest and lowering the least distance found;
// each then offers its triangle if it is at that distance, lowering the least number; the one
// holding the winner writes it out, as the answer and as the hovered mark. Then the marks: each
// triangle a tinted fill and its three sides, lifted toward the eye as marks are, tested against
// the scene's depth and writing colour alone. triangles.wgsl is the same.
#include "geometry.h"
#include "shared/gpu_types.h"
#include <metal_stdlib>
using namespace metal;

constant bool kSection [[function_constant(4)]];

enum TriangleQueryBuffer : unsigned {
    kQueryQuery = 0,
    kQueryDefinitions = 1,
    kQueryAnswer = 2,
    kQueryScratch = 3, // per meshlet: its nearest distance's bits, and that triangle
    kQueryHover = 4,   // the hovered mark
};

constant uint kNone = 0xFFFFFFFFu;

// Where the line meets a triangle, as a distance along it, or a negative number for a miss; both
// sides count, so a triangle facing away is found too.
static inline float lineMeets(float3 a, float3 b, float3 c, float3 origin, float3 direction,
                              thread bool& met) {
    const float3 e1 = b - a, e2 = c - a;
    const float3 p = cross(direction, e2);
    const float det = dot(e1, p);
    met = false;
    if (abs(det) <= 1e-12 * length(e1) * length(e2)) {
        return 0.0;
    }
    const float inverse = 1.0 / det;
    const float3 s = origin - a;
    const float u = dot(s, p) * inverse;
    const float3 q = cross(s, e1);
    const float v = dot(direction, q) * inverse;
    constexpr float kSlack = 1e-5;
    if (u < -kSlack || v < -kSlack || u + v > 1.0 + kSlack) {
        return 0.0;
    }
    met = true;
    return dot(e2, q) * inverse;
}

kernel void triangleTest(uint m [[thread_position_in_grid]],
                         constant TriangleQuery& query [[buffer(kQueryQuery)]],
                         const device GpuDefinition* definitions [[buffer(kQueryDefinitions)]],
                         device TriangleAnswer& answer [[buffer(kQueryAnswer)]],
                         device uint2* scratch [[buffer(kQueryScratch)]]) {
    if (m >= query.meshletCount) {
        return;
    }
    scratch[m] = uint2(kNone, kNone);
    const device GpuDefinition& definition = definitions[query.definition];
    const Meshlet meshlet = definition.meshlets[m];
    const float3 origin = query.origin.xyz, direction = query.direction.xyz;
    // The line's distance from the meshlet's bounding sphere, on the definition's bounds grid.
    const float3 center =
        float3(meshlet.centerX, meshlet.centerY, meshlet.centerZ) * definition.boundsScale +
        definition.boundsMin;
    const float radius = float(meshlet.radius) * definition.boundsStep;
    const float3 offset = center - origin;
    const float along = dot(offset, direction);
    if (dot(offset, offset) - along * along > radius * radius) {
        return;
    }
    const uint last = max(uint(meshlet.vertexCount), 1u) - 1;
    float best = INFINITY;
    uint winner = kNone;
    for (uint t = 0; t < meshlet.triangleCount; ++t) {
        const uint packed = definition.triangles[meshlet.triangleOffset + t];
        const uint i0 = meshlet.vertexOffset + min(packed & 0xFF, last);
        const uint i1 = meshlet.vertexOffset + min((packed >> 8) & 0xFF, last);
        const uint i2 = meshlet.vertexOffset + min((packed >> 16) & 0xFF, last);
        if (meshlet.faceBase + definition.vertices[i0].localFace != query.face ||
            max(max(i0, i1), i2) >= definition.vertexCount) {
            continue;
        }
        bool met = false;
        const float distance =
            abs(lineMeets(decodePosition(definition, i0), decodePosition(definition, i1),
                          decodePosition(definition, i2), origin, direction, met));
        if (met && distance < best) {
            best = distance;
            winner = meshlet.triangleOffset + t;
        }
    }
    if (winner != kNone) {
        scratch[m] = uint2(as_type<uint>(best), winner);
        atomic_fetch_min_explicit(reinterpret_cast<device atomic_uint*>(&answer.best),
                                  as_type<uint>(best), memory_order_relaxed);
    }
}

kernel void triangleChoose(uint m [[thread_position_in_grid]],
                           constant TriangleQuery& query [[buffer(kQueryQuery)]],
                           device TriangleAnswer& answer [[buffer(kQueryAnswer)]],
                           const device uint2* scratch [[buffer(kQueryScratch)]],
                           device TriangleMark& hover [[buffer(kQueryHover)]]) {
    if (m == 0) {
        hover.flags = 0; // nothing hovered unless the last dispatch finds a winner
    }
    if (m >= query.meshletCount) {
        return;
    }
    const uint2 mine = scratch[m];
    if (mine.y != kNone && mine.x == answer.best) {
        atomic_fetch_min_explicit(reinterpret_cast<device atomic_uint*>(&answer.winner), mine.y,
                                  memory_order_relaxed);
    }
}

// The meshlet holding the winner writes it out, as the answer and as the hovered mark.
kernel void triangleFinish(uint m [[thread_position_in_grid]],
                           constant TriangleQuery& query [[buffer(kQueryQuery)]],
                           const device GpuDefinition* definitions [[buffer(kQueryDefinitions)]],
                           device TriangleAnswer& answer [[buffer(kQueryAnswer)]],
                           device TriangleMark& hover [[buffer(kQueryHover)]]) {
    const uint winner = answer.winner;
    if (m >= query.meshletCount || winner == kNone) {
        return;
    }
    const device GpuDefinition& definition = definitions[query.definition];
    const Meshlet meshlet = definition.meshlets[m];
    if (winner < meshlet.triangleOffset ||
        winner >= meshlet.triangleOffset + meshlet.triangleCount) {
        return;
    }
    const uint last = max(uint(meshlet.vertexCount), 1u) - 1;
    const uint packed = definition.triangles[winner];
    const auto corner = [&](uint shift) {
        return float4(
            decodePosition(definition, meshlet.vertexOffset + min((packed >> shift) & 0xFF, last)),
            0.0);
    };
    TriangleMark mark;
    mark.a = corner(0);
    mark.b = corner(8);
    mark.c = corner(16);
    mark.occurrence = query.occurrence;
    mark.flags = kTriangleMarkHovered;
    mark.pad0 = mark.pad1 = 0;
    answer.mark = mark;
    answer.found = 1;
    hover = mark;
}

// ---- The marks
// -----------------------------------------------------------------------------------

struct TriangleVertex {
    float4 position [[position]];
    float clip [[clip_distance, function_constant(kSection)]][kMaxSectionPlanes];
    float across [[center_no_perspective]]; // pixels from a side's middle; 0 in the fill
    float4 color [[flat]];
    float width [[flat]]; // a side's, pixels; 0 for the fill
};

struct TriangleFragmentIn {
    float4 position [[position]];
    float across [[center_no_perspective]];
    float4 color [[flat]];
    float width [[flat]];
};

static inline float4 unpackTexel(uint rgba) {
    return float4(float(rgba & 0xFF), float((rgba >> 8) & 0xFF), float((rgba >> 16) & 0xFF),
                  255.0) /
           255.0;
}

// Each mark is 21 vertices: its fill, then its three sides, two triangles each.
vertex TriangleVertex triangleMarkVertex(uint vertexId [[vertex_id]], uint instance [[instance_id]],
                                         constant FrameUniforms& frame [[buffer(kBufferFrame)]],
                                         constant StyleUniforms& style [[buffer(kBufferStyle)]],
                                         const device GpuOccurrence* occurrences
                                         [[buffer(kBufferOccurrences)]],
                                         const device TriangleMark* marks
                                         [[buffer(kBufferMarks)]]) {
    const TriangleMark mark = marks[instance];
    TriangleVertex v;
    v.position = float4(0.0, 0.0, 2.0, 1.0);
    v.across = 0.0;
    v.color = float4(0.0);
    v.width = 0.0;
    if (kSection) {
        for (uint p = 0; p < kMaxSectionPlanes; ++p) {
            v.clip[p] = 1.0;
        }
    }
    if (mark.flags == 0) {
        return v;
    }
    const device GpuOccurrence& occurrence = occurrences[mark.occurrence];
    const float3 corners[3] = {transformPoint(occurrence, mark.a.xyz),
                               transformPoint(occurrence, mark.b.xyz),
                               transformPoint(occurrence, mark.c.xyz)};
    // Toward the eye by half again the edges' floor, so it is seen on its own surface.
    const auto lift = [&](float3 p) {
        const float offset = 1.5 * frame.edgeFloor * style.pixelsPerPoint * pixelWorldAt(p, frame);
        const float3 toward = frame.perspective != 0 ? normalize(frame.eye - p) : -frame.forward;
        return p + toward * offset;
    };
    // Tinted as a hovered or selected face is, and outlined in ink, as its highlighted edges are.
    const bool hovered = (mark.flags & kTriangleMarkHovered) != 0;
    const float3 tint = hovered ? style.hover : unpackTexel(style.selection.y).rgb;
    const float fill = hovered ? max(style.hoverAmount, 0.3) : 0.5;
    float3 at;
    if (vertexId < 3) {
        at = corners[vertexId];
        v.position = frame.viewProjection * float4(lift(at), 1.0);
        v.color = float4(tint, fill);
    } else {
        // A side: a quad across the segment on screen, at least 1.5 pixels wide.
        const uint side = (vertexId - 3) / 6, k = (vertexId - 3) % 6;
        const float3 a = corners[side], b = corners[(side + 1) % 3];
        const float4 clipA = frame.viewProjection * float4(lift(a), 1.0);
        const float4 clipB = frame.viewProjection * float4(lift(b), 1.0);
        if (clipA.w <= 1e-6 || clipB.w <= 1e-6) {
            return v;
        }
        const float2 halfViewport = 0.5 * frame.viewport;
        const float2 screenA = clipA.xy / clipA.w * halfViewport;
        const float2 screenB = clipB.xy / clipB.w * halfViewport;
        const float2 line = screenB - screenA;
        const float lineLength = length(line);
        const float2 direction = lineLength > 1e-4 ? line / lineLength : float2(1.0, 0.0);
        const float2 normal = float2(-direction.y, direction.x);
        const float width = max(1.5, max(style.highlight, style.pixelsPerPoint));
        const float halfWidth = 0.5 * width + 1.0; // a pixel more, for the soft edge
        // A selected triangle's sides fade as it grows small on screen, so that many small ones
        // read as one tinted region, not a mesh of ink. The hovered one keeps them, to be found.
        float shown = 1.0;
        const float4 clipC = frame.viewProjection * float4(lift(corners[(side + 2) % 3]), 1.0);
        if (!hovered && clipC.w > 1e-6) {
            const float2 screenC = clipC.xy / clipC.w * halfViewport;
            const float2 toC = screenC - screenA;
            const float doubled = abs(line.x * toC.y - line.y * toC.x);
            const float longest = max(lineLength, max(length(toC), length(screenC - screenB)));
            const float altitude = doubled / max(longest, 1e-4);
            shown = smoothstep(2.0 * width, 6.0 * width, altitude);
            if (shown <= 0.0) {
                return v;
            }
        }
        // Two triangles: (0, 1, 2) and (2, 1, 3) of a strip's four corners.
        const uint corner[6] = {0, 1, 2, 2, 1, 3};
        const uint c = corner[k];
        const float t = float(c >> 1);
        const float sideSign = (c & 1) != 0 ? 1.0 : -1.0;
        const float2 q = mix(screenA, screenB, t) + direction * (t * 2.0 - 1.0) * halfWidth * 0.5 +
                         normal * sideSign * halfWidth;
        const float4 clip = mix(clipA, clipB, t);
        v.position = float4(q / halfViewport * clip.w, clip.z, clip.w);
        v.across = sideSign * halfWidth;
        v.width = width;
        v.color = float4(style.ink, style.inkAlpha * shown);
        at = mix(a, b, t);
    }
    if (kSection) {
        for (uint p = 0; p < kMaxSectionPlanes; ++p) {
            const float4 plane = frame.sectionPlanes[p];
            v.clip[p] = p < frame.sectionPlaneCount ? -(dot(plane.xyz, at) + plane.w) : 1.0;
        }
    }
    return v;
}

fragment float4 triangleMarkFragment(TriangleFragmentIn in [[stage_in]]) {
    if (in.width == 0.0) {
        return in.color;
    }
    const float distance = abs(in.across);
    const float cover = 1.0 - smoothstep(0.5 * in.width - 0.5, 0.5 * in.width + 0.5, distance);
    return float4(in.color.rgb, in.color.a * cover);
}
