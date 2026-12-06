// Render targets for one viewport size. Everything multisampled is memoryless, so it lives only in
// tile memory and costs no memory at all. What later passes or the CPU read is single-sampled.
#pragma once

#ifdef __OBJC__
#import <Metal/Metal.h>

#include "base/types.h"
#include "gpu/gpu_context.h"

#include <vector>

namespace geo::gpu {

inline constexpr NSUInteger kSampleCount = 4;

// The main pass's attachments, which every pipeline drawn in it must declare alike.
inline constexpr MTLPixelFormat kColorFormat = MTLPixelFormatBGRA8Unorm;
inline constexpr MTLPixelFormat kIdFormat = MTLPixelFormatR32Uint;
inline constexpr MTLPixelFormat kDepthCopyFormat = MTLPixelFormatR32Float;
inline constexpr MTLPixelFormat kInkFormat = MTLPixelFormatRGBA8Unorm;
inline constexpr MTLPixelFormat kTagFormat = MTLPixelFormatRG8Uint;
// A section's counts of the closed surfaces behind the cut: the parts' in the low byte, annotation
// meshes' in the high one.
inline constexpr MTLPixelFormat kParityFormat = MTLPixelFormatR16Uint;
inline constexpr MTLPixelFormat kShadowFormat = MTLPixelFormatR8Unorm;
inline constexpr MTLPixelFormat kDepthFormat = MTLPixelFormatDepth32Float_Stencil8;

struct Targets {
    u32 width = 0, height = 0;
    id<MTLTexture> colorMsaa, idMsaa, depthCopyMsaa, inkMsaa, tagsMsaa, parityMsaa, depthMsaa;
    id<MTLTexture> tags;           // sample 0 of the tags, for outlines
    id<MTLTexture> occlusion;      // ambient occlusion, at half resolution
    id<MTLTexture> shadowMask;     // where the cast shadow falls, at half resolution
    id<MTLTexture> offscreenColor; // for renderOffscreen

    // Sample 0 of the ID and depth, in linear memory the CPU reads directly, so hover and pivots
    // need no GPU round trip.
    id<MTLBuffer> pickIdBuffer, pickDepthBuffer;
    id<MTLTexture> pickIds, pickDepths;
    NSUInteger pickIdRowBytes = 0, pickDepthRowBytes = 0;

    /// Allocates targets for a size, in pixels, replacing these in residency.
    void resize(const GpuContext& context, u32 newWidth, u32 newHeight);
    /// Lets go of them all, once no frame reads them.
    void release(const GpuContext& context);

    /// The main pass, built once per size. Each frame only changes the resolve target, so a frame
    /// allocates nothing.
    MTL4RenderPassDescriptor* mainPass(id<MTLTexture> resolveTarget);

    /// The shadow pass, drawing the shadow mask.
    MTL4RenderPassDescriptor* shadowPass();

    /// The composite pass, drawing over the main pass's result in `target`.
    MTL4RenderPassDescriptor* compositePass(id<MTLTexture> target);

private:
    std::vector<id<MTLAllocation>> resident() const;
    MTL4RenderPassDescriptor* mainPass_ = nil;
    MTL4RenderPassDescriptor* compositePass_ = nil;
    MTL4RenderPassDescriptor* shadowPass_ = nil;
};

} // namespace geo::gpu
#endif
