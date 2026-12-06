#include "core/look_state.h"

#include "annotate/appearances.h"
#include "render/backend.h"

#include <algorithm>
#include <array>
#include <unordered_map>

namespace geo::engine {

render::LookSettings lookSettings(const GeoLook& look) {
    render::LookSettings s;
    s.style = render::StyleName(std::min<u32>(u32(look.style), render::kStyleCount - 1));
    s.colorMode = render::ColorMode(std::min<u32>(u32(look.color_mode), u32(GeoColorFile)));
    s.ghostStyle = std::clamp<u32>(u32(look.ghost_style), kGhostShell, kGhostBoth);
    s.shadow = look.cast_shadow;
    s.grain = std::clamp(look.grain, 0.0f, 1.0f);
    s.wobble = std::clamp(look.wobble, 0.0f, 7.0f);
    return s;
}

void LookState::set(const render::LookSettings& settings) {
    if (settings.colorMode != settings_.colorMode) {
        looksDirty_ = true;
    }
    if (settings.style != settings_.style) {
        paletteDirty_ = true;
        swatchesDirty_ = true;
    }
    settings_ = settings;
    styleDirty_ = true;
}

void LookState::setRaster(const render::Raster& raster) {
    if (raster != raster_) {
        raster_ = raster;
        styleDirty_ = true;
    }
}

void LookState::apply(render::Backend& renderer, const scene::Scene& scene) {
    const render::Style& style = render::styleNamed(settings_.style);
    if (looksDirty_) {
        looks_ = render::assignLooks(scene, settings_.colorMode, firstColors_);
        looksDirty_ = false;
        paletteDirty_ = true;
        swatchesDirty_ = true;
    }
    if (paletteDirty_) {
        std::vector<u32> palette = render::paletteTexels(style, looks_.looks);
        const usize count = looks_.ofOccurrence.size();
        const bool shelled = shells_.size() == count;
        const bool toned = tones_.size() == count && count != 0;
        const bool painted = appliedPaint_.size() == count && count != 0;
        const bool faded = appliedAlpha_.size() == count && count != 0;
        const bool paintsTones =
            painted && std::any_of(appliedPaint_.begin(), appliedPaint_.end(),
                                   [](u32 p) { return (p & annotate::Applied::kPaintTone) != 0; });
        const u32 toneLooks = u32(looks_.looks.size());
        if (toneLooks != toneLooks_) {
            toneLooks_ = toneLooks;
            styleDirty_ = true;
        }
        const auto lookOf = [&](u8 code) {
            return u16(toneLooks + (code != 0 ? code - 1u : u32(render::kToneCount)));
        };
        if (shelled || toned || !meshTones_.empty() || painted || faded || appliedFaceTones_) {
            std::vector<u16> marked = looks_.ofOccurrence;
            if (toned || !meshTones_.empty() || paintsTones || appliedFaceTones_) {
                // The tones' looks and the quiet one, after the scene's own.
                const render::ToneTable& table = render::toneTable(settings_.style);
                for (const std::array<u32, 3>& texels : table.tones) {
                    palette.insert(palette.end(), texels.begin(), texels.end());
                }
                palette.insert(palette.end(), table.quiet.begin(), table.quiet.end());
            }
            if (toned) {
                for (usize o = 0; o < count; ++o) {
                    marked[o] = lookOf(tones_[o]);
                }
            }
            // An extension's paint, then its opacity, over the scene's looks and the kit's tones.
            // Past the palette's room, a colour or a fainter look is left out.
            const auto room = [&]() { return palette.size() / 3 < render::kMaxLooks; };
            if (painted) {
                std::unordered_map<u32, u16> ofColor;
                for (usize o = 0; o < count; ++o) {
                    const u32 paint = appliedPaint_[o];
                    if ((paint & annotate::Applied::kPaintTone) != 0) {
                        marked[o] = lookOf(u8(paint & kFaceToneCodes));
                    } else if ((paint & annotate::Applied::kPaintColor) != 0) {
                        const u32 rgb = paint & 0x00FFFFFFu;
                        auto found = ofColor.find(rgb);
                        if (found == ofColor.end() && room()) {
                            const std::array<u32, 3> texels = render::ownTexels(style, rgb);
                            found = ofColor.emplace(rgb, u16(palette.size() / 3)).first;
                            palette.insert(palette.end(), texels.begin(), texels.end());
                        }
                        if (found != ofColor.end()) {
                            marked[o] = found->second;
                        }
                    }
                }
            }
            if (faded) {
                // The look's first texel carries the opacity in its alpha, which the ghost pass
                // reads; the part is ghosted in the state copy.
                std::unordered_map<u32, u16> ofFaded;
                for (usize o = 0; o < count; ++o) {
                    const u8 alpha = appliedAlpha_[o];
                    if (alpha == 0 || alpha == 255) {
                        continue;
                    }
                    const u32 key = u32(marked[o]) << 8 | alpha;
                    auto found = ofFaded.find(key);
                    if (found == ofFaded.end() && room()) {
                        const usize from = usize(marked[o]) * 3;
                        const std::array<u32, 3> texels = {(palette[from] & 0x00FFFFFFu) |
                                                               u32(alpha) << 24,
                                                           palette[from + 1], palette[from + 2]};
                        found = ofFaded.emplace(key, u16(palette.size() / 3)).first;
                        palette.insert(palette.end(), texels.begin(), texels.end());
                    }
                    if (found != ofFaded.end()) {
                        marked[o] = found->second;
                    }
                }
            }
            if (shelled) {
                for (usize o = 0; o < count; ++o) {
                    marked[o] = u16(marked[o] | (shells_[o] != 0 ? kLookShell : 0));
                }
            }
            for (const u8 code : meshTones_) {
                marked.push_back(lookOf(code));
            }
            renderer.syncLooks(marked, palette);
        } else {
            renderer.syncLooks(looks_.ofOccurrence, palette);
        }
        paletteDirty_ = false;
    }
    if (styleDirty_) {
        StyleUniforms uniforms = render::makeStyleUniforms(style, settings_, raster_);
        uniforms.toneLooks = toneLooks_;
        renderer.setStyle(uniforms, style.physical);
        styleDirty_ = false;
    }
}

std::vector<u32> LookState::takeSwatches() {
    swatchesDirty_ = false;
    return render::swatchColors(render::styleNamed(settings_.style), looks_);
}

} // namespace geo::engine

// The public defaults, here so every platform shares them.
GeoLook geo_default_look(void) {
    return {GeoStyleIllustration, GeoColorParts, GeoGhostShell, true, 1.0f, 0.0f};
}

namespace {
const geo::render::Style& styleOf(GeoStyle style) {
    return geo::render::styleNamed(geo::render::StyleName(
        std::min<geo::u32>(geo::u32(style), geo::render::kStyleCount - 1)));
}
} // namespace

bool geo_style_casts_shadow(GeoStyle style) {
    return styleOf(style).shadow.on;
}

bool geo_style_on_dark(GeoStyle style) {
    return styleOf(style).dark;
}

GeoSheet geo_style_sheet(GeoStyle style) {
    const geo::render::Style& s = styleOf(style);
    // The grain's tint is derived where the shaders get it.
    const StyleUniforms u = geo::render::makeStyleUniforms(s, {}, 1.0f);
    const auto copy = [](geo::render::Rgb c, float* out) {
        out[0] = c.x;
        out[1] = c.y;
        out[2] = c.z;
    };
    GeoSheet sheet{};
    copy(s.sheet.top, sheet.top);
    copy(s.sheet.bottom, sheet.bottom);
    sheet.vignette = s.sheet.vignette;
    copy(s.sheet.gridColor, sheet.grid);
    sheet.grid_alpha = s.sheet.gridAlpha;
    sheet.grid_pitch = s.sheet.gridPitch;
    copy(u.grainTint, sheet.grain_tint);
    sheet.grain = s.sheet.grain;
    copy(s.ink.color, sheet.ink);
    sheet.on_dark = s.dark;
    return sheet;
}
