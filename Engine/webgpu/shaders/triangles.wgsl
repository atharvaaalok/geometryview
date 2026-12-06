// Triangle mode (ADR 0021): the ray test for the triangle under the pointer, and the marks that
// draw hovered and selected triangles. triangles.metal is the same.

override kSection: bool = false;

struct TriangleMark {
    a: vec4f,
    b: vec4f,
    c: vec4f,
    occurrence: u32,
    flags: u32,
    pad0: u32,
    pad1: u32,
}

struct TriangleQuery {
    origin: vec4f,
    direction: vec4f,
    face: u32,
    occurrence: u32,
    definition: u32,
    meshletCount: u32,
    serial: u32,
    pad0: u32,
    pad1: u32,
    pad2: u32,
}

struct TriangleAnswer {
    best: atomic<u32>,
    winner: atomic<u32>,
    serial: u32,
    found: u32,
    mark: TriangleMark,
}

const kTriangleMarkHovered = 1u;
const kNoTriangle = 0xFFFFFFFFu;

@group(1) @binding(0) var<uniform> query: TriangleQuery;
@group(1) @binding(1) var<storage, read_write> answer: TriangleAnswer;
@group(1) @binding(2) var<storage, read_write> scratch: array<vec2u>;
@group(1) @binding(3) var<storage, read_write> hover: TriangleMark;
@group(1) @binding(4) var<storage, read> triangleMarks: array<TriangleMark>;

// Where the line meets a triangle, as a distance along it; both sides count. `w` is 1 for a hit.
fn lineMeets(a: vec3f, b: vec3f, c: vec3f, origin: vec3f, direction: vec3f) -> vec2f {
    let e1 = b - a;
    let e2 = c - a;
    let p = cross(direction, e2);
    let det = dot(e1, p);
    if (abs(det) <= 1e-12 * length(e1) * length(e2)) {
        return vec2f(0.0, 0.0);
    }
    let inverse = 1.0 / det;
    let s = origin - a;
    let u = dot(s, p) * inverse;
    let q = cross(s, e1);
    let v = dot(direction, q) * inverse;
    let slack = 1e-5;
    if (u < -slack || v < -slack || u + v > 1.0 + slack) {
        return vec2f(0.0, 0.0);
    }
    return vec2f(dot(e2, q) * inverse, 1.0);
}

// A triangle's three vertices within its definition, clamped as the surface pass clamps them.
fn cornersOf(d: Definition, m: Meshlet, triangle: u32) -> vec3u {
    let last = max(m.vertexCount, 1u) - 1u;
    let packed = geometry[d.triangles + triangle];
    return vec3u(m.vertexOffset) +
           min(vec3u(packed & 0xFFu, (packed >> 8u) & 0xFFu, (packed >> 16u) & 0xFFu), vec3u(last));
}

@compute @workgroup_size(64)
fn triangleTest(@builtin(global_invocation_id) id: vec3u) {
    let m = id.x;
    if (m >= query.meshletCount) {
        return;
    }
    scratch[m] = vec2u(kNoTriangle, kNoTriangle);
    let d = definitions[query.definition];
    let meshlet = meshletAt(d, m);
    let origin = query.origin.xyz;
    let direction = query.direction.xyz;
    let center = vec3f(meshlet.center) * d.boundsScale + d.boundsMin;
    let radius = f32(meshlet.radius) * d.boundsStep;
    let offset = center - origin;
    let along = dot(offset, direction);
    if (dot(offset, offset) - along * along > radius * radius) {
        return;
    }
    var best = 3.0e38;
    var winner = kNoTriangle;
    for (var t = 0u; t < meshlet.triangleCount; t++) {
        let corners = cornersOf(d, meshlet, meshlet.triangleOffset + t);
        if (meshlet.faceBase + localFace(d, corners.x) != query.face ||
            max(max(corners.x, corners.y), corners.z) >= d.vertexCount) {
            continue;
        }
        let met = lineMeets(decodePosition(d, corners.x), decodePosition(d, corners.y),
                            decodePosition(d, corners.z), origin, direction);
        let distance = abs(met.x);
        if (met.y > 0.0 && distance < best) {
            best = distance;
            winner = meshlet.triangleOffset + t;
        }
    }
    if (winner != kNoTriangle) {
        scratch[m] = vec2u(bitcast<u32>(best), winner);
        atomicMin(&answer.best, bitcast<u32>(best));
    }
}

@compute @workgroup_size(64)
fn triangleChoose(@builtin(global_invocation_id) id: vec3u) {
    let m = id.x;
    if (m == 0u) {
        hover.flags = 0u;
    }
    if (m >= query.meshletCount) {
        return;
    }
    let mine = scratch[m];
    if (mine.y != kNoTriangle && mine.x == atomicLoad(&answer.best)) {
        atomicMin(&answer.winner, mine.y);
    }
}

@compute @workgroup_size(64)
fn triangleFinish(@builtin(global_invocation_id) id: vec3u) {
    let m = id.x;
    let winner = atomicLoad(&answer.winner);
    if (m >= query.meshletCount || winner == kNoTriangle) {
        return;
    }
    let d = definitions[query.definition];
    let meshlet = meshletAt(d, m);
    if (winner < meshlet.triangleOffset || winner >= meshlet.triangleOffset + meshlet.triangleCount) {
        return;
    }
    let corners = cornersOf(d, meshlet, winner);
    var mark: TriangleMark;
    mark.a = vec4f(decodePosition(d, corners.x), 0.0);
    mark.b = vec4f(decodePosition(d, corners.y), 0.0);
    mark.c = vec4f(decodePosition(d, corners.z), 0.0);
    mark.occurrence = query.occurrence;
    mark.flags = kTriangleMarkHovered;
    mark.pad0 = 0u;
    mark.pad1 = 0u;
    answer.mark = mark;
    answer.found = 1u;
    hover = mark;
}

// ---- The marks -----------------------------------------------------------------------------------

struct TriangleVertex {
    @builtin(position) position: vec4f,
    @location(0) @interpolate(linear) across: f32,
    @location(1) @interpolate(flat) color: vec4f,
    @location(2) @interpolate(flat) width: f32,
    @location(3) world: vec3f,
}

fn unpackTexel(rgba: u32) -> vec3f {
    return vec3f(f32(rgba & 0xFFu), f32((rgba >> 8u) & 0xFFu), f32((rgba >> 16u) & 0xFFu)) / 255.0;
}

fn liftTriangle(p: vec3f) -> vec3f {
    let offset = 1.5 * frame.edgeFloor * style.pixelsPerPoint * pixelWorldOf(p);
    var toward = -frame.forward;
    if (frame.perspective != 0u) {
        toward = normalize(frame.eye - p);
    }
    return p + toward * offset;
}

@vertex
fn triangleMarkVertex(@builtin(vertex_index) vertexId: u32,
                      @builtin(instance_index) instance: u32) -> TriangleVertex {
    let mark = triangleMarks[instance];
    var v: TriangleVertex;
    v.position = vec4f(0.0, 0.0, 2.0, 1.0);
    v.across = 0.0;
    v.color = vec4f(0.0);
    v.width = 0.0;
    v.world = vec3f(0.0);
    if (mark.flags == 0u) {
        return v;
    }
    let o = occurrences[mark.occurrence];
    let corners = array<vec3f, 3>(transformPoint(o, mark.a.xyz), transformPoint(o, mark.b.xyz),
                                  transformPoint(o, mark.c.xyz));
    let hovered = (mark.flags & kTriangleMarkHovered) != 0u;
    var tint = unpackTexel(style.selection.y);
    var fill = 0.5;
    if (hovered) {
        tint = style.hover;
        fill = max(style.hoverAmount, 0.3);
    }
    if (vertexId < 3u) {
        v.world = corners[vertexId];
        v.position = frame.viewProjection * vec4f(liftTriangle(v.world), 1.0);
        v.color = vec4f(tint, fill);
        return v;
    }
    let side = (vertexId - 3u) / 6u;
    let k = (vertexId - 3u) % 6u;
    let a = corners[side];
    let b = corners[(side + 1u) % 3u];
    let clipA = frame.viewProjection * vec4f(liftTriangle(a), 1.0);
    let clipB = frame.viewProjection * vec4f(liftTriangle(b), 1.0);
    if (clipA.w <= 1e-6 || clipB.w <= 1e-6) {
        return v;
    }
    let halfViewport = 0.5 * frame.viewport;
    let screenA = clipA.xy / clipA.w * halfViewport;
    let screenB = clipB.xy / clipB.w * halfViewport;
    let line = screenB - screenA;
    let lineLength = length(line);
    var direction = vec2f(1.0, 0.0);
    if (lineLength > 1e-4) {
        direction = line / lineLength;
    }
    let normal = vec2f(-direction.y, direction.x);
    let width = max(1.5, max(style.highlight, style.pixelsPerPoint));
    let halfWidth = 0.5 * width + 1.0;
    // A selected triangle's sides fade as it grows small on screen, so that many small ones read
    // as one tinted region, not a mesh of ink. The hovered one keeps them, to be found.
    var shown = 1.0;
    let clipC = frame.viewProjection * vec4f(liftTriangle(corners[(side + 2u) % 3u]), 1.0);
    if (!hovered && clipC.w > 1e-6) {
        let screenC = clipC.xy / clipC.w * halfViewport;
        let toC = screenC - screenA;
        let doubled = abs(line.x * toC.y - line.y * toC.x);
        let longest = max(lineLength, max(length(toC), length(screenC - screenB)));
        let altitude = doubled / max(longest, 1e-4);
        shown = smoothstep(2.0 * width, 6.0 * width, altitude);
        if (shown <= 0.0) {
            return v;
        }
    }
    let cornerOf = array<u32, 6>(0u, 1u, 2u, 2u, 1u, 3u);
    let c = cornerOf[k];
    let t = f32(c >> 1u);
    let sideSign = select(-1.0, 1.0, (c & 1u) != 0u);
    let q = mix(screenA, screenB, t) + direction * (t * 2.0 - 1.0) * halfWidth * 0.5 +
            normal * sideSign * halfWidth;
    let clip = mix(clipA, clipB, t);
    v.position = vec4f(q / halfViewport * clip.w, clip.z, clip.w);
    v.across = sideSign * halfWidth;
    v.width = width;
    v.color = vec4f(style.ink, style.inkAlpha * shown);
    v.world = mix(a, b, t);
    return v;
}

@fragment
fn triangleMarkFragment(in: TriangleVertex) -> @location(0) vec4f {
    // Metal's samples share one evaluation at the pixel's centre; a jittered sample moves back.
    let toCentre = -frame.sampleOffset;
    let across = in.across + dpdx(in.across) * toCentre.x + dpdy(in.across) * toCentre.y;
    if (kSection) {
        for (var p = 0u; p < frame.sectionPlaneCount; p++) {
            let plane = frame.sectionPlanes[p];
            if (dot(plane.xyz, in.world) + plane.w > 0.0) {
                discard;
            }
        }
    }
    // The fill has no width, and covers the whole triangle.
    let cover = 1.0 - smoothstep(0.5 * in.width - 0.5, 0.5 * in.width + 0.5, abs(across));
    return vec4f(in.color.rgb, in.color.a * select(cover, 1.0, in.width == 0.0));
}
