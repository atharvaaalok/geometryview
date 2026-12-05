// Labels: the text the core lays out (render/labels.h), drawn over the composited frame in its
// pass from the labels' atlas, a signed distance field. Twice: every glyph's halo, then its ink.
// As Engine/shaders/labels.metal; a module of its own, with no common source.

struct LabelGlyph {
    origin: vec2f, // the cell's top left, pixels
    scale: f32,    // pixels to an atlas pixel
    cell: u32,
    ink: u32,      // RGBA8, red in the low byte
    halo: u32,
    bounds: u32,   // the ink's in the cell: left, top, right, bottom a byte each
    pad: u32,
}

struct LabelUniforms {
    viewport: vec2f,
    atlasSize: vec2f,
    cellSize: vec2f,
    range: f32,
    haloWidth: f32, // atlas pixels
    columns: u32,
    glyphCount: u32,
    pad0: u32,
    pad1: u32,
}

@group(1) @binding(0) var<uniform> labelUniforms: LabelUniforms;
@group(1) @binding(1) var<storage, read> labelGlyphs: array<LabelGlyph>;
@group(1) @binding(2) var labelAtlas: texture_2d<f32>;
@group(1) @binding(3) var labelSampler: sampler;

override kLabelInk: bool = false;

struct LabelVarying {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f, // atlas pixels
    @location(1) @interpolate(flat) scale: f32,
    @location(2) @interpolate(flat) color: vec4f,
}

@vertex
fn labelVertex(@builtin(vertex_index) vertex: u32, @builtin(instance_index) instance: u32)
    -> LabelVarying {
    let glyph = labelGlyphs[instance];
    let u = labelUniforms;
    let corner = vec2f(f32(vertex & 1u), f32(vertex >> 1u));
    // Only as much of the cell as the glyph's ink, grown as far as this pass can colour.
    let box = vec4f(f32(glyph.bounds & 0xFFu), f32((glyph.bounds >> 8u) & 0xFFu),
                    f32((glyph.bounds >> 16u) & 0xFFu), f32(glyph.bounds >> 24u));
    let reach = select(u.haloWidth, 0.0, kLabelInk) + 0.5 / glyph.scale + 2.0;
    let low = max(box.xy - reach, vec2f(0.0));
    let high = min(box.zw + reach, u.cellSize);
    let inCell = mix(low, high, corner); // atlas pixels
    let pixel = glyph.origin + inCell * glyph.scale;
    var out: LabelVarying;
    out.position = vec4f(pixel.x / u.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / u.viewport.y * 2.0,
                         0.0, 1.0);
    out.uv = vec2f(f32(glyph.cell % u.columns), f32(glyph.cell / u.columns)) * u.cellSize + inCell;
    out.scale = glyph.scale;
    out.color = unpack4x8unorm(select(glyph.halo, glyph.ink, kLabelInk));
    return out;
}

// Coverage from the distance to the glyph's edge in pixels, over one pixel; the halo is the glyph
// grown by its width. Premultiplied, to lay over the frame.
@fragment
fn labelFragment(in: LabelVarying) -> @location(0) vec4f {
    let u = labelUniforms;
    let field = textureSample(labelAtlas, labelSampler, in.uv / u.atlasSize).r;
    let distance = (field - 0.5) * 2.0 * u.range * in.scale;
    let halo = select(u.haloWidth * in.scale, 0.0, kLabelInk);
    let coverage = saturate(distance + halo + 0.5);
    let alpha = in.color.a * coverage;
    return vec4f(in.color.rgb * alpha, alpha);
}
