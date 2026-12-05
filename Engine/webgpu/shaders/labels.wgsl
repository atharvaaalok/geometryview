// Labels: what the core lays out (render/labels.h), drawn over the composited frame in its pass:
// glyphs from the labels' atlas, a signed distance field, and shapes from their exact distance.
// Twice: every quad's halo, then its ink. As Engine/shaders/labels.metal; a module of its own, with
// no common source.

struct LabelGlyph {
    origin: vec2f,  // a glyph: its cell's top left; a shape: its centre; a line: its start
    end: vec2f,     // a line: its end
    scale: f32,     // a glyph: pixels to an atlas pixel; a shape: its radius; a line: half its width
    haloWidth: f32, // pixels
    cell: u32,      // a glyph: its place in the atlas; else a shape (gpu_types.h LabelShape)
    ink: u32,       // RGBA8, red in the low byte
    halo: u32,
    bounds: u32,    // a glyph: its ink's in the cell, a byte each side; a shape: its outline
}

struct LabelUniforms {
    viewport: vec2f,
    atlasSize: vec2f,
    cellSize: vec2f,
    range: f32,
    columns: u32,
    glyphCount: u32,
    pad0: u32,
    pad1: u32,
    pad2: u32,
}

const kLabelShapeBase = 0x10000u;
const kLabelTriangle = 0x10000u;
const kLabelDiamond = 0x10001u;
const kLabelSquare = 0x10002u;
const kLabelCircle = 0x10003u;
const kLabelHexagon = 0x10004u;
const kLabelRing = 0x10005u;
const kLabelLine = 0x10006u;

@group(1) @binding(0) var<uniform> labelUniforms: LabelUniforms;
@group(1) @binding(1) var<storage, read> labelGlyphs: array<LabelGlyph>;
@group(1) @binding(2) var labelAtlas: texture_2d<f32>;
@group(1) @binding(3) var labelSampler: sampler;

override kLabelInk: bool = false;

struct LabelVarying {
    @builtin(position) position: vec4f,
    // A glyph: atlas pixels. A shape: pixels from its centre. A line: along it from its start, and
    // across it.
    @location(0) uv: vec2f,
    @location(1) @interpolate(flat) scale: f32,
    @location(2) @interpolate(flat) haloWidth: f32,
    @location(3) @interpolate(flat) extent: f32, // a line's length
    @location(4) @interpolate(flat) shape: u32,  // 0 for a glyph
    @location(5) @interpolate(flat) color: vec4f,
    @location(6) @interpolate(flat) outline: vec4f, // a shape's, in the ink pass
}

@vertex
fn labelVertex(@builtin(vertex_index) vertex: u32, @builtin(instance_index) instance: u32)
    -> LabelVarying {
    let glyph = labelGlyphs[instance];
    let u = labelUniforms;
    let corner = vec2f(f32(vertex & 1u), f32(vertex >> 1u));
    let halo = select(glyph.haloWidth, 0.0, kLabelInk);
    var out: LabelVarying;
    var pixel: vec2f;
    out.extent = 0.0;
    out.shape = 0u;
    if (glyph.cell < kLabelShapeBase) {
        // Only as much of the cell as the glyph's ink, grown as far as this pass can colour.
        let box = vec4f(f32(glyph.bounds & 0xFFu), f32((glyph.bounds >> 8u) & 0xFFu),
                        f32((glyph.bounds >> 16u) & 0xFFu), f32(glyph.bounds >> 24u));
        let reach = (halo + 0.5) / glyph.scale + 2.0;
        let low = max(box.xy - reach, vec2f(0.0));
        let high = min(box.zw + reach, u.cellSize);
        let inCell = mix(low, high, corner); // atlas pixels
        pixel = glyph.origin + inCell * glyph.scale;
        out.uv = vec2f(f32(glyph.cell % u.columns), f32(glyph.cell / u.columns)) * u.cellSize + inCell;
    } else if (glyph.cell == kLabelLine) {
        let reach = glyph.scale + halo + 1.0;
        let along = glyph.end - glyph.origin;
        let extent = length(along);
        let direction = select(vec2f(1.0, 0.0), along / max(extent, 1e-6), extent > 0.0);
        let uv = mix(vec2f(-reach, -reach), vec2f(extent + reach, reach), corner);
        pixel = glyph.origin + direction * uv.x + vec2f(-direction.y, direction.x) * uv.y;
        out.uv = uv;
        out.extent = extent;
        out.shape = glyph.cell;
    } else {
        // Every pin's corners lie within 1.4 of its radius (the triangle's point).
        let reach = glyph.scale * 1.4 + halo + 1.0;
        out.uv = mix(vec2f(-reach), vec2f(reach), corner);
        pixel = glyph.origin + out.uv;
        out.shape = glyph.cell;
    }
    out.position = vec4f(pixel.x / u.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / u.viewport.y * 2.0,
                         0.0, 1.0);
    out.scale = glyph.scale;
    out.haloWidth = glyph.haloWidth;
    out.color = unpack4x8unorm(select(glyph.halo, glyph.ink, kLabelInk));
    out.outline = select(vec4f(0.0), unpack4x8unorm(glyph.bounds),
                         glyph.cell >= kLabelShapeBase && glyph.cell != kLabelLine);
    return out;
}

// How far inside a box of half-size `size` a point is: negative outside.
fn insideBox(p: vec2f, size: vec2f) -> f32 {
    let d = abs(p) - size;
    return -(length(max(d, vec2f(0.0))) + min(max(d.x, d.y), 0.0));
}

// How far inside a shape a point `p` from its centre is, in pixels (y down), a shape of radius `r`.
fn insideShape(shape: u32, p: vec2f, r: f32, extent: f32) -> f32 {
    switch shape {
        case kLabelTriangle: { // equilateral, its centroid at the centre, its point up
            let k = sqrt(3.0);
            let side = r * 1.2;
            var q = vec2f(abs(p.x) - side, -p.y + side / k);
            if (q.x + k * q.y > 0.0) {
                q = vec2f(q.x - k * q.y, -k * q.x - q.y) / 2.0;
            }
            q.x -= clamp(q.x, -2.0 * side, 0.0);
            return length(q) * sign(q.y);
        }
        case kLabelDiamond: {
            return insideBox(vec2f(p.x + p.y, p.y - p.x) * 0.70710678, vec2f(r * 0.78));
        }
        case kLabelSquare: {
            return insideBox(p, vec2f(r * 0.8));
        }
        case kLabelCircle: {
            return r - length(p);
        }
        case kLabelHexagon: { // its sides flat at top and bottom
            let k = vec3f(-0.866025404, 0.5, 0.577350269);
            let inradius = r * 0.88;
            var q = abs(p);
            q -= 2.0 * min(dot(k.xy, q), 0.0) * k.xy;
            q -= vec2f(clamp(q.x, -k.z * inradius, k.z * inradius), inradius);
            return -length(q) * sign(q.y);
        }
        case kLabelRing: {
            return r * 0.3 - abs(length(p) - r * 0.7);
        }
        default: { // a line, `r` half its width
            return r - length(vec2f(p.x - clamp(p.x, 0.0, extent), p.y));
        }
    }
}

// Coverage from the distance to the edge in pixels, over one pixel; the halo is the ink grown by
// its width. Premultiplied, to lay over the frame.
@fragment
fn labelFragment(in: LabelVarying) -> @location(0) vec4f {
    let u = labelUniforms;
    // Sampled for every quad, a shape's too: a texture is read only where control is uniform.
    let field = textureSample(labelAtlas, labelSampler, in.uv / u.atlasSize).r;
    var inside = (field - 0.5) * 2.0 * u.range * in.scale;
    if (in.shape != 0u) {
        inside = insideShape(in.shape, in.uv, in.scale, in.extent);
    }
    let halo = select(in.haloWidth, 0.0, kLabelInk);
    let coverage = saturate(inside + halo + 0.5);
    var color = in.color;
    if (kLabelInk && in.outline.a > 0.0) { // the fill inside its outline
        color = mix(in.outline, in.color, saturate(inside - 0.5 * in.haloWidth + 0.5));
    }
    let alpha = color.a * coverage;
    return vec4f(color.rgb * alpha, alpha);
}
