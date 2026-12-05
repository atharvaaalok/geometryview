#include "gpu/label_atlas.h"

#include "render/label_glyphs.h"

#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>

#include <cstring>

// Generated from Engine/render/label_atlas.png by Engine/CMakeLists.txt.
extern "C" const unsigned char geoLabelAtlasPng[];
extern "C" const unsigned long geoLabelAtlasPngSize;

namespace geo::gpu {

std::span<const u8> labelAtlasPng() { return {geoLabelAtlasPng, usize(geoLabelAtlasPngSize)}; }

// The rows as the PNG stores them, taken from the decoded image's own data: drawing it into a
// bitmap would run it through colour management and change the field.
bool decodeLabelAtlas(std::vector<u8>& pixels) {
    const std::span<const u8> png = labelAtlasPng();
    CFDataRef data =
        CFDataCreateWithBytesNoCopy(nullptr, png.data(), CFIndex(png.size()), kCFAllocatorNull);
    CGImageSourceRef source = CGImageSourceCreateWithData(data, nullptr);
    CGImageRef image =
        source != nullptr ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
    bool ok = image != nullptr && CGImageGetWidth(image) == render::kLabelAtlasWidth &&
              CGImageGetHeight(image) == render::kLabelAtlasHeight &&
              CGImageGetBitsPerPixel(image) == 8 && CGImageGetBitsPerComponent(image) == 8;
    CFDataRef decoded = ok ? CGDataProviderCopyData(CGImageGetDataProvider(image)) : nullptr;
    const usize rowBytes = ok ? CGImageGetBytesPerRow(image) : 0;
    ok = decoded != nullptr &&
         usize(CFDataGetLength(decoded)) >=
             rowBytes * (render::kLabelAtlasHeight - 1) + render::kLabelAtlasWidth;
    if (ok) {
        pixels.resize(usize(render::kLabelAtlasWidth) * render::kLabelAtlasHeight);
        const u8* rows = CFDataGetBytePtr(decoded);
        for (u32 y = 0; y < render::kLabelAtlasHeight; ++y) {
            std::memcpy(&pixels[usize(y) * render::kLabelAtlasWidth], rows + usize(y) * rowBytes,
                        render::kLabelAtlasWidth);
        }
    }
    for (CFTypeRef owned :
         {CFTypeRef(decoded), CFTypeRef(image), CFTypeRef(source), CFTypeRef(data)}) {
        if (owned != nullptr) {
            CFRelease(owned);
        }
    }
    return ok;
}

id<MTLTexture> makeLabelAtlas(id<MTLDevice> device) {
    std::vector<u8> pixels;
    if (!decodeLabelAtlas(pixels)) {
        return nil;
    }
    MTLTextureDescriptor* d =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
                                                           width:render::kLabelAtlasWidth
                                                          height:render::kLabelAtlasHeight
                                                       mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    d.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> texture = [device newTextureWithDescriptor:d];
    [texture
        replaceRegion:MTLRegionMake2D(0, 0, render::kLabelAtlasWidth, render::kLabelAtlasHeight)
          mipmapLevel:0
            withBytes:pixels.data()
          bytesPerRow:render::kLabelAtlasWidth];
    return texture;
}

} // namespace geo::gpu
