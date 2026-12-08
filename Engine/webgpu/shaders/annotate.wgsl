// Annotation marks: each stroke of a shape a screen-space quad in its tone's colour, drawn twice
// against the scene's depth, first where the model hides them and then where they are seen. An
// extension's drawing gives its own look; one on the view writes its pick id alone there, and its
// colour comes in a pass over the composited frame. Ported from annotate.metal; a strip of four
// vertices a stroke, one instance each.

struct MarkSegment {
    a: vec4f, // xyz in world units, then the length along its line to a
    b: vec4f, // w: an own mark's width in points
    flags: u32,
    mark: u32,
    color: u32,
    look: u32,
}

@group(1) @binding(0) var<storage, read> marks: array<MarkSegment>;

// The pass for where marks are hidden; the other draws where they are seen.
override kHiddenPass: bool = false;
override kSection: bool = false;
// The pass over the composited frame, for marks on the view alone.
override kOverPass: bool = false;

const kMarkIdBase = 0xFF000000u;
const kMarkToneMask = 0x7u;
const kMarkRoleShift = 3u;
const kMarkRoleMask = 0x18u;
const kMarkStrokeShift = 5u;
const kMarkStrokeMask = 0xE0u;
const kMarkSecond = 0x100u;
const kMarkSmoothA = 0x200u;
const kMarkSmoothB = 0x400u;
const kMarkHideIdle = 0x800u;
const kMarkHideAside = 0x1000u;
const kMarkOwn = 0x2000u;
const kMarkToneColor = 0x4000u;
const kMarkView = 0x8000u;
const kMarkDimension = 0x800u;
const kMarkStandShift = 16u;
const kMarkStandMask = 0x30000u;
const kMarkOffsetShift = 18u;
const kStandNone = 0u;
const kStandLine = 1u;
const kStandFromA = 2u;
const kStrokeLine = 0u;
const kStrokeCross = 1u;
const kStrokeAxis = 2u;
const kStrokeEndOn = 3u;
const kStrokeArrow = 4u;
const kStrokeDot = 5u;
const kStrokeNone = 7u;
const kRoleLimit = 1u;
const kRoleMeasure = 2u;
const kMarkPatternMask = 0xFFFFu;
const kMarkHiddenShift = 16u;
const kMarkHiddenMask = 0x30000u;
const kMarkDotShift = 18u;
const kMarkDotMask = 0xC0000u;
const kMarkBiasShift = 20u;
const kMarkBiasMask = 0xFFF00000u;
const kHiddenDashed = 0u;
const kHiddenHide = 1u;
const kHiddenFaint = 2u;
const kDotSquare = 1u;
const kDotDiamond = 2u;

const kSolid = 0u;
const kDashed = 1u;
const kPhantom = 2u;
const kCentre = 3u;

const kArrowPoints = 9u;
const kArrowsInsidePoints = 22u;
const kDimensionStubPoints = 6u;

const kRoleWidth = array<f32, 4>(1.0, 0.7, 0.6, 1.6);
const kSeenPattern = array<u32, 4>(0u, 2u, 0u, 0u);
const kHiddenPattern = array<u32, 4>(1u, 2u, 0u, 1u);

// A pattern as the fragments read it: up to four stretches on, start and end in points, over a
// period in points; a period of 0 is solid.
struct Pattern {
    on0: vec4f,
    on1: vec4f,
    period: f32,
}

fn builtInPattern(pattern: u32) -> Pattern {
    if (pattern == kDashed) {
        return Pattern(vec4f(0.0, 5.0, 0.0, 0.0), vec4f(0.0), 8.0);
    } else if (pattern == kPhantom) {
        return Pattern(vec4f(0.0, 14.0, 16.0, 18.0), vec4f(20.0, 22.0, 0.0, 0.0), 24.0);
    } else if (pattern == kCentre) {
        return Pattern(vec4f(0.0, 13.0, 15.0, 17.0), vec4f(0.0), 20.0);
    }
    return Pattern(vec4f(0.0), vec4f(0.0), 0.0);
}

// A MarkPattern kept among the segments: its stretches in a and b, its period in mark's place.
fn givenPattern(index: u32) -> Pattern {
    let record = marks[index];
    return Pattern(record.a, record.b, bitcast<f32>(record.mark));
}

struct MarkVertex {
    @builtin(position) position: vec4f,
    @location(0) @interpolate(linear) across: f32,
    @location(1) @interpolate(linear) along: f32,
    @location(2) @interpolate(flat) color: vec4f,
    @location(3) @interpolate(flat) width: f32,
    @location(4) @interpolate(flat) on0: vec4f,
    @location(5) @interpolate(flat) mark: u32,
    @location(6) world: vec3f,
    @location(7) @interpolate(flat) on1: vec4f,
    @location(8) @interpolate(flat) period: f32,
    @location(9) @interpolate(flat) dotShape: u32, // 0 for a stroke; a dot's shape plus one
    @location(10) @interpolate(flat) cut: u32, // 1 where a section cuts it
}

struct MarkOutput {
    @location(0) color: vec4f,
    @location(1) id: u32,
    @location(3) ink: vec4f,
}

fn unpackColor(rgba: u32) -> vec4f {
    return vec4f(f32(rgba & 0xFFu), f32((rgba >> 8u) & 0xFFu), f32((rgba >> 16u) & 0xFFu), 255.0) /
           255.0;
}

fn liftMark(p: vec3f, bias: f32) -> vec3f {
    let offset = (1.5 * frame.edgeFloor + bias) * style.pixelsPerPoint * pixelWorldOf(p);
    var toward = -frame.forward;
    if (frame.perspective != 0u) {
        toward = normalize(frame.eye - p);
    }
    return p + toward * offset;
}

@vertex
fn markVertex(@builtin(vertex_index) vertexId: u32,
              @builtin(instance_index) instance: u32) -> MarkVertex {
    let s = marks[instance];
    let k = vertexId; // a strip of four: start's two sides, then end's
    let stroke = (s.flags & kMarkStrokeMask) >> kMarkStrokeShift;
    let role = (s.flags & kMarkRoleMask) >> kMarkRoleShift;
    let tone = min(s.flags & kMarkToneMask, 5u);
    let second = (s.flags & kMarkSecond) != 0u;
    let own = (s.flags & kMarkOwn) != 0u;
    let onView = own && (s.flags & kMarkView) != 0u;
    let hiddenMode = select(kHiddenDashed, (s.look & kMarkHiddenMask) >> kMarkHiddenShift, own);

    var v: MarkVertex;
    v.position = vec4f(0.0, 0.0, 2.0, 1.0);
    v.across = 0.0;
    v.along = 0.0;
    v.color = vec4f(0.0);
    v.width = 0.0;
    v.on0 = vec4f(0.0);
    v.on1 = vec4f(0.0);
    v.period = 0.0;
    v.dotShape = 0u;
    v.cut = 0u;
    v.mark = s.mark;
    v.world = vec3f(0.0);
    if (stroke == kStrokeNone || (kOverPass && !onView)) {
        return v; // a pattern, not a stroke; or not the pass's
    }
    // Its item's disclosure: left out, and so never chosen, while it doesn't show. An extension's
    // drawing has none of the kit's focus.
    let hide = select(kMarkHideAside, kMarkHideIdle, frame.markFocus == 0u);
    if (!own && (s.flags & hide) != 0u && frame.markFocus != s.mark + 1u) {
        return v;
    }
    // Where hidden, an own mark shows as it asks; one on the view is never hidden.
    if (kHiddenPass && (onView || hiddenMode == kHiddenHide)) {
        return v;
    }

    let pt = style.pixelsPerPoint;
    let halfViewport = 0.5 * frame.viewport;
    var a = s.a.xyz;
    var b = s.b.xyz;
    var alongA = s.a.w;
    let aboutA = stroke == kStrokeCross || stroke == kStrokeEndOn || stroke == kStrokeArrow;
    if (frame.perspective != 0u && !onView) {
        let near = frame.depthNear * 1.001;
        let wa = dot(a - frame.eye, frame.forward);
        let wb = dot(b - frame.eye, frame.forward);
        if (wa < near && (aboutA || wb < near)) {
            return v;
        } else if (!aboutA && wa < near) {
            let cut = mix(a, b, (near - wa) / (wb - wa));
            alongA += distance(a, cut);
            a = cut;
        } else if (!aboutA && wb < near) {
            b = mix(a, b, (near - wa) / (wb - wa));
        }
    }
    let alongB = alongA + distance(a, b);
    var bias = 0.0;
    if (own) {
        bias = f32((s.look & kMarkBiasMask) >> kMarkBiasShift) * 0.25;
    }
    var clipA: vec4f;
    var clipB: vec4f;
    if (onView) {
        // Points from the view's top left, nearest of all in the reversed depth.
        clipA = vec4f((a.x * pt - halfViewport.x) / halfViewport.x,
                      (halfViewport.y - a.y * pt) / halfViewport.y, 1.0, 1.0);
        clipB = vec4f((b.x * pt - halfViewport.x) / halfViewport.x,
                      (halfViewport.y - b.y * pt) / halfViewport.y, 1.0, 1.0);
    } else {
        clipA = frame.viewProjection * vec4f(liftMark(a, bias), 1.0);
        clipB = frame.viewProjection * vec4f(liftMark(b, bias), 1.0);
    }
    if (clipA.w <= 1e-6 || (!aboutA && clipB.w <= 1e-6)) {
        return v;
    }
    var screenA = clipA.xy / clipA.w * halfViewport;
    var screenB = select(screenA, clipB.xy / clipB.w * halfViewport, clipB.w > 1e-6);
    // A dimension's stroke stands off its points on screen: square to the line from a to b, toward
    // the side facing up the screen, as its value is set, by its offset in points. An extension
    // line runs out from its point, from a gap off it to as far past the line.
    var stand = kStandNone;
    if (own && !onView) {
        stand = (s.flags & kMarkStandMask) >> kMarkStandShift;
    }
    var extension = false;
    if (stand != kStandNone) {
        let span0 = screenB - screenA;
        let length0 = length(span0);
        var n = vec2f(0.0, 1.0);
        if (length0 > 1e-4) {
            n = vec2f(-span0.y, span0.x) / length0;
        }
        // Toward a dimension's side, where it gives one: which way it lies on screen at its
        // middle, pixels a unit, while it lies more than about a degree off the line and off the
        // line of sight; else up.
        var side = vec2f(0.0);
        var seen = 0.0;
        if ((s.look & kMarkPatternMask) != 0u && length0 > 1e-4) {
            let given = marks[(s.look & kMarkPatternMask) - 1u];
            let zGiven = unpack2x16snorm(given.look);
            if (zGiven.y > 0.5) {
                let d = frame.viewProjection * vec4f(unpack2x16snorm(given.color), zGiven.x, 0.0);
                let m = frame.viewProjection * vec4f(0.5 * (s.a.xyz + s.b.xyz), 1.0);
                side = (d.xy * m.w - m.xy * d.w) / (m.w * m.w) * halfViewport;
                seen = 0.02 * length0 / max(distance(s.a.xyz, s.b.xyz), 1e-12);
            }
        }
        let reach = length(side);
        let sided = reach > seen && seen > 0.0 && abs(dot(side, span0)) < 0.9998 * reach * length0;
        if (select(dot(n, vec2f(-0.2, 0.98)) < 0.0, dot(n, side) < 0.0, sided)) {
            n = -n;
        }
        let offset = f32(bitcast<i32>(s.flags) >> kMarkOffsetShift) * 0.25 * pt;
        if (stand == kStandLine) {
            screenA += n * offset;
            screenB += n * offset;
        } else {
            let fromA = stand == kStandFromA;
            let at = select(screenB, screenA, fromA);
            let sign = select(1.0, -1.0, offset < 0.0);
            let gap = 2.0 * pt;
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

    let base = max(style.highlight, pt);
    var width = base * kRoleWidth[role] * select(1.0, 0.8, kHiddenPass);
    if (own && s.b.w > 0.0) {
        width = s.b.w * pt;
    }
    var p0 = screenA;
    var p1 = screenB;
    var screenAlong = false;
    let span = screenB - screenA;
    let spanLength = length(span);
    let endOn = 2.0 * pt;
    // A drawing's dimension too short on screen for its arrows inside: they go outside it,
    // pointing in, and its line runs on past them.
    let outside = own && (s.flags & kMarkDimension) != 0u &&
                  spanLength < f32(kArrowsInsidePoints) * pt;
    var pattern = builtInPattern(kSolid);
    var dotShape = 0u;
    if (stroke == kStrokeLine) {
        if (!own) {
            pattern = builtInPattern(select(kSeenPattern[role], kHiddenPattern[role], kHiddenPass));
        } else if (kHiddenPass && hiddenMode == kHiddenDashed) {
            pattern = builtInPattern(kDashed);
        } else if ((s.look & kMarkPatternMask) != 0u) {
            pattern = givenPattern((s.look & kMarkPatternMask) - 1u);
        }
        screenAlong = onView || extension || outside;
        if (outside) {
            let d = select(vec2f(1.0, 0.0), span / spanLength, spanLength > 1e-4);
            let past = f32(kArrowPoints + kDimensionStubPoints) * pt;
            p0 = screenA - d * past;
            p1 = screenB + d * past;
        }
    } else if (stroke == kStrokeDot) {
        let reach = 0.5 * width + 1.0;
        p0 = screenA - vec2f(reach, 0.0);
        p1 = screenA + vec2f(reach, 0.0);
        dotShape = 1u + ((s.look & kMarkDotMask) >> kMarkDotShift);
    } else if (stroke == kStrokeAxis) {
        if (spanLength < endOn) {
            return v;
        }
        let d = span / spanLength;
        p0 = screenA - d * 6.0 * pt;
        p1 = screenB + d * 6.0 * pt;
        pattern = builtInPattern(kCentre);
        screenAlong = true;
    } else if (stroke == kStrokeEndOn || stroke == kStrokeCross) {
        if (stroke == kStrokeEndOn && spanLength >= endOn) {
            return v;
        }
        var d = select(vec2f(1.0, 0.0), vec2f(0.0, 1.0), second);
        var reach = 8.0 * pt;
        if (stroke == kStrokeCross) {
            d = select(vec2f(0.7071, 0.7071), vec2f(0.7071, -0.7071), second);
            reach = 5.0 * pt;
            if (own && s.b.w > 0.0) {
                reach = 0.5 * width; // a cross an extension draws is `width` across
            }
        }
        p0 = screenA - d * reach;
        p1 = screenA + d * reach;
        width = min(width, base);
    } else if (stroke == kStrokeArrow) {
        let toward = select(vec2f(1.0, 0.0), span / spanLength, spanLength > 1e-4);
        let back = select(toward, -toward, outside);
        let turn = select(0.3142, -0.3142, second);
        let d = vec2f(back.x * cos(turn) - back.y * sin(turn), back.x * sin(turn) + back.y * cos(turn));
        p0 = screenA;
        p1 = screenA + d * f32(kArrowPoints) * pt;
        width = min(width, base);
    } else {
        return v;
    }

    let line = p1 - p0;
    let lineLength = length(line);
    let direction = select(vec2f(1.0, 0.0), line / lineLength, lineLength > 1e-4);
    let normal = vec2f(-direction.y, direction.x);
    let halfWidth = 0.5 * width + 1.0;

    var alpha = 1.0;
    var color = unpackColor(style.toneSwatches[tone / 4u][tone % 4u]);
    if (own) {
        // Its own colour, or its tone's, at its opacity; where hidden, as it asks.
        if ((s.flags & kMarkToneColor) == 0u) {
            color = unpackColor(s.color);
        }
        alpha = f32((s.color >> 24u) & 0xFFu) / 255.0;
        if (kHiddenPass) {
            if (hiddenMode == kHiddenDashed) {
                alpha *= 0.5;
            } else if (hiddenMode == kHiddenFaint) {
                alpha *= 1.0 / 3.0;
            }
        }
        // While another drawn item is focused (draw.focus), it steps back, but on the view.
        if (frame.markFocusDrawn != 0u && !onView && frame.markFocus != s.mark + 1u) {
            alpha *= 0.3;
        }
    } else {
        if (kHiddenPass) {
            alpha = select(0.5, 0.35, role == kRoleLimit || role == kRoleMeasure);
        }
        // While an item is focused, the others' marks step back.
        if (frame.markFocus != 0u && frame.markFocus != s.mark + 1u) {
            alpha *= 0.3;
        }
    }

    let t = f32(k >> 1u);
    let side = select(-1.0, 1.0, (k & 1u) != 0u);
    let runsOn = dotShape != 0u || (s.flags & select(kMarkSmoothA, kMarkSmoothB, t != 0.0)) != 0u;
    let carry = select(halfWidth * 0.5, 0.0, runsOn);
    var q = mix(p0, p1, t) + direction * (t * 2.0 - 1.0) * carry + normal * side * halfWidth;
    let pixel = vec2f(q.x + halfViewport.x, halfViewport.y - q.y);
    let wobble = wobbleOffset(pixel);
    q -= vec2f(wobble.x, -wobble.y);
    var clip = clipA;
    if (!aboutA && dotShape == 0u) {
        clip = mix(clipA, clipB, t);
    }
    // Outside a short dimension, its arrows and the line run on past them are as deep as the line
    // would be there, so they show where the face it lies on does.
    var depth = clip.z / clip.w;
    if (outside && spanLength > 1e-4) {
        let u = dot(q - screenA, span) / (spanLength * spanLength);
        depth = saturate(mix(clipA.z / clipA.w, clipB.z / clipB.w, u));
    }
    v.position = vec4f(q / halfViewport * clip.w, depth * clip.w, clip.w);
    v.across = side * halfWidth;
    if (screenAlong || aboutA || dotShape != 0u) {
        v.along = t * lineLength;
    } else {
        v.along = mix(alongA / pixelWorldOf(a), alongB / pixelWorldOf(b), t);
    }
    v.color = vec4f(color.rgb, select(alpha, 0.0, onView && !kOverPass)); // its colour comes over
    v.width = width;
    v.on0 = pattern.on0;
    v.on1 = pattern.on1;
    v.period = pattern.period;
    v.dotShape = dotShape;
    v.cut = select(1u, 0u, onView);
    v.world = select(mix(a, b, t), a, aboutA || dotShape != 0u);
    return v;
}

// One stretch of a pattern, start to end in points within its period, softened across a pixel.
fn stretch(x: f32, start: f32, end: f32, soft: f32) -> f32 {
    if (end <= start) {
        return 0.0;
    }
    return smoothstep(start - soft, start + soft, x) * (1.0 - smoothstep(end - soft, end + soft, x));
}

fn patternCover(on0: vec4f, on1: vec4f, period: f32, along: f32, soft: f32) -> f32 {
    if (period <= 0.0) {
        return 1.0;
    }
    let x = fract(along / (period * style.pixelsPerPoint)) * period;
    return max(max(stretch(x, on0.x, on0.y, soft), stretch(x, on0.z, on0.w, soft)),
               max(stretch(x, on1.x, on1.y, soft), stretch(x, on1.z, on1.w, soft)));
}

// How much of a dot covers a pixel x along and y across from its middle.
fn dotCover(shape: u32, x: f32, y: f32, radius: f32) -> f32 {
    var distance = length(vec2f(x, y)) - radius;
    if (shape == kDotSquare) {
        distance = max(abs(x), abs(y)) - radius;
    } else if (shape == kDotDiamond) {
        distance = (abs(x) + abs(y) - radius) * 0.7071;
    }
    return 1.0 - smoothstep(-0.5, 0.5, distance);
}

// How much of a pixel a stroke or dot covers, `across` and `along` it.
fn markCover(in: MarkVertex, across: f32, along: f32, soft: f32) -> f32 {
    if (in.dotShape != 0u) {
        let reach = 0.5 * in.width + 1.0;
        return dotCover(in.dotShape - 1u, along - reach, across, 0.5 * in.width);
    }
    return (1.0 - smoothstep(0.5 * in.width - 0.5, 0.5 * in.width + 0.5, abs(across))) *
           patternCover(in.on0, in.on1, in.period, along, soft);
}

// Over the composited frame, one sample at the pixel's centre, premultiplied as labels are.
@fragment
fn markOverFragment(in: MarkVertex) -> @location(0) vec4f {
    let soft = max(fwidth(in.along) / style.pixelsPerPoint, 1e-3);
    let alpha = in.color.a * markCover(in, in.across, in.along, soft);
    return vec4f(in.color.rgb * alpha, alpha);
}

@fragment
fn markFragment(in: MarkVertex) -> MarkOutput {
    // Metal's samples share one evaluation at the pixel's centre, so a jittered sample moves its
    // position across and along the stroke back there.
    let toCentre = -frame.sampleOffset;
    let across = in.across + dpdx(in.across) * toCentre.x + dpdy(in.across) * toCentre.y;
    let along = in.along + dpdx(in.along) * toCentre.x + dpdy(in.along) * toCentre.y;
    let soft = max(fwidth(along) / style.pixelsPerPoint, 1e-3);
    if (kSection && in.cut != 0u) {
        for (var p = 0u; p < frame.sectionPlaneCount; p++) {
            let plane = frame.sectionPlanes[p];
            if (dot(plane.xyz, in.world) + plane.w > 0.0) {
                discard;
            }
        }
    }
    let alpha = in.color.a * markCover(in, across, along, soft);
    var out: MarkOutput;
    out.color = vec4f(in.color.rgb, alpha);
    out.id = kMarkIdBase + in.mark;
    out.ink = vec4f(0.0, 0.0, 0.0, alpha);
    return out;
}
