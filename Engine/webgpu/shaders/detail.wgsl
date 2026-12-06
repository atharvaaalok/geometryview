// A focused item's detail view (ADR 0022 #7): its finished frame, copied pixel for pixel into its
// square of the view, after the composite and before the labels. Metal's is in overlay.metal.

struct DetailUniforms {
    rect: vec4<f32>, // left, top, right, bottom, whole pixels
    viewport: vec2<f32>,
    pad: vec2<f32>,
}

@group(1) @binding(0) var<uniform> detail: DetailUniforms;
@group(1) @binding(2) var detailView: texture_2d<f32>;

@vertex
fn detailVertex(@builtin(vertex_index) index: u32) -> @builtin(position) vec4<f32> {
    let corner = vec2<f32>(f32(index & 1u), f32(index >> 1u));
    let pixel = mix(detail.rect.xy, detail.rect.zw, corner);
    return vec4<f32>(pixel.x / detail.viewport.x * 2.0 - 1.0,
                     1.0 - pixel.y / detail.viewport.y * 2.0, 0.0, 1.0);
}

@fragment
fn detailFragment(@builtin(position) position: vec4<f32>) -> @location(0) vec4<f32> {
    return textureLoad(detailView, vec2<i32>(position.xy - detail.rect.xy), 0);
}
