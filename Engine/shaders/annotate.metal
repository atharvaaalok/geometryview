// Annotation marks (ADR 0020, decision 6): each stroke of a shape a screen-space quad in its
// tone's colour, as the edges are, a strip of four corners, with the style's widths and wobble.
// They are drawn twice against the scene's depth, after the ghosts: first where the model hides
// them, faint and in the role's hidden pattern, leaving the model's ink to print over them; then
// where they are seen, solid, taking away the ink beneath as the view aids do, and writing their
// item's pick id. An extension's drawing (kMarkOwn, ADR 0023) gives its own colour, width, pattern,
// how it shows where hidden, and its lift, and may be anchored on the view or be a dot. One on the
// view is over the model: in the main pass it writes its pick id alone, and its colour comes in a
// third pass, after the outlines, as labels do. annotate.wgsl is the same.
#include "geometry.h"
#include "noise.h"
#include "shared/gpu_types.h"
#include <metal_stdlib>
using namespace metal;

// The pass for where marks are hidden; the other draws where they are seen.
constant bool kHiddenPass [[function_constant(12)]];
// Section planes are on, so marks are cut with the model.
constant bool kSection [[function_constant(4)]];
// The pass over the composited frame, for marks on the view alone.
constant bool kOverPass [[function_constant(14)]];

// Patterns, as a drawing's lines are, in points: on, off, ... over one period.
constant uint kSolid = 0;
constant uint kDashed = 1;  // a hidden line: 5 on, 3 off
constant uint kPhantom = 2; // a limit: long, short, short
constant uint kCentre = 3;  // a centre line: long, short

// A pattern as the fragments read it: up to four stretches on, start and end in points, over a
// period in points; a period of 0 is solid.
struct Pattern {
    float4 on0;
    float4 on1;
    float period;
};

static inline Pattern builtInPattern(uint pattern) {
    if (pattern == kDashed) {
        return {float4(0.0, 5.0, 0.0, 0.0), float4(0.0), 8.0};
    } else if (pattern == kPhantom) {
        return {float4(0.0, 14.0, 16.0, 18.0), float4(20.0, 22.0, 0.0, 0.0), 24.0};
    } else if (pattern == kCentre) {
        return {float4(0.0, 13.0, 15.0, 17.0), float4(0.0), 20.0};
    }
    return {float4(0.0), float4(0.0), 0.0};
}

struct MarkVertex {
    float4 position [[position]];
    float clip [[clip_distance, function_constant(kSection)]][kMaxSectionPlanes];
    float across [[center_no_perspective]]; // pixels from the stroke's middle, signed
    float along [[center_no_perspective]];  // pixels along its line, for its pattern
    float4 color [[flat]];                  // with the stroke's own alpha
    float width [[flat]];                   // pixels
    float4 on0 [[flat]];                    // its pattern (Pattern)
    float4 on1 [[flat]];
    float period [[flat]];
    uint dotShape [[flat]]; // 0 for a stroke; a dot's MarkDotShape plus one
    uint mark [[flat]];
};

struct MarkFragmentIn {
    float4 position [[position]];
    float across [[center_no_perspective]];
    float along [[center_no_perspective]];
    float4 color [[flat]];
    float width [[flat]];
    float4 on0 [[flat]];
    float4 on1 [[flat]];
    float period [[flat]];
    uint dotShape [[flat]];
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
    const bool own = (s.flags & kMarkOwn) != 0;
    const bool onView = own && (s.flags & kMarkView) != 0;
    const uint hiddenMode = own ? (s.look & kMarkHiddenMask) >> kMarkHiddenShift : kHiddenDashed;

    MarkVertex v;
    v.position = float4(0.0, 0.0, 2.0, 1.0);
    v.across = 0.0;
    v.along = 0.0;
    v.color = float4(0.0);
    v.width = 0.0;
    v.on0 = float4(0.0);
    v.on1 = float4(0.0);
    v.period = 0.0;
    v.dotShape = 0;
    v.mark = s.mark;
    if (kSection) {
        for (uint p = 0; p < kMaxSectionPlanes; ++p) {
            v.clip[p] = 1.0;
        }
    }
    if (stroke == kStrokeNone || (kOverPass && !onView)) {
        return v; // a pattern, not a stroke; or not the pass's
    }
    // Its item's disclosure: left out, and so never chosen, while it doesn't show. An extension's
    // drawing has none of the kit's focus.
    const uint hide = frame.markFocus == 0 ? kMarkHideIdle : kMarkHideAside;
    if (!own && (s.flags & hide) != 0 && frame.markFocus != s.mark + 1) {
        return v;
    }
    // Where hidden, an own mark shows as it asks; one on the view is never hidden.
    if (kHiddenPass && (onView || hiddenMode == kHiddenHide)) {
        return v;
    }

    const float pt = style.pixelsPerPoint;
    const float2 halfViewport = 0.5 * frame.viewport;
    float3 a = s.a.xyz, b = s.b.xyz;
    float alongA = s.a.w;
    // Strokes drawn about one point on screen: a point's cross, an axis seen end on, an arrow.
    const bool aboutA = stroke == kStrokeCross || stroke == kStrokeEndOn || stroke == kStrokeArrow;
    // In perspective, a line reaching behind the camera is cut where it crosses the near plane.
    if (frame.perspective != 0 && !onView) {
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
    // Toward the eye by half again the edges' floor, so a mark drawn on a face is seen on it, and
    // by an own mark's lift.
    const float bias = own ? float((s.look & kMarkBiasMask) >> kMarkBiasShift) * 0.25 : 0.0;
    const auto lift = [&](float3 p) {
        const float offset = (1.5 * frame.edgeFloor + bias) * pt * pixelWorldAt(p, frame);
        const float3 toward = frame.perspective != 0 ? normalize(frame.eye - p) : -frame.forward;
        return p + toward * offset;
    };
    float4 clipA, clipB;
    if (onView) {
        // Points from the view's top left, nearest of all in the reversed depth.
        const auto onScreen = [&](float3 p) {
            return float4((p.x * pt - halfViewport.x) / halfViewport.x,
                          (halfViewport.y - p.y * pt) / halfViewport.y, 1.0, 1.0);
        };
        clipA = onScreen(a);
        clipB = onScreen(b);
    } else {
        clipA = frame.viewProjection * float4(lift(a), 1.0);
        clipB = frame.viewProjection * float4(lift(b), 1.0);
    }
    if (clipA.w <= 1e-6 || (!aboutA && clipB.w <= 1e-6)) {
        return v;
    }
    float2 screenA = clipA.xy / clipA.w * halfViewport;
    float2 screenB = clipB.w > 1e-6 ? clipB.xy / clipB.w * halfViewport : screenA;
    // A dimension's stroke stands off its points on screen: square to the line from a to b, toward
    // the side facing up the screen, as its value is set, by its offset in points. An extension
    // line runs out from its point, from a gap off it to as far past the line.
    const uint stand = own && !onView ? (s.flags & kMarkStandMask) >> kMarkStandShift : kStandNone;
    bool extension = false;
    if (stand != kStandNone) {
        const float2 span0 = screenB - screenA;
        const float length0 = length(span0);
        float2 n = length0 > 1e-4 ? float2(-span0.y, span0.x) / length0 : float2(0.0, 1.0);
        // Toward a dimension's side, where it gives one: which way it lies on screen at its
        // middle, pixels a unit, while it lies more than about a degree off the line and off the
        // line of sight; else up.
        float2 side = float2(0.0);
        float seen = 0.0;
        if ((s.look & kMarkPatternMask) != 0 && length0 > 1e-4) {
            const device MarkPattern& given =
                *(const device MarkPattern*)&marks[(s.look & kMarkPatternMask) - 1];
            const float2 zGiven = unpack_snorm2x16_to_float(given.sideZ);
            if (zGiven.y > 0.5) {
                const float4 d = frame.viewProjection *
                                 float4(unpack_snorm2x16_to_float(given.sideXY), zGiven.x, 0.0);
                const float4 m = frame.viewProjection * float4(0.5 * (s.a.xyz + s.b.xyz), 1.0);
                side = (d.xy * m.w - m.xy * d.w) / (m.w * m.w) * halfViewport;
                seen = 0.02 * length0 / max(distance(s.a.xyz, s.b.xyz), 1e-12);
            }
        }
        const float reach = length(side);
        const bool sided =
            reach > seen && seen > 0.0 && abs(dot(side, span0)) < 0.9998 * reach * length0;
        if (sided ? dot(n, side) < 0.0 : dot(n, float2(-0.2, 0.98)) < 0.0) {
            n = -n;
        }
        const float offset = float(as_type<int>(s.flags) >> kMarkOffsetShift) * 0.25 * pt;
        if (stand == kStandLine) {
            screenA += n * offset;
            screenB += n * offset;
        } else {
            const bool fromA = stand == kStandFromA;
            const float2 at = fromA ? screenA : screenB;
            const float sign = offset < 0.0 ? -1.0 : 1.0;
            const float gap = 2.0 * pt;
            if (abs(offset) <= gap) {
                return v; // no room between its point and the line
            }
            screenA = at + n * sign * gap;
            screenB = at + n * (offset + sign * gap);
            if (fromA) {
                clipB = clipA;
                b = a;
            } else {
                clipA = clipB;
                a = b;
            }
            extension = true;
        }
    }

    // The stroke's two ends on screen, and its width by role: a result heavy, a measure and a
    // limit thin, as on a drawing; fainter and a little thinner where hidden. An own mark's width
    // is its own.
    const float base = max(style.highlight, pt);
    const float roleWidth[4] = {1.0, 0.7, 0.6, 1.6};
    float width =
        own && s.b.w > 0.0 ? s.b.w * pt : base * roleWidth[role] * (kHiddenPass ? 0.8 : 1.0);
    float2 p0 = screenA, p1 = screenB;
    bool screenAlong = false; // the pattern measured on screen rather than along the model
    const float2 span = screenB - screenA;
    const float spanLength = length(span);
    const float endOn = 2.0 * pt; // an axis shorter than this on screen is seen end on
    // A drawing's dimension too short on screen for its arrows inside: they go outside it,
    // pointing in, and its line runs on past them.
    const bool outside =
        own && (s.flags & kMarkDimension) != 0 && spanLength < float(kArrowsInsidePoints) * pt;
    Pattern pattern = builtInPattern(kSolid);
    uint dotShape = 0;
    if (stroke == kStrokeLine) {
        const uint seen[4] = {kSolid, kPhantom, kSolid, kSolid};
        const uint hidden[4] = {kDashed, kPhantom, kSolid, kDashed};
        if (!own) {
            pattern = builtInPattern(kHiddenPass ? hidden[role] : seen[role]);
        } else if (kHiddenPass && hiddenMode == kHiddenDashed) {
            pattern = builtInPattern(kDashed);
        } else if ((s.look & kMarkPatternMask) != 0) {
            const device MarkPattern& given =
                *(const device MarkPattern*)&marks[(s.look & kMarkPatternMask) - 1];
            pattern = {given.on0, given.on1, given.period};
        }
        screenAlong = onView || extension || outside;
        if (outside) {
            const float2 d = spanLength > 1e-4 ? span / spanLength : float2(1.0, 0.0);
            const float past = float(kArrowPoints + kDimensionStubPoints) * pt;
            p0 = screenA - d * past;
            p1 = screenB + d * past;
        }
    } else if (stroke == kStrokeDot) {
        // A shape about a, `width` across, with a pixel more each way for its soft edge.
        const float reach = 0.5 * width + 1.0;
        p0 = screenA - float2(reach, 0.0);
        p1 = screenA + float2(reach, 0.0);
        dotShape = 1 + ((s.look & kMarkDotMask) >> kMarkDotShift);
    } else if (stroke == kStrokeAxis) {
        if (spanLength < endOn) {
            return v; // its centre cross stands for it
        }
        // Carried past both ends, as a centre line is.
        const float2 d = span / spanLength;
        p0 = screenA - d * 6.0 * pt;
        p1 = screenB + d * 6.0 * pt;
        pattern = builtInPattern(kCentre);
        screenAlong = true;
    } else if (stroke == kStrokeEndOn || stroke == kStrokeCross) {
        // A cross an extension draws is `width` across, its strokes as heavy as the style's.
        if (stroke == kStrokeEndOn && spanLength >= endOn) {
            return v;
        }
        const float2 d = stroke == kStrokeCross
                             ? (second ? float2(0.7071, -0.7071) : float2(0.7071, 0.7071))
                             : (second ? float2(0.0, 1.0) : float2(1.0, 0.0));
        const float reach = own && stroke == kStrokeCross && s.b.w > 0.0
                                ? 0.5 * width
                                : (stroke == kStrokeCross ? 5.0 : 8.0) * pt;
        p0 = screenA - d * reach;
        p1 = screenA + d * reach;
        width = min(width, base);
    } else if (stroke == kStrokeArrow) {
        // From the tip back toward the other end, turned 18 degrees to one side; outside, away
        // from it.
        const float2 toward = spanLength > 1e-4 ? span / spanLength : float2(1.0, 0.0);
        const float2 back = outside ? -toward : toward;
        const float turn = second ? -0.3142 : 0.3142;
        const float2 d = float2(back.x * cos(turn) - back.y * sin(turn),
                                back.x * sin(turn) + back.y * cos(turn));
        p0 = screenA;
        p1 = screenA + d * float(kArrowPoints) * pt;
        width = min(width, base);
    } else {
        return v;
    }

    const float2 line = p1 - p0;
    const float lineLength = length(line);
    const float2 direction = lineLength > 1e-4 ? line / lineLength : float2(1.0, 0.0);
    const float2 normal = float2(-direction.y, direction.x);
    const float halfWidth = 0.5 * width + 1.0; // a pixel more, for the soft edge

    float alpha;
    float4 color = unpackColor(style.toneSwatches[tone / 4][tone % 4]);
    if (own) {
        // Its own colour, or its tone's, at its opacity; where hidden, as it asks.
        const float4 given = unpackColor(s.color);
        const float opacity = float((s.color >> 24) & 0xFF) / 255.0;
        if ((s.flags & kMarkToneColor) == 0) {
            color = given;
        }
        alpha = opacity * (!kHiddenPass                  ? 1.0
                           : hiddenMode == kHiddenDashed ? 0.5
                           : hiddenMode == kHiddenFaint  ? 1.0 / 3.0
                                                         : 1.0);
        // While another drawn item is focused (draw.focus), it steps back, but on the view.
        if (frame.markFocusDrawn != 0 && !onView && frame.markFocus != s.mark + 1) {
            alpha *= 0.3;
        }
    } else {
        alpha = kHiddenPass ? (role == kRoleLimit || role == kRoleMeasure ? 0.35 : 0.5) : 1.0;
        // While an item is focused, the others' marks step back.
        if (frame.markFocus != 0 && frame.markFocus != s.mark + 1) {
            alpha *= 0.3;
        }
    }

    const float t = float(k >> 1);
    const float side = (k & 1) != 0 ? 1.0 : -1.0;
    // Carried past each end by half its half width, to fill a corner, but not into a stroke it
    // runs on into smoothly.
    const bool runsOn = dotShape != 0 || (s.flags & (t == 0.0 ? kMarkSmoothA : kMarkSmoothB)) != 0;
    float2 q = mix(p0, p1, t) + direction * (t * 2.0 - 1.0) * (runsOn ? 0.0 : halfWidth * 0.5) +
               normal * side * halfWidth;
    // The composite samples outlines at pixel + wobble; marks move with the model's lines.
    const float2 pixel = float2(q.x + halfViewport.x, halfViewport.y - q.y);
    const float2 wobble = wobbleOffset(pixel, style);
    q -= float2(wobble.x, -wobble.y);
    const float4 clip = aboutA || dotShape != 0 ? clipA : mix(clipA, clipB, t);
    // Outside a short dimension, its arrows and the line run on past them are as deep as the line
    // would be there, so they show where the face it lies on does.
    float depth = clip.z / clip.w;
    if (outside && spanLength > 1e-4) {
        const float u = dot(q - screenA, span) / (spanLength * spanLength);
        depth = saturate(mix(clipA.z / clipA.w, clipB.z / clipB.w, u));
    }
    v.position = float4(q / halfViewport * clip.w, depth * clip.w, clip.w);
    v.across = side * halfWidth;
    v.along = screenAlong || aboutA || dotShape != 0
                  ? t * lineLength
                  : mix(alongA / pixelWorldAt(a, frame), alongB / pixelWorldAt(b, frame), t);
    v.color = float4(color.rgb, onView && !kOverPass ? 0.0 : alpha); // its colour comes over
    v.width = width;
    v.on0 = pattern.on0;
    v.on1 = pattern.on1;
    v.period = pattern.period;
    v.dotShape = dotShape;
    if (kSection && !onView) {
        const float3 at = aboutA ? a : mix(a, b, t);
        for (uint p = 0; p < kMaxSectionPlanes; ++p) {
            const float4 plane = frame.sectionPlanes[p];
            v.clip[p] = p < frame.sectionPlaneCount ? -(dot(plane.xyz, at) + plane.w) : 1.0;
        }
    }
    return v;
}

// How much of a pattern is on at `along` pixels, softened across a pixel: each stretch on from its
// start to its end, in points, over its period.
static inline float patternCover(float4 on0, float4 on1, float period, float along, float pt) {
    if (period <= 0.0) {
        return 1.0;
    }
    const float x = fract(along / (period * pt)) * period;
    const float soft = max(fwidth(along) / pt, 1e-3);
    const auto stretch = [&](float start, float end) {
        return end <= start ? 0.0
                            : smoothstep(start - soft, start + soft, x) *
                                  (1.0 - smoothstep(end - soft, end + soft, x));
    };
    return max(max(stretch(on0.x, on0.y), stretch(on0.z, on0.w)),
               max(stretch(on1.x, on1.y), stretch(on1.z, on1.w)));
}

// How much of a dot covers a pixel `x` along and `y` across from its middle: a disc, a square or a
// diamond `radius` pixels from its middle to its edge.
static inline float dotCover(uint shape, float x, float y, float radius) {
    const float distance = shape == kDotSquare    ? max(abs(x), abs(y)) - radius
                           : shape == kDotDiamond ? (abs(x) + abs(y) - radius) * 0.7071
                                                  : length(float2(x, y)) - radius;
    return 1.0 - smoothstep(-0.5, 0.5, distance);
}

// How much of a pixel a stroke or dot covers.
static inline float markCover(MarkFragmentIn in, constant StyleUniforms& style) {
    if (in.dotShape != 0) {
        const float reach = 0.5 * in.width + 1.0;
        return dotCover(in.dotShape - 1, in.along - reach, in.across, 0.5 * in.width);
    }
    const float distance = abs(in.across);
    return (1.0 - smoothstep(0.5 * in.width - 0.5, 0.5 * in.width + 0.5, distance)) *
           patternCover(in.on0, in.on1, in.period, in.along, style.pixelsPerPoint);
}

fragment MarkOutput markFragment(MarkFragmentIn in [[stage_in]],
                                 constant StyleUniforms& style [[buffer(kBufferStyle)]]) {
    const float alpha = in.color.a * markCover(in, style);
    return {float4(in.color.rgb, alpha), kMarkIdBase + in.mark, float4(0.0, 0.0, 0.0, alpha)};
}

// Over the composited frame, premultiplied, as labels are.
fragment float4 markOverFragment(MarkFragmentIn in [[stage_in]],
                                 constant StyleUniforms& style [[buffer(kBufferStyle)]]) {
    const float alpha = in.color.a * markCover(in, style);
    return float4(in.color.rgb * alpha, alpha);
}
