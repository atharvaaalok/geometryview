// The surface passes: the vertex stage pulls each vertex from the cache's own records, by the slot
// the cull gave its meshlet, and the fragment stage shades as the Metal renderer's surfaceFragment
// does. Override constants choose the pass, as Metal's function constants do.
//
// Section planes clip by discarding, where Metal uses clip distances, since Safari has none; only
// the section pipelines pay for it.

@group(1) @binding(0) var<storage, read> slots: array<vec2u>; // occurrence, meshlet
@group(1) @binding(1) var frontIds: texture_2d<u32>;          // the peel pass's front surface
@group(1) @binding(2) var frontDepths: texture_2d<f32>;
// A section's count of the closed surfaces behind the cut, by bit of each part's tag, from the
// parity pass: the total and tag bits 0-2, then bits 3-6.
@group(1) @binding(3) var parityLow: texture_2d<f32>;
@group(1) @binding(4) var parityHigh: texture_2d<f32>;
// Annotation meshes' count, apart: the total and their tags' bits 0-2, in steps of 1/255.
@group(1) @binding(5) var parityMesh: texture_2d<f32>;

// The ghost pass draws only ghosted faces, blended over everything opaque.
override kGhostPass: bool = false;
// With the ghost pass, the parts faded by an opacity of their own (kStateFaded) and not ghosted,
// drawn after the ghosts as they are, but writing pick ids: a faded part is picked as a solid one.
// Without it, the ghost pass keeps only the ghosts.
override kFadedPass: bool = false;
// Studio light with metal and roughness, rather than three flat bands.
override kPhysical: bool = false;
// The cast shadow: every solid face flattened onto the ground along the light.
override kShadowPass: bool = false;
// Section planes are on: geometry is clipped, and back faces seen through a cut are caps.
override kSection: bool = false;
// Classifying the shell: ids name occurrences rather than faces, and the peel pass keeps only the
// nearest surface of another part behind the one in front.
override kOccurrenceIds: bool = false;
override kPeel: bool = false;
// Which see-through layer this is: 0 none, 1 the shell's far walls, 2 its nearest front faces into
// depth only, 3 those faces again, blended.
override kShellLayer: u32 = 0u;
// The opaque pass: each face is held back for the lines lying on it (surfaceVertex).
override kHoldsForLines: bool = false;
// The lists' indices carry their corners, while triangle lines are shown (cull.wgsl).
override kCorners: bool = false;
// How steep a face is reckoned at most, in depth across a pixel, when it is held back for lines.
const kSteepest = 8.0;
// How much more of that each rank of a tie is held back (heldBack): more than two faces of one
// plane differ by, whose normals are rounded apart where their parts are turned differently.
const kTieHold = 1.0 / 1024.0;
// How much steeper the far side of a part cut open is reckoned than it is (pullVertex).
const kFarSteeper = 2.0;

// Set in a vertex's flags when its definition is not closed, so a cut through it has no cap, and
// when the occurrence is part of the see-through shell.
const kFlagOpen = 0x80u;
const kFlagShell = 0x08u;
// Set on a face ghosted on its own, in a part not ghosted whole. It keeps a skin in every ghost
// style: drawn as lines only, it would look hidden.
const kFlagFaceGhost = 0x20u;
// Set on an annotation's mesh, whose cut is counted apart from the parts'.
const kFlagAnnotation = 0x10u;
// Set on a part or face an extension lights, as hover lights one (ADR 0023).
const kFlagLit = 0x40u;

struct SurfaceVertex {
    @builtin(position) position: vec4f,
    @location(0) normal: vec3f,
    @location(1) @interpolate(flat) id: u32,
    // State flags in the low byte, the body's tag in the next, its look above.
    @location(2) @interpolate(flat) flags: u32,
    @location(3) world: vec3f, // for clipping by section planes
    // The depth as drawn, before the opaque pass holds faces back for lines (surfaceVertex): what
    // picking, outlines and occlusion read.
    @location(4) @interpolate(linear) depth: f32,
    // How far along its map a drawing's field puts the point, 0 to 1, or below 0 for none: for a
    // part an extension lights in a colour of its own, -1 less its index in litColors.
    @location(6) field: f32,
}

// A surface, its vertices shared by the triangles that meet at them.
@vertex
fn surfaceVertex(@builtin(vertex_index) index: u32) -> SurfaceVertex {
    return pullVertex(select(index, index & kCornerMask, kCorners));
}

// A surface whose triangles ink their sides: each corner its own vertex, knowing which it is.
struct LinedVertex {
    @builtin(position) position: vec4f,
    @location(0) normal: vec3f,
    @location(1) @interpolate(flat) id: u32,
    @location(2) @interpolate(flat) flags: u32,
    @location(3) world: vec3f,
    @location(4) @interpolate(linear) depth: f32,
    // Where in its triangle a pixel lies, linear on screen, so distances to the sides are exact.
    @location(5) @interpolate(linear) corner: vec3f,
    @location(6) field: f32,
}

@vertex
fn linedVertex(@builtin(vertex_index) index: u32) -> LinedVertex {
    let v = pullVertex(index & kCornerMask);
    let corner = select(vec3f(0.0), vec3f(1.0), vec3u(index >> kCornerShift) == vec3u(0u, 1u, 2u));
    return LinedVertex(v.position, v.normal, v.id, v.flags, v.world, v.depth, corner, v.field);
}

// A vertex's clip depth, held back for the lines on its face by the face's change in depth across
// `reach` pixels, as if it were `steeper` by that much more, and for the bodies that go before its own where their faces lie together, by its
// tie (render/ties.h).
//
// Two faces in one plane must come out at one depth however each is cut into triangles, so what is
// taken is the same all over a plane, or goes as the depth itself does: stored depth is then still
// linear across the screen, and every triangle of the plane agrees. In perspective that is stored
// depth's own slope, from the plane's distance to the eye. Sliding each vertex along its view ray
// instead was off by 250 to 1,900 times depth's precision from one triangle to another.
fn heldBack(clip: vec4f, fromEye: vec3f, normal: vec3f, reach: f32, steeper: f32,
            occurrenceFlags: u32) -> f32 {
    let rank = f32((occurrenceFlags >> kOccurrenceTieShift) & kMaxTieRank);
    let give = unpack2x16float(occurrenceFlags).y;
    let along = abs(dot(normal, frame.forward));
    let across = sqrt(max(1.0 - along * along, 0.0));
    let pixels = reach * (1.0 + kTieHold * rank) * frame.worldPerPixel;
    if (frame.perspective != 0u) {
        let plane = max(abs(dot(normal, fromEye)), 1e-6 * frame.steepAt);
        let most = kSteepest / frame.steepAt;
        let share = pixels * (clip.w * min(across / plane, most) + steeper) +
                    give * min(1.0 / plane, most) + rank * frame.tieStep;
        return clip.z * (1.0 - share);
    }
    let steep = min(across / max(along, 1e-4), kSteepest) + steeper;
    let back = pixels * steep + give / max(along, 1.0 / kSteepest);
    return clip.z - back / (frame.depthFar - frame.depthNear) - rank * frame.tieStep;
}

// The vertex at index slot << kSlotShift | vertex within the meshlet.
fn pullVertex(index: u32) -> SurfaceVertex {
    let slot = slots[index >> kSlotShift];
    let o = occurrences[slot.x];
    let d = definitions[o.definition];
    let m = meshletAt(d, slot.y);
    let vertexIndex = m.vertexOffset + min(index & ((1u << kSlotShift) - 1u),
                                           max(m.vertexCount, 1u) - 1u);
    let world = transformPoint(o, decodePosition(d, vertexIndex));
    let normal = transformDirection(o, decodeNormal(d, vertexIndex));
    let state = states[slot.x];
    let face = m.faceBase + localFace(d, vertexIndex);
    let flags = faceFlags(state, face);

    var out: SurfaceVertex;
    out.position = frame.viewProjection * vec4f(world, 1.0);
    // An opened part's inside, a face turned away from the eye, is drawn a hair behind where it
    // is. Where it lies on another part's face, as a shell resting on a lip or a sleeve around a
    // shaft, that face then shows, steadily, rather than the two taking turns pixel by pixel as the
    // view moves. By twice the chord error, which two parts' facets can cross by, and at least
    // half a pixel for depth precision. Only depth moves: the point slides along its own view ray,
    // so it covers the same pixels, and section planes cut it where they did. See ADR 0007.
    let opened = (d.flags & kDefinitionOpen) == 0u && (state.flags & kStateOpened) != 0u;
    var away = frame.forward;
    if (frame.perspective != 0u) {
        away = normalize(world - frame.eye);
    }
    var sink = 0.0;
    if (opened && !kShadowPass && dot(normal, away) > 0.0) {
        sink = max(d.edgeLift * length(o.row0.xyz), kInsideSinkPixels * pixelWorldOf(world));
        out.position = frame.viewProjection * vec4f(world + away * sink, 1.0);
    }
    // The depth picking, outlines and occlusion read: as drawn, before the hold below.
    var drawn = out.position;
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
    if (kHoldsForLines || kGhostPass || kShellLayer != 0u) {
        let reach = select(0.0, lineReach() * select(1.0, 1.5, sink > 0.0), kHoldsForLines);
        let far = kSection && (d.flags & kDefinitionOpen) == 0u && !opened &&
                  dot(normal, away) > 0.0;
        out.position.z = heldBack(out.position, world - frame.eye, normal, reach,
                                  select(0.0, kFarSteeper, far), o.flags);
    }
    out.normal = frame.viewRotation * normal;
    out.id = o.idBase + face + 1u;
    out.world = world;
    // Neighbouring bodies have different tags, unless their indices differ by a multiple of 126.
    // One with no outline of its own has the quiet tag.
    let tag = select(1u + slot.x % kTagValues, kTagQuiet, (state.flags & kStateNoOutline) != 0u);
    // An open surface, or a closed part opened by a hidden or ghosted face: its back faces are its
    // inside, and a cut through it has no cap.
    let open = select(0u, kFlagOpen, (d.flags & kDefinitionOpen) != 0u || opened);
    let shell = (state.look & kLookShell) != 0u;
    // A face an annotation tones takes its tone's look. A cap keeps the part's: it is the solid
    // cut, not the face behind it.
    var look = state.look & kLookIndex;
    let tone = faceTone(state, face);
    if (tone != 0u && (kHoldsForLines || kGhostPass || kShellLayer != 0u)) {
        look = style.toneLooks + tone - 1u;
    }
    let faceGhost = (flags & kStateGhost) != 0u && (state.flags & kStateGhost) == 0u;
    let annotation = select(0u, kFlagAnnotation, (o.flags & kOccurrenceAnnotation) != 0u);
    let litUp = select(0u, kFlagLit, faceLit(state, face));
    out.flags = flags | open | select(0u, kFlagShell, shell) | select(0u, kFlagFaceGhost, faceGhost) |
                annotation | litUp | (tag << 8u) | (look << 16u);
    // A drawing's field: its look's second texel is where its values start in the palette. A part
    // with none that an extension lights in a colour of its own carries which in its place, as -1
    // less its index in litColors (-2 to -8): a value more to each vertex costs a large model's
    // every frame, lit or not.
    let litIndex = (state.flags >> kStateLitColorShift) & 7u;
    out.field = select(-1.0, -1.0 - f32(litIndex), litUp != 0u && litIndex != 0u);
    if ((state.flags & kStateField) != 0u) {
        out.field = bitcast<f32>(palette[palette[(state.look & kLookIndex) * 3u + 1u] + vertexIndex]);
    }
    if (kOccurrenceIds) {
        out.id = slot.x + 1u;
    }
    // Faces never share vertices, so moving all of a face's vertices to one point outside the view
    // removes exactly that face, with no discard. A faded part's faces are the faded pass's, but
    // those the person ghosts, which are the ghost pass's.
    let ghost = (flags & kStateGhost) != 0u;
    let faded = (state.flags & kStateFaded) != 0u && !ghost;
    // While see-through fades the shell, opaque passes leave it out and the shell layers draw it.
    let fading = frame.seeThrough > 0.0;
    var dropped = (flags & kStateHidden) != 0u ||
                  select(ghost || faded, select(!ghost, !faded, kFadedPass), kGhostPass);
    if (kOccurrenceIds) {
        // Classifying draws one separate assembly at a time, without the shells already found,
        // and never an annotation's mesh.
        dropped = dropped || (shell && frame.excludeShells != 0u) ||
                  (frame.classifyGroup != 0u && o.shellGroup != frame.classifyGroup) ||
                  (o.flags & kOccurrenceAnnotation) != 0u;
    } else if (kShellLayer == 0u) {
        dropped = dropped || (shell && fading && !kGhostPass && !kShadowPass);
    } else {
        dropped = dropped || !shell || !fading;
    }
    // An annotation's mesh casts no shadow: the ground is the model's.
    dropped = dropped || (kShadowPass && (o.flags & kOccurrenceAnnotation) != 0u);
    if (dropped) {
        out.position = vec4f(0.0, 0.0, 2.0, 1.0);
        drawn = out.position;
    } else if (kShadowPass) {
        // Held at mid depth, since the flattened model can reach outside the depth range.
        let clip = frame.viewProjection * vec4f(shadowOf(world), 1.0);
        out.position = vec4f(clip.xy, 0.5 * clip.w, clip.w);
        drawn = out.position;
    }
    out.depth = drawn.z / drawn.w;
    return out;
}

fn sectionCuts(world: vec3f) -> bool {
    for (var k = 0u; k < frame.sectionPlaneCount; k++) {
        let plane = frame.sectionPlanes[k];
        if (dot(plane.xyz, world) + plane.w > 0.0) {
            return true;
        }
    }
    return false;
}

// For the parity and the caps: cut only by the planes the view enters through. A cap shows where
// the view ray enters the kept region, and whether that point is inside a part is told by every
// surface behind it, out to infinity, past any plane the ray leaves through.
fn sectionCutsBefore(world: vec3f) -> bool {
    for (var k = 0u; k < frame.sectionPlaneCount; k++) {
        let plane = frame.sectionPlanes[k];
        if (dot(plane.xyz, world) + plane.w > 0.0 && sectionEnters(plane)) {
            return true;
        }
    }
    return false;
}

// ---- Flat bands, after Colorfigures --------------------------------------------------------

// Three flat tones with a soft step between them. The step widens with the normal's rate of
// change, so curved parts stay smooth and flat faces keep crisp bands.
fn band3(d: f32, hi: f32, lo: f32, soft: f32, light: vec3f, mid: vec3f, dark: vec3f) -> vec3f {
    let a = smoothstep(hi - soft, hi + soft, d);
    let b = smoothstep(lo - soft, lo + soft, d);
    return select(mix(dark, mid, b), mix(mid, light, a), a > 0.0);
}

// ---- The studio, after step_viewer ----------------------------------------------------------
// Fixed to the camera, in view space with y up: a soft sky over a darker floor, light walls to
// either side, a key box above and to the right, a weaker fill to the left, a bright horizon strip
// and tall strip lights, which together make curved metal read as metal.

const kKey = vec3f(0.4537, 0.7059, 0.5440);
const kFill = vec3f(-0.7526, 0.1003, 0.6508);

// smoothstep that also runs downhill, when edge0 > edge1.
fn ramp(edge0: f32, edge1: f32, x: f32) -> f32 {
    let t = saturate((x - edge0) / (edge1 - edge0));
    return t * t * (3.0 - 2.0 * t);
}

fn studio(d: vec3f, rough: f32) -> vec3f {
    let spread = mix(0.05, 0.55, rough);
    let edge = mix(1.0, 0.3, style.sharpness);
    var c = mix(style.floorColor, style.sky, ramp(-0.35, 0.65, d.y));
    c += style.fillLight * ramp(0.2, 0.9, abs(d.x)) * select(0.6, 0.8, d.x > 0.0);
    c *= 1.0 - 0.5 * ramp(0.15, 0.95, d.z) * (1.0 - abs(d.x));
    let key = ramp(1.0 - spread * (0.9 + 0.8 * edge), 1.0 - spread * (0.9 - 0.75 * edge),
                   dot(d, kKey));
    let fill = ramp(1.0 - 2.2 * spread, 1.0 - 2.2 * spread * (1.0 - edge * 0.9), dot(d, kFill));
    let q = (d.y - 0.16) / (0.06 + 0.32 * rough);
    let strip = exp(-q * q);
    let stripWidth = 0.07 + 0.3 * rough;
    let stripEdge = stripWidth * mix(0.9, 0.25, style.sharpness);
    let tall = ramp(0.98, 0.8, abs(d.y));
    let right = ramp(stripWidth + stripEdge, stripWidth - stripEdge, abs(d.x - 0.62)) * tall;
    let left = ramp(stripWidth + stripEdge, stripWidth - stripEdge, abs(d.x + 0.7)) * tall;
    let white = vec3f(1.0, 0.99, 0.97);
    return c + style.keyLight * key + style.fillLight * fill + style.band * strip +
           white * (style.strips.x * right + style.strips.y * left);
}

// Linear light to display values: exposure, then a gentle shoulder or a filmic curve.
fn tone(color: vec3f) -> vec3f {
    let c = color * style.exposure;
    let shoulder = c / (1.0 + 0.22 * c);
    let film = saturate((c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14));
    return pow(max(mix(shoulder, film, style.contrast), vec3f(0.0)), vec3f(1.0 / 2.2));
}

fn irradiance(n: vec3f) -> vec3f {
    let ambient = mix(style.floorColor, style.sky, 0.5 + 0.5 * n.y);
    let wrap = max(0.0, (dot(n, kKey) + 0.35) / 1.35);
    return 0.75 * ambient + 0.4 * style.keyLight * wrap * wrap +
           0.15 * style.fillLight * max(dot(n, kFill), 0.0);
}

// A surface of base colour, metalness and roughness under the studio, in display values.
fn lit(n: vec3f, v: vec3f, baseColor: vec3f, metal: f32, rough: f32) -> vec3f {
    let base = pow(baseColor, vec3f(2.2));
    let nv = saturate(dot(n, v));
    let f0 = mix(vec3f(0.04), base, metal);
    let fresnel = f0 + (1.0 - f0) * pow(1.0 - nv, 5.0) * (1.0 - 0.75 * rough);
    let specular = studio(reflect(-v, n), rough) * fresnel;
    // Metals keep a little body colour, as a satin finish does, and less when polished.
    let diffuse = base * irradiance(n) * mix(1.0, style.metalDiffuse, metal);
    return tone(diffuse + specular);
}

// The direction toward the eye at a pixel, in view space.
fn toEye(pixel: vec2f) -> vec3f {
    if (frame.perspective == 0u) {
        return vec3f(0.0, 0.0, 1.0);
    }
    let ndc = vec2f(pixel.x / frame.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / frame.viewport.y * 2.0);
    return normalize(vec3f(-ndc.x * frame.tanHalfX, -ndc.y * frame.tanHalfY, 1.0));
}

// ---- Section caps, after step_viewer ---------------------------------------------------------
// A back face seen through a cut is exactly where the view ray crossed the plane inside a closed
// part, so it is shaded as the cut surface, hatched in the plane's own coordinates.

struct Ray {
    origin: vec3f,
    direction: vec3f,
}

// The view ray through a pixel, in world space.
fn viewRay(pixel: vec2f) -> Ray {
    let ndc = vec2f(pixel.x / frame.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / frame.viewport.y * 2.0);
    if (frame.perspective != 0u) {
        return Ray(frame.eye, normalize(frame.forward + frame.right * ndc.x * frame.tanHalfX +
                                        frame.up * ndc.y * frame.tanHalfY));
    }
    return Ray(frame.eye + frame.right * ndc.x * frame.halfWidth +
               frame.up * ndc.y * frame.halfHeight, frame.forward);
}

// Coverage of one family of hatch lines, `q` counting lines. Lines crowded closer than a few
// pixels fade out rather than turn to moiré.
fn hatchLines(q: f32, pixelsPerPoint: f32) -> f32 {
    let perPixel = max(length(vec2f(dpdx(q), dpdy(q))), 1e-6);
    let pixels = abs(fract(q) - 0.5) / perPixel;
    let crowding = smoothstep(3.5 * pixelsPerPoint, 5.5 * pixelsPerPoint, 1.0 / perPixel);
    return crowding * saturate(0.4 * pixelsPerPoint + 0.5 - pixels);
}

// Hatch coverage at a pixel, on the plane the view ray entered the kept region through: 45 degree
// lines about 0.8 points wide. Each body's tag varies their direction and spacing, and crosses
// some, so cut parts side by side differ.
struct Entry {
    plane: u32,
    world: vec3f,
}

// The plane the view ray through a pixel entered the kept region through, and where.
fn cutEntry(pixel: vec2f) -> Entry {
    let ray = viewRay(pixel);
    var entry = 0u;
    var entryT = -3.4e38;
    var entered = false;
    for (var k = 0u; k < frame.sectionPlaneCount; k++) {
        let plane = frame.sectionPlanes[k];
        let denominator = dot(plane.xyz, ray.direction);
        if (denominator < 0.0) { // from the cut side into the kept side
            let t = -(dot(plane.xyz, ray.origin) + plane.w) / denominator;
            if (t > entryT) {
                entryT = t;
                entry = k;
                entered = true;
            }
        }
    }
    return Entry(entry, ray.origin + ray.direction * select(0.0, entryT, entered));
}

// Whether the view ray through a pixel enters the kept region at all: where it crosses the last
// plane it enters through, it is inside every other plane. A ray that passes beside a box of planes
// crosses the near ones outside it, and has no cap.
fn entryKept(pixel: vec2f) -> bool {
    let world = cutEntry(pixel).world;
    let tolerance = 1e-4 * max(1.0, length(world));
    for (var k = 0u; k < frame.sectionPlaneCount; k++) {
        let plane = frame.sectionPlanes[k];
        if (dot(plane.xyz, world) + plane.w > tolerance) {
            return false;
        }
    }
    return true;
}

fn capHatch(pixel: vec2f, tag: u32) -> f32 {
    let entry = cutEntry(pixel);
    let normal = frame.sectionPlanes[entry.plane].xyz;
    let world = entry.world;
    let u = normalize(cross(normal, select(vec3f(1.0, 0.0, 0.0), vec3f(0.0, 0.0, 1.0),
                                           abs(normal.z) < 0.9)));
    let v = cross(normal, u);
    var depth = 1.0;
    if (frame.perspective != 0u) {
        depth = max(dot(world - frame.eye, frame.forward), 1e-6);
    }
    let pixelWorld = frame.worldPerPixel * depth;
    let sense = select(-1.0, 1.0, (tag & 1u) != 0u);
    let spacing = (6.0 + 2.0 * f32(tag % 3u)) * style.pixelsPerPoint * pixelWorld * 1.41421356;
    let a = dot(world, u);
    let b = dot(world, v);
    let lines = hatchLines((a + sense * b) / spacing, style.pixelsPerPoint);
    let crossing = hatchLines((a - sense * b) / spacing, style.pixelsPerPoint);
    return max(lines, select(0.0, crossing, tag % 4u == 0u));
}

// ---- Shading ---------------------------------------------------------------------------------

struct SurfaceOutput {
    @location(0) color: vec4f,
    @location(1) id: u32,
    @location(2) depth: f32, // at the pixel's centre, as Metal's depth copy is
    @location(4) tags: vec2u, // the pipeline's write mask picks solid or ghost
}

// The depth as drawn, unbiased (SurfaceVertex.depth), at the pixel's centre. Metal shades once
// per pixel, there, for all four samples; a jittered sample moves its depth back along the surface.
fn centreOf(depth: f32) -> f32 {
    let toCentre = -frame.sampleOffset;
    return depth + dpdx(depth) * toCentre.x + dpdy(depth) * toCentre.y;
}

// How much of a cap's own depth it keeps on top of the plane's: enough to order caps among
// themselves, nearest back face first, and too little to fall behind anything else. An
// annotation's mesh keeps less again, so its cap lies over the cap of the part it is drawn into.
const kCapDepthShare = 1.0 / 1024.0;
const kMeshCapDepthShare = kCapDepthShare * kCapDepthShare;

// A cap's depth: on the plane the pixel's ray entered the kept region through, in this sample's
// view, nearer than everything behind the cut and never behind the fragment's own depth.
fn capDepth(position: vec4f, share: f32) -> f32 {
    let plane = frame.sectionDepths[cutEntry(position.xy).plane];
    if (plane.w == 0.0) {
        return position.z; // the plane is seen edge on
    }
    let ndc = vec2f(position.x / frame.viewport.x * 2.0 - 1.0,
                    1.0 - position.y / frame.viewport.y * 2.0);
    let onPlane = dot(plane.xyz, vec3f(ndc, 1.0));
    return max(position.z, onPlane - (onPlane - position.z) * share);
}

@fragment
fn surfaceFragment(in: SurfaceVertex, @builtin(front_facing) frontFacing: bool) -> SurfaceOutput {
    if (kSection && sectionCuts(in.world)) {
        discard;
    }
    return shade(in, frontFacing, centreOf(in.depth), 0.0);
}

// How much ink a pixel takes from its triangle's sides, from where it lies in the triangle: its
// distance in pixels to each side, and the triangle's width across that side, which says how
// crowded the lines are. Each triangle draws its half of a side it shares with another, so the
// line is whole where they meet. As surface.metal's triangleInk.
fn triangleInk(corner: vec3f) -> f32 {
    let perPixel = max(vec3f(length(vec2f(dpdx(corner.x), dpdy(corner.x))),
                             length(vec2f(dpdx(corner.y), dpdy(corner.y))),
                             length(vec2f(dpdx(corner.z), dpdy(corner.z)))), vec3f(1e-6));
    let away = corner / perPixel; // to each side, the one opposite each corner
    let across = 1.0 / perPixel;  // from each side to the corner opposite it
    let cover = saturate(vec3f(0.5 * style.triangleLine + 0.5) - away);
    let room = mix(vec3f(kTriangleCrowdedShare), vec3f(1.0),
                   smoothstep(vec3f(kTriangleCrowding.x * style.pixelsPerPoint),
                              vec3f(kTriangleCrowding.y * style.pixelsPerPoint), across));
    let ink = cover * room;
    return kTriangleInk * style.inkAlpha * max(ink.x, max(ink.y, ink.z));
}

@fragment
fn linedFragment(in: LinedVertex, @builtin(front_facing) frontFacing: bool) -> SurfaceOutput {
    // Taken first, where every pixel of a quad runs it, since it reads screen derivatives.
    let lines = triangleInk(in.corner);
    if (kSection && sectionCuts(in.world)) {
        discard;
    }
    let v = SurfaceVertex(in.position, in.normal, in.id, in.flags, in.world, in.depth, in.field);
    return shade(v, frontFacing, centreOf(in.depth), lines);
}

// Counts the closed surfaces behind the cut, each part's apart: every surface adds one to the
// total and one to each bit set in its body's tag. Where the cut plane lies inside one closed
// part, the total ends odd and the odd bits spell that part's tag, since every other part is
// crossed an even number of times.
//
// Annotations' meshes are counted apart, by the low three bits of their tags, as the Metal
// renderer counts them: a mesh drawn into a part, as a finding's region or another position of
// it, then has its cap, and the part keeps its own around it.
struct ParityOutput {
    @location(0) low: vec4f,
    @location(1) high: vec4f,
    @location(2) mesh: vec4f,
}

fn parityCounts(in: SurfaceVertex) -> ParityOutput {
    if (kSection && sectionCutsBefore(in.world)) {
        discard;
    }
    let tag = (in.flags >> 8u) & 0x7Fu;
    let low = (vec3u(tag) >> vec3u(0u, 1u, 2u)) & vec3u(1u);
    if ((in.flags & kFlagAnnotation) != 0u) {
        return ParityOutput(vec4f(0.0), vec4f(0.0), vec4f(1.0, vec3f(low)) / 255.0);
    }
    let high = (vec4u(tag) >> vec4u(3u, 4u, 5u, 6u)) & vec4u(1u);
    return ParityOutput(vec4f(1.0, vec3f(low)), vec4f(high), vec4f(0.0));
}

@fragment
fn parityFragment(in: SurfaceVertex) -> ParityOutput {
    return parityCounts(in);
}

// For a scene with no annotation's mesh: the parts' two targets alone.
struct PartsParityOutput {
    @location(0) low: vec4f,
    @location(1) high: vec4f,
}

@fragment
fn parityPartsFragment(in: SurfaceVertex) -> PartsParityOutput {
    let counts = parityCounts(in);
    return PartsParityOutput(counts.low, counts.high);
}

struct CapOutput {
    @location(0) color: vec4f,
    @location(1) id: u32,
    @location(2) depth: f32,
    @location(4) tags: vec2u,
    @builtin(frag_depth) stored: f32,
}

// The caps, drawn again by the part the cut plane lies inside: its back face, shaded as before,
// but on the plane, so a part touching it from behind can neither show through nor claim the cut.
@fragment
fn capFragment(in: SurfaceVertex, @builtin(front_facing) frontFacing: bool) -> CapOutput {
    if (sectionCutsBefore(in.world) || !entryKept(in.position.xy)) {
        discard;
    }
    // Its own count, the parts' or the meshes', ends odd and spelling its own tag.
    let p = vec2i(in.position.xy);
    let mesh = (in.flags & kFlagAnnotation) != 0u;
    var total = 0u;
    var code = 0u;
    var share = kCapDepthShare;
    var own = (in.flags >> 8u) & 0x7Fu;
    if (mesh) {
        let counts = vec4u(textureLoad(parityMesh, p, 0) * 255.0 + 0.5) & vec4u(1u);
        total = counts.x;
        code = counts.y | (counts.z << 1u) | (counts.w << 2u);
        own = own & 0x07u;
        share = kMeshCapDepthShare;
    } else {
        let low = vec4u(textureLoad(parityLow, p, 0) + 0.5) & vec4u(1u);
        let high = vec4u(textureLoad(parityHigh, p, 0) + 0.5) & vec4u(1u);
        total = low.x;
        code = low.y | (low.z << 1u) | (low.w << 2u) | (high.x << 3u) | (high.y << 4u) |
               (high.z << 5u) | (high.w << 6u);
    }
    if (total == 0u || code != own) {
        discard;
    }
    let stored = capDepth(in.position, share);
    // Its depth copy at the pixel's centre, as every other surface's: the plane is flat on screen.
    let toCentre = -frame.sampleOffset;
    let centred = stored + dpdx(stored) * toCentre.x + dpdy(stored) * toCentre.y;
    let s = shade(in, frontFacing, centred, 0.0);
    return CapOutput(s.color, s.id, s.depth, s.tags, stored);
}

fn shade(in: SurfaceVertex, frontFacing: bool, depth: f32, lines: f32) -> SurfaceOutput {
    let flags = in.flags & 0x07u; // state, without the shell, face ghost and open bits
    var tag = (in.flags >> 8u) & 0xFFu;
    // Computed before any branch, since hatch width comes from screen derivatives.
    var hatch = 0.0;
    if (kSection) {
        hatch = capHatch(in.position.xy, tag);
    }
    let look = in.flags >> 16u;
    let selected = (flags & kStateSelected) != 0u;
    var texels = vec3u(palette[look * 3u], palette[look * 3u + 1u], palette[look * 3u + 2u]);
    if (selected) {
        texels = style.selection.xyz;
    }
    var t0 = texelColor(texels.x);
    var t1 = texelColor(texels.y);
    var t2 = texelColor(texels.z);
    if (in.field >= 0.0 && !selected) {
        // A drawing's field, through its map, whose colours start at the look's third texel: in
        // the style's bands, or a matte finish under its lights, as a painted part is.
        let x = saturate(in.field) * 255.0;
        let i = min(u32(x), 254u);
        let c = mix(texelColor(palette[texels.z + i]), texelColor(palette[texels.z + i + 1u]),
                    x - f32(i));
        t0 = c;
        t1 = c * 0.84;
        t2 = c * 0.58;
        if (kPhysical) {
            t1 = vec3f(0.0, 0.7, 0.0);
            t2 = mix(c, vec3f(1.0), 0.2);
        }
    }
    let n = normalize(in.normal);

    // The inside of an open surface, seen from behind, is a little darker than its outside.
    var color: vec3f;
    if (kPhysical) {
        let v = toEye(in.position.xy);
        color = select(0.82 * lit(-n, v, t0, t1.x, t1.y), lit(n, v, t0, t1.x, t1.y), frontFacing);
    } else {
        // Derivatives are taken before choosing a side, where every pixel of a quad runs them.
        let outside = dot(n, style.lightExterior);
        let inside = dot(-n, style.lightInterior);
        let softOutside = clamp(1.5 * fwidth(outside), 0.02, 0.18);
        let softInside = clamp(1.5 * fwidth(inside), 0.02, 0.18);
        color = select(band3(inside, 0.6, 0.05, softInside, t0, t1, t2),
                       band3(outside, -0.15, -0.45, softOutside, t0, t1, t2), frontFacing);
    }

    // A cut through a closed part: the cap, hatched, and tagged so outlines mark the cut.
    if (kSection && !frontFacing && (in.flags & kFlagOpen) == 0u && frame.sectionPlaneCount > 0u) {
        var fill = t0;
        var line = mix(t2, style.ink, max(style.capInk, 0.3));
        if (kPhysical) {
            fill = t2;
            line = mix(t2 * 0.6, style.ink, max(style.capInk, 0.15));
        }
        color = mix(fill, line, hatch);
        tag |= kTagCap;
    } else {
        // A cap is the cut's, not a triangle of the mesh, so only faces take the triangles' ink.
        color = mix(color, style.ink, lines);
    }

    let hovered = in.id >= frame.hoverFirst && in.id < frame.hoverEnd;
    let litUp = (in.flags & kFlagLit) != 0u; // an extension's, as hover lights a part
    // In the extension's colour, if it gave one; hovered, in the style's.
    var litIndex = 0u;
    if (litUp && in.field < -1.5) {
        litIndex = min(u32(round(-1.0 - in.field)), 7u);
    }
    let litColor = frame.litColors[litIndex / 4u][litIndex % 4u];
    let lift = select(style.hover, texelColor(litColor), !hovered && litColor != 0u);
    if (kShellLayer == 1u) {
        // The shell's far walls lie under everything, over the sheet they are mixed into.
        let wall = mix(color, style.sheetTop, 0.55);
        return SurfaceOutput(vec4f(mix(sheetColor(in.position.xy), wall, 0.5 * frame.seeThrough),
                                   1.0), in.id, depth, vec2u(0u));
    }
    if (kShellLayer == 3u) {
        if (hovered || litUp) {
            color = mix(color, lift, style.hoverAmount * select(1.0, 0.5, selected));
        }
        return SurfaceOutput(vec4f(color, 1.0 - 0.8 * frame.seeThrough), in.id, depth,
                             vec2u(0u, kTagShell | tag));
    }
    if (kGhostPass) {
        // A faint skin over what lies behind, or none at all for a part ghosted as lines only. A
        // face ghosted on its own always has one. Hovered with the ghost tool held, it shows
        // enough to be clicked back.
        //
        // A part an extension fades by an opacity of its own has it in its look, and keeps its
        // colour; ghosted by the person too, it is a ghost, at that opacity of one. A drawing's
        // see-through mesh is a ghost, clicked through, drawn as its own look says.
        let own = f32(texels.x >> 24u) / 255.0;
        let ownLook = kFadedPass || ((in.flags & kFlagAnnotation) != 0u && own < 1.0);
        if (!ownLook) {
            color = mix(color, style.sheetTop, 0.45);
        }
        let skin = ownLook || (style.ghostStyle & kGhostShell) != 0u ||
                   (in.flags & kFlagFaceGhost) != 0u;
        var alpha = select(select(0.0, style.ghostAlpha, skin), 1.0, ownLook) * own;
        if (hovered || litUp) {
            color = mix(color, lift, style.hoverAmount);
        }
        if (hovered && !kFadedPass) {
            alpha = max(alpha, style.ghostAlpha) * 1.6;
        }
        // The tag says whether the skin dims what is behind; the cap bit is kept.
        let value = tag & ~kTagCap;
        let body = select(1u + (value - 1u) % kGhostTagValues, kGhostTagQuiet, value == kTagQuiet);
        let ghostTag = (tag & kTagCap) | select(0u, kTagSkin, skin) | body;
        return SurfaceOutput(vec4f(color, alpha), in.id, depth, vec2u(ghostTag));
    }
    if (hovered && frame.hoverHides != 0u) {
        color = mix(color, style.hideTint, 0.6);
    } else if (hovered || litUp) {
        // On a selection hover lifts only half as much, so the selection stays readable.
        color = mix(color, lift, style.hoverAmount * select(1.0, 0.5, selected));
    }
    return SurfaceOutput(vec4f(color, 1.0), in.id, depth, vec2u(tag));
}

// Classifying the shell: occurrence ids only. The peel pass keeps only what lies behind the
// front surface, and belongs to another part.
struct IdOutput {
    @location(1) id: u32,
    @location(2) depth: f32,
}

@fragment
fn classifyFragment(in: SurfaceVertex) -> IdOutput {
    if (kPeel) {
        let p = vec2i(in.position.xy);
        let front = textureLoad(frontDepths, p, 0).r;
        if (textureLoad(frontIds, p, 0).r == in.id ||
            in.position.z >= front - (1e-5 * front + 1e-7)) {
            discard;
        }
    }
    return IdOutput(in.id, in.position.z);
}

// The shadow mask: coverage only.
@fragment
fn shadowFragment(in: SurfaceVertex) -> @location(0) vec4f {
    if (kSection && sectionCuts(in.world)) {
        discard;
    }
    return vec4f(1.0);
}

// The shell's nearest front faces, into depth only.
@fragment
fn depthFragment(in: SurfaceVertex) {
    if (kSection && sectionCuts(in.world)) {
        discard;
    }
}
