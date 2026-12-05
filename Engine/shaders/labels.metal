// Labels: the text the core lays out (render/labels.h), drawn over the composited frame from the
// labels' glyph atlas, a signed distance field. Drawn twice: every glyph's halo, then its ink.
#include "shared/gpu_types.h"
#include <metal_stdlib>
using namespace metal;

constant bool kLabelInk [[function_constant(13)]];

constant float2 kLabelCorner[4] = {float2(0, 0), float2(1, 0), float2(0, 1), float2(1, 1)};

struct LabelVertex {
    float4 position [[position]];
    float2 uv; // atlas pixels
    float scale [[flat]];
    float4 color [[flat]];
};

vertex LabelVertex labelVertex(uint vertexId [[vertex_id]], uint instance [[instance_id]],
                               constant LabelUniforms& u [[buffer(kLabelUniforms)]],
                               const device LabelGlyph* glyphs [[buffer(kLabelGlyphs)]]) {
    const LabelGlyph glyph = glyphs[instance];
    // Only as much of the cell as the glyph's ink, grown as far as this pass can colour: the
    // halo, the pixel of edge, the texel the edge may lie inside and the one the filter reads.
    const float4 box = float4(glyph.bounds & 0xFF, (glyph.bounds >> 8) & 0xFF,
                              (glyph.bounds >> 16) & 0xFF, glyph.bounds >> 24);
    const float reach = (kLabelInk ? 0.0 : u.haloWidth) + 0.5 / glyph.scale + 2.0;
    const float2 low = max(box.xy - reach, 0.0), high = min(box.zw + reach, u.cellSize);
    const float2 inCell = mix(low, high, kLabelCorner[vertexId]); // atlas pixels
    const float2 pixel = glyph.origin + inCell * glyph.scale;
    LabelVertex out;
    out.position =
        float4(pixel.x / u.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / u.viewport.y * 2.0, 0.0, 1.0);
    out.uv = float2(glyph.cell % u.columns, glyph.cell / u.columns) * u.cellSize + inCell;
    out.scale = glyph.scale;
    out.color = unpack_unorm4x8_to_float(kLabelInk ? glyph.ink : glyph.halo);
    return out;
}

// Coverage from the distance to the glyph's edge in pixels, over one pixel; the halo is the glyph
// grown by its width. Premultiplied, to lay over the frame.
fragment float4 labelFragment(LabelVertex in [[stage_in]],
                              constant LabelUniforms& u [[buffer(kLabelUniforms)]],
                              texture2d<float> atlas [[texture(0)]]) {
    constexpr sampler linear(filter::linear, address::clamp_to_edge);
    const float field = atlas.sample(linear, in.uv / u.atlasSize).r;
    const float distance = (field - 0.5) * 2.0 * u.range * in.scale;
    const float halo = kLabelInk ? 0.0 : u.haloWidth * in.scale;
    const float coverage = saturate(distance + halo + 0.5);
    const float alpha = in.color.a * coverage;
    return float4(in.color.rgb * alpha, alpha);
}
