// Annotation marks: each stroke of a shape a screen-space quad in its tone's colour, drawn twice
// against the scene's depth, first where the model hides them and then where they are seen.
// Ported from annotate.metal; a strip of four vertices a stroke, one instance each.

struct MarkSegment {
    a: vec4f, // xyz in world units, then the length along its line to a
    b: vec4f,
    flags: u32,
    mark: u32,
    pad0: u32,
    pad1: u32,
}

@group(1) @binding(0) var<storage, read> marks: array<MarkSegment>;

// The pass for where marks are hidden; the other draws where they are seen.
override kHiddenPass: bool = false;
override kSection: bool = false;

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
const kStrokeLine = 0u;
const kStrokeCross = 1u;
const kStrokeAxis = 2u;
const kStrokeEndOn = 3u;
const kStrokeArrow = 4u;
const kRoleLimit = 1u;
const kRoleMeasure = 2u;

const kSolid = 0u;
const kDashed = 1u;
const kPhantom = 2u;
const kCentre = 3u;

const kRoleWidth = array<f32, 4>(1.0, 0.7, 0.6, 1.6);
const kSeenPattern = array<u32, 4>(0u, 2u, 0u, 0u);
const kHiddenPattern = array<u32, 4>(1u, 2u, 0u, 1u);

struct MarkVertex {
    @builtin(position) position: vec4f,
    @location(0) @interpolate(linear) across: f32,
    @location(1) @interpolate(linear) along: f32,
    @location(2) @interpolate(flat) color: vec4f,
    @location(3) @interpolate(flat) width: f32,
    @location(4) @interpolate(flat) pattern: u32,
    @location(5) @interpolate(flat) mark: u32,
    @location(6) world: vec3f,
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

fn liftMark(p: vec3f) -> vec3f {
    let offset = 1.5 * frame.edgeFloor * style.pixelsPerPoint * pixelWorldOf(p);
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

    var v: MarkVertex;
    v.position = vec4f(0.0, 0.0, 2.0, 1.0);
    v.across = 0.0;
    v.along = 0.0;
    v.color = vec4f(0.0);
    v.width = 0.0;
    v.pattern = kSolid;
    v.mark = s.mark;
    v.world = vec3f(0.0);
    // Its item's disclosure: left out, and so never chosen, while it doesn't show.
    let hide = select(kMarkHideAside, kMarkHideIdle, frame.markFocus == 0u);
    if ((s.flags & hide) != 0u && frame.markFocus != s.mark + 1u) {
        return v;
    }

    var a = s.a.xyz;
    var b = s.b.xyz;
    var alongA = s.a.w;
    let aboutA = stroke == kStrokeCross || stroke == kStrokeEndOn || stroke == kStrokeArrow;
    if (frame.perspective != 0u) {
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
    let clipA = frame.viewProjection * vec4f(liftMark(a), 1.0);
    let clipB = frame.viewProjection * vec4f(liftMark(b), 1.0);
    if (clipA.w <= 1e-6 || (!aboutA && clipB.w <= 1e-6)) {
        return v;
    }
    let halfViewport = 0.5 * frame.viewport;
    let screenA = clipA.xy / clipA.w * halfViewport;
    let screenB = select(screenA, clipB.xy / clipB.w * halfViewport, clipB.w > 1e-6);
    let pt = style.pixelsPerPoint;

    let base = max(style.highlight, pt);
    var width = base * kRoleWidth[role] * select(1.0, 0.8, kHiddenPass);
    var p0 = screenA;
    var p1 = screenB;
    var screenAlong = false;
    let span = screenB - screenA;
    let spanLength = length(span);
    let endOn = 2.0 * pt;
    var pattern = kSolid;
    if (stroke == kStrokeLine) {
        pattern = select(kSeenPattern[role], kHiddenPattern[role], kHiddenPass);
    } else if (stroke == kStrokeAxis) {
        if (spanLength < endOn) {
            return v;
        }
        let d = span / spanLength;
        p0 = screenA - d * 6.0 * pt;
        p1 = screenB + d * 6.0 * pt;
        pattern = kCentre;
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
        }
        p0 = screenA - d * reach;
        p1 = screenA + d * reach;
        width = min(width, base);
    } else if (stroke == kStrokeArrow) {
        let back = select(vec2f(1.0, 0.0), span / spanLength, spanLength > 1e-4);
        let turn = select(0.3142, -0.3142, second);
        let d = vec2f(back.x * cos(turn) - back.y * sin(turn), back.x * sin(turn) + back.y * cos(turn));
        p0 = screenA;
        p1 = screenA + d * 9.0 * pt;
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
    if (kHiddenPass) {
        alpha = select(0.5, 0.35, role == kRoleLimit || role == kRoleMeasure);
    }
    if (frame.markFocus != 0u && frame.markFocus != s.mark + 1u) {
        alpha *= 0.3;
    }
    let color = unpackColor(style.toneSwatches[tone / 4u][tone % 4u]);

    let t = f32(k >> 1u);
    let side = select(-1.0, 1.0, (k & 1u) != 0u);
    let runsOn = (s.flags & select(kMarkSmoothA, kMarkSmoothB, t != 0.0)) != 0u;
    let carry = select(halfWidth * 0.5, 0.0, runsOn);
    var q = mix(p0, p1, t) + direction * (t * 2.0 - 1.0) * carry + normal * side * halfWidth;
    let pixel = vec2f(q.x + halfViewport.x, halfViewport.y - q.y);
    let wobble = wobbleOffset(pixel);
    q -= vec2f(wobble.x, -wobble.y);
    var clip = clipA;
    if (!aboutA) {
        clip = mix(clipA, clipB, t);
    }
    v.position = vec4f(q / halfViewport * clip.w, clip.z, clip.w);
    v.across = side * halfWidth;
    if (screenAlong || aboutA) {
        v.along = t * lineLength;
    } else {
        v.along = mix(alongA / pixelWorldOf(a), alongB / pixelWorldOf(b), t);
    }
    v.color = vec4f(color.rgb, alpha);
    v.width = width;
    v.pattern = pattern;
    v.world = select(mix(a, b, t), a, aboutA);
    return v;
}

// One stretch of a pattern, start to end in points within its period, softened across a pixel.
fn stretch(x: f32, start: f32, end: f32, soft: f32) -> f32 {
    if (end <= start) {
        return 0.0;
    }
    return smoothstep(start - soft, start + soft, x) * (1.0 - smoothstep(end - soft, end + soft, x));
}

fn patternCover(pattern: u32, along: f32, soft: f32) -> f32 {
    let pt = style.pixelsPerPoint;
    if (pattern == kPhantom) {
        let x = fract(along / (24.0 * pt)) * 24.0;
        return max(max(stretch(x, 0.0, 14.0, soft), stretch(x, 16.0, 18.0, soft)),
                   stretch(x, 20.0, 22.0, soft));
    }
    if (pattern == kCentre) {
        let x = fract(along / (20.0 * pt)) * 20.0;
        return max(stretch(x, 0.0, 13.0, soft), stretch(x, 15.0, 17.0, soft));
    }
    if (pattern == kDashed) {
        let x = fract(along / (8.0 * pt)) * 8.0;
        return stretch(x, 0.0, 5.0, soft);
    }
    return 1.0;
}

@fragment
fn markFragment(in: MarkVertex) -> MarkOutput {
    // Metal's samples share one evaluation at the pixel's centre, so a jittered sample moves its
    // position across and along the stroke back there.
    let toCentre = -frame.sampleOffset;
    let across = in.across + dpdx(in.across) * toCentre.x + dpdy(in.across) * toCentre.y;
    let along = in.along + dpdx(in.along) * toCentre.x + dpdy(in.along) * toCentre.y;
    let soft = max(fwidth(along) / style.pixelsPerPoint, 1e-3);
    if (kSection) {
        for (var p = 0u; p < frame.sectionPlaneCount; p++) {
            let plane = frame.sectionPlanes[p];
            if (dot(plane.xyz, in.world) + plane.w > 0.0) {
                discard;
            }
        }
    }
    let cover = 1.0 - smoothstep(0.5 * in.width - 0.5, 0.5 * in.width + 0.5, abs(across));
    let alpha = in.color.a * cover * patternCover(in.pattern, along, soft);
    var out: MarkOutput;
    out.color = vec4f(in.color.rgb, alpha);
    out.id = kMarkIdBase + in.mark;
    out.ink = vec4f(0.0, 0.0, 0.0, alpha);
    return out;
}
