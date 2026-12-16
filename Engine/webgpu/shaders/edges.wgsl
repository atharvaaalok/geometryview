// Feature edges as screen-space quads: six vertices per segment of each visible edge chunk. One that
// comes to a section's cut is listed twice, so that its segments can bend where they near it. Each
// segment reads the state of the faces on its sides to decide what it is: a crease on something
// solid, a highlight around a hovered or selected face, or a dashed line of a ghost. Coverage goes
// to the ink target, keeping the larger value, so overlapping quads at a joint never ink twice.
// Ported from edges.metal, whose mesh stage does per segment what this vertex stage does per
// corner.

@group(1) @binding(0) var<storage, read> edgeSlots: array<vec2u>; // occurrence, chunk (cull.wgsl)

// The ghost-lines pass draws ghosts' dashed edges, after ghosts' skins. The other pass draws
// creases and highlights, before them.
override kGhostLinePass: bool = false;
override kSection: bool = false;

const kInked = 1u;       // a crease, or a ghost's line
const kHighlighted = 2u; // around a hovered or selected face
const kTangent = 4u;     // where two of a part's surfaces meet smoothly, drawn lightly
const kEdgeVertices = 192u; // a quad's six for each of a chunk's segments
const kCorners = array<u32, 6>(0u, 1u, 2u, 2u, 1u, 3u);

struct EdgeVertex {
    @builtin(position) position: vec4f,
    @location(0) @interpolate(linear) across: f32, // pixels from the line's middle, signed
    @location(1) @interpolate(linear) along: f32,  // pixels along the edge's chain, for dashes
    @location(2) @interpolate(flat) kind: u32,
    @location(3) world: vec3f,
}

// Toward the eye by the floor, or by the definition's chord error (`chordLift`, world units) where
// that is more and the segment has a face on one side only. A segment between two faces lies on
// both faces' triangles exactly, and needs only the floor: a line has width, which a concave
// crease's faces would cut into. Where only one face meets it, the facets beside it on a curved
// face can sit a hair in front, and the line would show in dashes. No more than that, or the edges
// of what is just behind show through: the far side of a part thinner than the lift, such as a fan
// blade at its edges.
fn lift(p: vec3f, chordLift: f32) -> vec3f {
    let offset = liftOf(p, chordLift);
    var toward = -frame.forward;
    if (frame.perspective != 0u) {
        toward = normalize(frame.eye - p);
    }
    return p + toward * offset;
}

// Whether a line from `a` to `b` lies on a plane the view enters through, to within a small part of
// its `lift`.
fn liesOnCut(a: vec3f, b: vec3f, lift: f32) -> bool {
    for (var k = 0u; k < frame.sectionPlaneCount; k++) {
        let plane = frame.sectionPlanes[k];
        let off = max(abs(dot(plane.xyz, a) + plane.w), abs(dot(plane.xyz, b) + plane.w));
        if (off < lift / 16.0 && sectionEnters(plane)) {
            return true;
        }
    }
    return false;
}

// How near the cut a point of a line may be drawn, from where its middle is on the screen, since a
// tilted cut falls away across its width, and its stored depth, both in this sample's view.
fn shortOf(screen: vec2f, unlifted: f32) -> f32 {
    return 0.5 * max(cutDepthAt(pixelAt(screen)) - unlifted, 0.0);
}

// The pixel of a place on the screen measured from its middle, upward.
fn pixelAt(screen: vec2f) -> vec2f {
    return vec2f(screen.x + 0.5 * frame.viewport.x, 0.5 * frame.viewport.y - screen.y);
}

@vertex
fn edgeVertex(@builtin(vertex_index) vertexId: u32) -> EdgeVertex {
    let listed = edgeSlots[vertexId / kEdgeVertices];
    let nearCut = (listed.y & kChunkNearCut) != 0u;
    let quad = select(0u, 1u, (listed.y & kChunkBent) != 0u); // the second starts at the bend
    let slot = vec2u(listed.x, listed.y & kChunkIndex);
    let index = (vertexId % kEdgeVertices) / 6u;
    let k = kCorners[vertexId % 6u];

    var v: EdgeVertex;
    v.position = vec4f(0.0, 0.0, 2.0, 1.0);
    v.across = 0.0;
    v.along = 0.0;
    v.kind = 0u;
    v.world = vec3f(0.0);

    let o = occurrences[slot.x];
    let d = definitions[o.definition];
    let cw = d.edgeChunks + slot.y * 4u;
    let firstSegment = geometry[cw + 2u];
    let segments = min(geometry[cw + 3u], kEdgeChunkSegments);
    if (index >= segments) {
        return v;
    }
    // A cache file is untrusted, so what it says is clamped rather than read out of bounds.
    let sw = d.edgeSegments + (firstSegment + index) * 5u;
    let segmentA = geometry[sw];
    let segmentB = geometry[sw + 1u];
    let rawFaceA = geometry[sw + 2u];
    let rawFaceB = geometry[sw + 3u];
    let along = bitcast<f32>(geometry[sw + 4u]);
    let lastFace = max(d.faceCount, 1u) - 1u;
    let lastVertex = max(d.vertexCount, 1u) - 1u;
    let edgeClass = rawFaceB >> kEdgeClassShift;
    let faceA = min(rawFaceA, lastFace);
    let rawB = rawFaceB & kEdgeNoFace;
    let faceB = select(min(rawB, lastFace), faceA, rawB == kEdgeNoFace);

    let state = states[slot.x];
    let flagsA = faceFlags(state, faceA);
    let flagsB = faceFlags(state, faceB);
    let shownA = (flagsA & kStateHidden) == 0u;
    let shownB = (flagsB & kStateHidden) == 0u;
    // A part faded by an opacity of its own has a ghost's lines, as it is drawn with the ghosts.
    let faded = (state.flags & kStateFaded) != 0u;
    let solidA = shownA && !faded && (flagsA & kStateGhost) == 0u;
    let solidB = shownB && !faded && (flagsB & kStateGhost) == 0u;
    let solid = solidA || solidB;
    // The rim of a hidden or ghosted face, the border of what it opened, is drawn even where the
    // faces meet smoothly; elsewhere a smooth edge is drawn only as a highlight.
    let rim = solidA != solidB;
    // A smooth edge between two of a part's own surfaces, as a STEP file's faces are, is a tangent
    // edge, drawn thinner and lighter than a crease, as CAD drawings draw it. A mesh's smooth
    // edges are only where its triangles were grouped, and stay undrawn.
    let tangent = edgeClass == kEdgeSmooth && !rim &&
                  (d.flags & kDefinitionTangentEdges) != 0u && style.tangent > 0.0;
    let idA = o.idBase + faceA + 1u;
    let idB = o.idBase + faceB + 1u;
    let hovered = (shownA && idA >= frame.hoverFirst && idA < frame.hoverEnd) ||
                  (shownB && idB >= frame.hoverFirst && idB < frame.hoverEnd);
    let selected = (shownA && (flagsA & kStateSelected) != 0u) ||
                   (shownB && (flagsB & kStateSelected) != 0u);

    var kind = 0u;
    if (kGhostLinePass) {
        kind = select(0u, kInked, !solid && (shownA || shownB) &&
                                  (edgeClass != kEdgeSmooth || shownA != shownB));
    } else {
        kind = select(0u, kInked, solid && (edgeClass != kEdgeSmooth || rim) && style.crease > 0.0) |
               select(0u, kTangent, solid && tangent) |
               select(0u, kHighlighted, hovered || selected);
    }

    var a = transformPoint(o, decodePosition(d, min(segmentA, lastVertex)));
    var b = transformPoint(o, decodePosition(d, min(segmentB, lastVertex)));
    // Arc length, so dashes keep their size and run on across segments.
    let scale = length(o.row0.xyz);
    var alongA = along * scale;
    // In perspective, a segment reaching behind the camera is cut where it crosses the near plane.
    // A long straight edge is one segment, and close to a part its far end can be behind the eye:
    // left out whole, it vanished from end to end.
    if (frame.perspective != 0u) {
        let near = frame.depthNear * 1.001;
        let wa = dot(a - frame.eye, frame.forward);
        let wb = dot(b - frame.eye, frame.forward);
        if (wa < near && wb < near) {
            kind = 0u;
        } else if (wa < near) {
            let cut = mix(a, b, (near - wa) / (wb - wa));
            alongA += distance(a, cut);
            a = cut;
        } else if (wb < near) {
            b = mix(a, b, (near - wa) / (wb - wa));
        }
    }
    let chordLift = select(0.0, d.edgeLift * length(o.row0.xyz), rawB == kEdgeNoFace);

    // A line lifted toward the eye must not come through a cut it lies behind. There a body may
    // hold the cut, whose cap is drawn on it, and the line would show through its solid: a dot
    // where an edge of another body runs away from the cut, or all of one that runs along close
    // behind. So the line ends at the cut, and goes half way to it at most, which still lifts it
    // off its own faces where no cap hides them. Elsewhere it keeps its lift, as does one on the
    // cut itself, such as the rim of a face cut along.
    let held = nearCut &&
               !liesOnCut(a, b, min(liftOf(a, chordLift), liftOf(b, chordLift)));
    var ends = vec2<bool>(false, false); // at the cut, so not drawn on past it
    for (var p = 0u; held && p < frame.sectionPlaneCount; p++) {
        let plane = frame.sectionPlanes[p];
        let overA = dot(plane.xyz, a) + plane.w;
        let overB = dot(plane.xyz, b) + plane.w;
        if (!sectionEnters(plane) || (overA > 0.0) == (overB > 0.0)) {
            continue; // one wholly cut away is left out below
        }
        let cut = mix(a, b, overA / (overA - overB));
        if (overA > 0.0) {
            alongA += distance(a, cut);
            a = cut;
            ends.x = true;
        } else {
            b = cut;
            ends.y = true;
        }
    }
    let alongB = alongA + distance(a, b);
    let clipA = frame.viewProjection * vec4f(lift(a, chordLift), 1.0);
    let clipB = frame.viewProjection * vec4f(lift(b, chordLift), 1.0);
    if (kind == 0u || clipA.w <= 1e-6 || clipB.w <= 1e-6) {
        return v;
    }

    let halfViewport = 0.5 * frame.viewport;
    let screenA = clipA.xy / clipA.w * halfViewport;
    let screenB = clipB.xy / clipB.w * halfViewport;
    let span = screenB - screenA;
    let spanLength = length(span);
    let direction = select(vec2f(1.0, 0.0), span / spanLength, spanLength > 1e-4);
    let normal = vec2f(-direction.y, direction.x);
    let inked = select(style.crease, style.ghostLine, kGhostLinePass);
    let lined = select(select(0.0, style.tangent, (kind & kTangent) != 0u), inked,
                       (kind & kInked) != 0u);
    let width = max(lined, select(0.0, style.highlight, (kind & kHighlighted) != 0u));
    let halfWidth = 0.5 * width + 1.0; // a pixel more, for the soft edge

    // Where it bends: where the line, going on from its lifted end, comes to what the cut allows.
    var bend = 1.0; // along the segment, in the world
    var unlifted = vec2f(0.0); // the ends' stored depths
    if (held) {
        let atA = frame.viewProjection * vec4f(a, 1.0);
        let atB = frame.viewProjection * vec4f(b, 1.0);
        unlifted = vec2f(atA.z / atA.w, atB.z / atB.w);
        let overA = clipA.z / clipA.w - unlifted.x - shortOf(screenA, unlifted.x);
        let overB = clipB.z / clipB.w - unlifted.y - shortOf(screenB, unlifted.y);
        if ((overA > 0.0) != (overB > 0.0)) {
            let along = overA / (overA - overB); // on the screen
            bend = along * clipA.w / mix(clipB.w, clipA.w, along);
        }
    }

    let joint = quad + (k >> 1u);
    let t = select(select(bend, 1.0, joint == 2u || !nearCut), 0.0, joint == 0u);
    let side = select(-1.0, 1.0, (k & 1u) != 0u);
    let clip = mix(clipA, clipB, t);
    let alongHere = t * clipB.w / clip.w; // on the screen
    let middle = mix(screenA, screenB, alongHere);
    // An end reaches past its corner, to join the next segment's.
    let past = select(select(0.0, 0.5, t == 1.0 && !ends.y), -0.5, t == 0.0 && !ends.x);
    var s = middle + direction * past * halfWidth + normal * side * halfWidth;
    // The composite samples at pixel + wobble, so a boundary appears shifted by minus the wobble
    // there; lines move with it.
    let wobble = wobbleOffset(pixelAt(s));
    s -= vec2f(wobble.x, -wobble.y);
    var depth = clip.z;
    if (held) {
        let most = cutDepthAt(pixelAt(s)) -
                   shortOf(middle, mix(unlifted.x, unlifted.y, alongHere));
        depth = min(depth, most * clip.w);
    }
    v.position = vec4f(s / halfViewport * clip.w, depth, clip.w);
    v.across = side * halfWidth;
    v.along = mix(alongA / pixelWorldOf(a), alongB / pixelWorldOf(b), alongHere);
    v.kind = kind;
    v.world = mix(a, b, t);
    return v;
}

@fragment
fn edgeFragment(in: EdgeVertex) -> @location(3) vec4f {
    // Metal's four samples share one evaluation at the pixel's centre, so a jittered sample moves
    // its position across and along the line back there.
    let toCentre = -frame.sampleOffset;
    let across = in.across + dpdx(in.across) * toCentre.x + dpdy(in.across) * toCentre.y;
    let alongHere = in.along + dpdx(in.along) * toCentre.x + dpdy(in.along) * toCentre.y;
    // Ghost lines are dashed, 4 on and 3 off in points: the drafting sign for what is behind.
    let period = 7.0 * style.pixelsPerPoint;
    let phase = fract(alongHere / period);
    let soft = fwidth(alongHere / period);
    if (kSection) {
        for (var p = 0u; p < frame.sectionPlaneCount; p++) {
            let plane = frame.sectionPlanes[p];
            if (dot(plane.xyz, in.world) + plane.w > 0.0) {
                discard;
            }
        }
    }
    let distance = abs(across);
    let crease = 1.0 - smoothstep(0.5 * style.crease - 0.5, 0.5 * style.crease + 0.5, distance);
    let highlight = 1.0 - smoothstep(0.5 * style.highlight - 0.5, 0.5 * style.highlight + 0.5,
                                     distance);
    var ink = vec4f(0.0);
    if (kGhostLinePass) {
        if ((in.kind & kInked) != 0u) {
            let dashed = 1.0 - smoothstep(0.5 * style.ghostLine - 0.5, 0.5 * style.ghostLine + 0.5,
                                          distance);
            ink.g = dashed * (1.0 - smoothstep(4.0 / 7.0 - soft, 4.0 / 7.0 + soft, phase));
        }
    } else {
        // A tangent's lighter ink goes where a crease's would, so where the two meet, the larger
        // value kept by the blend is the crease's.
        let tangent = style.tangentInk *
                      (1.0 - smoothstep(0.5 * style.tangent - 0.5, 0.5 * style.tangent + 0.5,
                                        distance));
        ink.r = select(select(0.0, tangent, (in.kind & kTangent) != 0u), crease,
                       (in.kind & kInked) != 0u);
        ink.b = select(0.0, highlight, (in.kind & kHighlighted) != 0u);
    }
    return ink;
}
