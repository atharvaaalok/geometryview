// Annotation marks (ADR 0020, decision 6): each stroke of a shape a screen-space quad in its
// tone's colour, as the edges are, a strip of four corners, with the style's widths and wobble.
// They are drawn twice against the scene's depth, after the ghosts: first where the model hides
// them, faint and in the role's hidden pattern, leaving the model's ink to print over them; then
// where they are seen, solid, taking away the ink beneath as the view aids do, and writing their
// item's pick id. annotate.wgsl is the same.
#include "geometry.h"
#include "noise.h"
#include "shared/gpu_types.h"
#include <metal_stdlib>
using namespace metal;

// The pass for where marks are hidden; the other draws where they are seen.
constant bool kHiddenPass [[function_constant(12)]];
// Section planes are on, so marks are cut with the model.
constant bool kSection [[function_constant(4)]];

// Patterns, as a drawing's lines are, in points: on, off, ... over one period.
constant uint kSolid = 0;
constant uint kDashed = 1;  // a hidden line: 5 on, 3 off
constant uint kPhantom = 2; // a limit: long, short, short
constant uint kCentre = 3;  // a centre line: long, short

struct MarkVertex {
    float4 position [[position]];
    float clip [[clip_distance, function_constant(kSection)]][kMaxSectionPlanes];
    float across [[center_no_perspective]]; // pixels from the stroke's middle, signed
    float along [[center_no_perspective]];  // pixels along its line, for its pattern
    float4 color [[flat]];                  // with the stroke's own alpha
    float width [[flat]];                   // pixels
    uint pattern [[flat]];
    uint mark [[flat]];
};

struct MarkFragmentIn {
    float4 position [[position]];
    float across [[center_no_perspective]];
    float along [[center_no_perspective]];
    float4 color [[flat]];
    float width [[flat]];
    uint pattern [[flat]];
    uint mark [[flat]];
};

struct MarkOutput {
    float4 color [[color(kAttachmentColor)]];
    uint id [[color(kAttachmentId)]];
    float4 ink [[color(kAttachmentInk)]]; // blended to keep only 1 - alpha of what is there
};

static inline float2 wobbleOffset(float2 pixel, constant StyleUniforms& style) {
    if (style.wobble <= 0.0) {
        return float2(0.0);
    }
    const float2 q = pixel / style.wobblePeriod;
    return style.wobble * 2.0 *
           float2(valueNoise(q) - 0.5, valueNoise(q + float2(17.0, 9.0)) - 0.5);
}

static inline float4 unpackColor(uint rgba) {
    return float4(float(rgba & 0xFF), float((rgba >> 8) & 0xFF), float((rgba >> 16) & 0xFF),
                  255.0) /
           255.0;
}

vertex MarkVertex markVertex(uint vertexId [[vertex_id]], uint instance [[instance_id]],
                             constant FrameUniforms& frame [[buffer(kBufferFrame)]],
                             constant StyleUniforms& style [[buffer(kBufferStyle)]],
                             const device MarkSegment* marks [[buffer(kBufferMarks)]]) {
    const MarkSegment s = marks[instance];
    const uint k = vertexId; // a strip of four: start's two sides, then end's
    const uint stroke = (s.flags & kMarkStrokeMask) >> kMarkStrokeShift;
    const uint role = (s.flags & kMarkRoleMask) >> kMarkRoleShift;
    const uint tone = min(s.flags & kMarkToneMask, 5u);
    const bool second = (s.flags & kMarkSecond) != 0;

    MarkVertex v;
    v.position = float4(0.0, 0.0, 2.0, 1.0);
    v.across = 0.0;
    v.along = 0.0;
    v.color = float4(0.0);
    v.width = 0.0;
    v.pattern = kSolid;
    v.mark = s.mark;
    if (kSection) {
        for (uint p = 0; p < kMaxSectionPlanes; ++p) {
            v.clip[p] = 1.0;
        }
    }
    // Its item's disclosure: left out, and so never chosen, while it doesn't show.
    const uint hide = frame.markFocus == 0 ? kMarkHideIdle : kMarkHideAside;
    if ((s.flags & hide) != 0 && frame.markFocus != s.mark + 1) {
        return v;
    }

    float3 a = s.a.xyz, b = s.b.xyz;
    float alongA = s.a.w;
    // Strokes drawn about one point on screen: a point's cross, an axis seen end on, an arrow.
    const bool aboutA = stroke == kStrokeCross || stroke == kStrokeEndOn || stroke == kStrokeArrow;
    // In perspective, a line reaching behind the camera is cut where it crosses the near plane.
    if (frame.perspective != 0) {
        const float near = frame.depthNear * 1.001;
        const float wa = dot(a - frame.eye, frame.forward), wb = dot(b - frame.eye, frame.forward);
        if (wa < near && (aboutA || wb < near)) {
            return v;
        } else if (!aboutA && wa < near) {
            const float3 cut = mix(a, b, (near - wa) / (wb - wa));
            alongA += distance(a, cut);
            a = cut;
        } else if (!aboutA && wb < near) {
            b = mix(a, b, (near - wa) / (wb - wa));
        }
    }
    const float alongB = alongA + distance(a, b);
    // Toward the eye by half again the edges' floor, so a mark drawn on a face is seen on it.
    const auto lift = [&](float3 p) {
        const float offset = 1.5 * frame.edgeFloor * style.pixelsPerPoint * pixelWorldAt(p, frame);
        const float3 toward = frame.perspective != 0 ? normalize(frame.eye - p) : -frame.forward;
        return p + toward * offset;
    };
    const float4 clipA = frame.viewProjection * float4(lift(a), 1.0);
    const float4 clipB = frame.viewProjection * float4(lift(b), 1.0);
    if (clipA.w <= 1e-6 || (!aboutA && clipB.w <= 1e-6)) {
        return v;
    }
    const float2 halfViewport = 0.5 * frame.viewport;
    const float2 screenA = clipA.xy / clipA.w * halfViewport;
    const float2 screenB = clipB.w > 1e-6 ? clipB.xy / clipB.w * halfViewport : screenA;
    const float pt = style.pixelsPerPoint;

    // The stroke's two ends on screen, and its width by role: a result heavy, a measure and a
    // limit thin, as on a drawing; fainter and a little thinner where hidden.
    const float base = max(style.highlight, pt);
    const float roleWidth[4] = {1.0, 0.7, 0.6, 1.6};
    float width = base * roleWidth[role] * (kHiddenPass ? 0.8 : 1.0);
    float2 p0 = screenA, p1 = screenB;
    bool screenAlong = false; // the pattern measured on screen rather than along the model
    const float2 span = screenB - screenA;
    const float spanLength = length(span);
    const float endOn = 2.0 * pt; // an axis shorter than this on screen is seen end on
    uint pattern = kSolid;
    if (stroke == kStrokeLine) {
        const uint seen[4] = {kSolid, kPhantom, kSolid, kSolid};
        const uint hidden[4] = {kDashed, kPhantom, kSolid, kDashed};
        pattern = kHiddenPass ? hidden[role] : seen[role];
    } else if (stroke == kStrokeAxis) {
        if (spanLength < endOn) {
            return v; // its centre cross stands for it
        }
        // Carried past both ends, as a centre line is.
        const float2 d = span / spanLength;
        p0 = screenA - d * 6.0 * pt;
        p1 = screenB + d * 6.0 * pt;
        pattern = kCentre;
        screenAlong = true;
    } else if (stroke == kStrokeEndOn || stroke == kStrokeCross) {
        if (stroke == kStrokeEndOn && spanLength >= endOn) {
            return v;
        }
        const float2 d = stroke == kStrokeCross
                             ? (second ? float2(0.7071, -0.7071) : float2(0.7071, 0.7071))
                             : (second ? float2(0.0, 1.0) : float2(1.0, 0.0));
        const float reach = (stroke == kStrokeCross ? 5.0 : 8.0) * pt;
        p0 = screenA - d * reach;
        p1 = screenA + d * reach;
        width = min(width, base);
    } else if (stroke == kStrokeArrow) {
        // From the tip back toward the other end, turned 18 degrees to one side.
        const float2 back = spanLength > 1e-4 ? span / spanLength : float2(1.0, 0.0);
        const float turn = second ? -0.3142 : 0.3142;
        const float2 d = float2(back.x * cos(turn) - back.y * sin(turn),
                                back.x * sin(turn) + back.y * cos(turn));
        p0 = screenA;
        p1 = screenA + d * 9.0 * pt;
        width = min(width, base);
    } else {
        return v;
    }

    const float2 line = p1 - p0;
    const float lineLength = length(line);
    const float2 direction = lineLength > 1e-4 ? line / lineLength : float2(1.0, 0.0);
    const float2 normal = float2(-direction.y, direction.x);
    const float halfWidth = 0.5 * width + 1.0; // a pixel more, for the soft edge

    float alpha = kHiddenPass ? (role == kRoleLimit || role == kRoleMeasure ? 0.35 : 0.5) : 1.0;
    // While an item is focused, the others' marks step back.
    if (frame.markFocus != 0 && frame.markFocus != s.mark + 1) {
        alpha *= 0.3;
    }
    const float4 color = unpackColor(style.toneSwatches[tone / 4][tone % 4]);

    const float t = float(k >> 1);
    const float side = (k & 1) != 0 ? 1.0 : -1.0;
    // Carried past each end by half its half width, to fill a corner, but not into a stroke it
    // runs on into smoothly.
    const bool runsOn = (s.flags & (t == 0.0 ? kMarkSmoothA : kMarkSmoothB)) != 0;
    float2 q = mix(p0, p1, t) + direction * (t * 2.0 - 1.0) * (runsOn ? 0.0 : halfWidth * 0.5) +
               normal * side * halfWidth;
    // The composite samples outlines at pixel + wobble; marks move with the model's lines.
    const float2 pixel = float2(q.x + halfViewport.x, halfViewport.y - q.y);
    const float2 wobble = wobbleOffset(pixel, style);
    q -= float2(wobble.x, -wobble.y);
    const float4 clip = aboutA ? clipA : mix(clipA, clipB, t);
    v.position = float4(q / halfViewport * clip.w, clip.z, clip.w);
    v.across = side * halfWidth;
    v.along = screenAlong || aboutA
                  ? t * lineLength
                  : mix(alongA / pixelWorldAt(a, frame), alongB / pixelWorldAt(b, frame), t);
    v.color = float4(color.rgb, alpha);
    v.width = width;
    v.pattern = pattern;
    if (kSection) {
        const float3 at = aboutA ? a : mix(a, b, t);
        for (uint p = 0; p < kMaxSectionPlanes; ++p) {
            const float4 plane = frame.sectionPlanes[p];
            v.clip[p] = p < frame.sectionPlaneCount ? -(dot(plane.xyz, at) + plane.w) : 1.0;
        }
    }
    return v;
}

// How much of a pattern is on at `along` pixels, softened across a pixel.
static inline float patternCover(uint pattern, float along, float pt) {
    if (pattern == kSolid) {
        return 1.0;
    }
    // Each pattern's on stretches as the start and end of each over its period, in points.
    float period = 8.0;
    float4 on0 = float4(0.0, 5.0, 0.0, 0.0), on1 = float4(0.0);
    if (pattern == kPhantom) {
        period = 24.0;
        on0 = float4(0.0, 14.0, 16.0, 18.0);
        on1 = float4(20.0, 22.0, 0.0, 0.0);
    } else if (pattern == kCentre) {
        period = 20.0;
        on0 = float4(0.0, 13.0, 15.0, 17.0);
    }
    const float x = fract(along / (period * pt)) * period;
    const float soft = max(fwidth(along) / pt, 1e-3);
    const auto stretch = [&](float start, float end) {
        return end <= start ? 0.0
                            : smoothstep(start - soft, start + soft, x) *
                                  (1.0 - smoothstep(end - soft, end + soft, x));
    };
    return max(max(stretch(on0.x, on0.y), stretch(on0.z, on0.w)), stretch(on1.x, on1.y));
}

fragment MarkOutput markFragment(MarkFragmentIn in [[stage_in]],
                                 constant StyleUniforms& style [[buffer(kBufferStyle)]]) {
    const float distance = abs(in.across);
    const float cover = 1.0 - smoothstep(0.5 * in.width - 0.5, 0.5 * in.width + 0.5, distance);
    const float alpha =
        in.color.a * cover * patternCover(in.pattern, in.along, style.pixelsPerPoint);
    return {float4(in.color.rgb, alpha), kMarkIdBase + in.mark, float4(0.0, 0.0, 0.0, alpha)};
}
