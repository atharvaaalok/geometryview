// The labels' glyph atlas on the Mac: label_atlas.png, built into the engine, read the first time a
// label is drawn.
#pragma once

#include "base/types.h"

#include <span>
#include <vector>

namespace geo::gpu {

/// The atlas's PNG, as built into the engine.
std::span<const u8> labelAtlasPng();

/// Decodes the atlas: kLabelAtlasWidth by kLabelAtlasHeight bytes, its field as stored. False if
/// the PNG is not the atlas label_glyphs.h describes.
bool decodeLabelAtlas(std::vector<u8>& pixels);

} // namespace geo::gpu

#ifdef __OBJC__
#import <Metal/Metal.h>

namespace geo::gpu {

/// The atlas as a texture to sample, or nil if it could not be read.
id<MTLTexture> makeLabelAtlas(id<MTLDevice> device);

} // namespace geo::gpu
#endif
