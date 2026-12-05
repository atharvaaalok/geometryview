// Labels: what the core lays out (render/labels.h), drawn over the composited frame: glyphs from
// the labels' glyph atlas, a signed distance field, and shapes from their exact distance. Drawn
// twice: every quad's halo, then its ink.
#include "shared/gpu_types.h"
#include <metal_stdlib>
using namespace metal;

constant bool kLabelInk [[function_constant(13)]];

constant float2 kLabelCorner[4] = {float2(0, 0), float2(1, 0), float2(0, 1), float2(1, 1)};

struct LabelVertex {
    float4 position [[position]];
    // A glyph: atlas pixels. A shape: pixels from its centre. A line: pixels along it from its
    // start, and across it.
    float2 uv;
    float scale [[flat]];
    float haloWidth [[flat]];
    float length [[flat]]; // a line's
    uint shape [[flat]];   // a LabelShape, or 0 for a glyph
    float4 color [[flat]];
    float4 outline [[flat]]; // a shape's, in the ink pass
};

vertex LabelVertex labelVertex(uint vertexId [[vertex_id]], uint instance [[instance_id]],
                               constant LabelUniforms& u [[buffer(kLabelUniforms)]],
                               const device LabelGlyph* glyphs [[buffer(kLabelGlyphs)]]) {
    const LabelGlyph glyph = glyphs[instance];
    const float2 corner = kLabelCorner[vertexId];
    const float halo = kLabelInk ? 0.0 : glyph.haloWidth;
    LabelVertex out;
    float2 pixel;
    if (glyph.cell < kLabelShapeBase) {
        // Only as much of the cell as the glyph's ink, grown as far as this pass can colour: the
        // halo, the pixel of edge, the texel the edge may lie inside and the one the filter reads.
        const float4 box = float4(glyph.bounds & 0xFF, (glyph.bounds >> 8) & 0xFF,
                                  (glyph.bounds >> 16) & 0xFF, glyph.bounds >> 24);
        const float reach = (halo + 0.5) / glyph.scale + 2.0;
        const float2 low = max(box.xy - reach, 0.0), high = min(box.zw + reach, u.cellSize);
        const float2 inCell = mix(low, high, corner); // atlas pixels
        pixel = glyph.origin + inCell * glyph.scale;
        out.uv = float2(glyph.cell % u.columns, glyph.cell / u.columns) * u.cellSize + inCell;
        out.shape = 0;
        out.length = 0.0;
    } else {
        if (glyph.cell == kLabelLine) {
            const float reach = glyph.scale + halo + 1.0;
            const float2 along = glyph.end - glyph.origin;
            const float extent = length(along);
            const float2 direction = extent > 0.0 ? along / extent : float2(1, 0);
            const float2 uv = mix(float2(-reach, -reach), float2(extent + reach, reach), corner);
            pixel = glyph.origin + direction * uv.x + float2(-direction.y, direction.x) * uv.y;
            out.uv = uv;
            out.length = extent;
        } else {
            // Every pin's corners lie within 1.4 of its radius (the triangle's point).
            const float reach = glyph.scale * 1.4 + halo + 1.0;
            out.uv = mix(float2(-reach), float2(reach), corner);
            pixel = glyph.origin + out.uv;
            out.length = 0.0;
        }
        out.shape = glyph.cell;
    }
    out.position =
        float4(pixel.x / u.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / u.viewport.y * 2.0, 0.0, 1.0);
    out.scale = glyph.scale;
    out.haloWidth = glyph.haloWidth;
    out.color = unpack_unorm4x8_to_float(kLabelInk ? glyph.ink : glyph.halo);
    out.outline = glyph.cell >= kLabelShapeBase && glyph.cell != kLabelLine
                      ? unpack_unorm4x8_to_float(glyph.bounds)
                      : float4(0.0);
    return out;
}

namespace {

// How far inside a box of half-size `size` a point is, in its units: negative outside.
float insideBox(float2 p, float2 size) {
    const float2 d = abs(p) - size;
    return -(length(max(d, 0.0)) + min(max(d.x, d.y), 0.0));
}

// How far inside a shape a point `p` from its centre is, in pixels (y down), a shape of radius `r`.
float insideShape(uint shape, float2 p, float r, float lineLength) {
    switch (shape) {
    case kLabelTriangle: { // equilateral, its centroid at the centre, its point up
        const float k = sqrt(3.0), side = r * 1.2;
        float2 q = float2(abs(p.x) - side, -p.y + side / k);
        if (q.x + k * q.y > 0.0) {
            q = float2(q.x - k * q.y, -k * q.x - q.y) / 2.0;
        }
        q.x -= clamp(q.x, -2.0 * side, 0.0);
        return length(q) * sign(q.y);
    }
    case kLabelDiamond:
        return insideBox(float2(p.x + p.y, p.y - p.x) * M_SQRT1_2_F, float2(r * 0.78));
    case kLabelSquare:
        return insideBox(p, float2(r * 0.8));
    case kLabelCircle:
        return r - length(p);
    case kLabelHexagon: { // its sides flat at top and bottom
        const float3 k = float3(-0.866025404, 0.5, 0.577350269);
        const float inradius = r * 0.88;
        float2 q = abs(p);
        q -= 2.0 * min(dot(k.xy, q), 0.0) * k.xy;
        q -= float2(clamp(q.x, -k.z * inradius, k.z * inradius), inradius);
        return -length(q) * sign(q.y);
    }
    case kLabelRing:
        return r * 0.3 - abs(length(p) - r * 0.7);
    default: // kLabelLine, `r` half its width
        return r - length(float2(p.x - clamp(p.x, 0.0, lineLength), p.y));
    }
}

} // namespace

// Coverage from the distance to the edge in pixels, over one pixel; the halo is the ink grown by
// its width. Premultiplied, to lay over the frame.
fragment float4 labelFragment(LabelVertex in [[stage_in]],
                              constant LabelUniforms& u [[buffer(kLabelUniforms)]],
                              texture2d<float> atlas [[texture(0)]]) {
    float inside;
    if (in.shape == 0) {
        constexpr sampler linear(filter::linear, address::clamp_to_edge);
        const float field = atlas.sample(linear, in.uv / u.atlasSize).r;
        inside = (field - 0.5) * 2.0 * u.range * in.scale;
    } else {
        inside = insideShape(in.shape, in.uv, in.scale, in.length);
    }
    const float halo = kLabelInk ? 0.0 : in.haloWidth;
    const float coverage = saturate(inside + halo + 0.5);
    float4 color = in.color;
    if (kLabelInk && in.outline.a > 0.0) { // the fill inside its outline
        color = mix(in.outline, in.color, saturate(inside - 0.5 * in.haloWidth + 0.5));
    }
    const float alpha = color.a * coverage;
    return float4(color.rgb * alpha, alpha);
}
