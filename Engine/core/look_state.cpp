#include "core/look_state.h"

#include "annotate/appearances.h"
#include "render/backend.h"
#include "render/style_data.h"

#include <algorithm>
#include <array>
#include <cstring>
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
    const render::Style& style = this->style();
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
        const bool paintsParts = appliedPaint_.size() == count && count != 0;
        const bool faded = appliedAlpha_.size() == count && count != 0;
        const bool paintsTones =
            paintsParts && std::any_of(appliedPaint_.begin(), appliedPaint_.end(), [](u32 p) {
                return (p & annotate::Applied::kPaintTone) != 0;
            });
        const u32 toneLooks = u32(looks_.looks.size());
        if (toneLooks != toneLooks_) {
            toneLooks_ = toneLooks;
            styleDirty_ = true;
        }
        const auto lookOf = [&](u8 code) {
            return u16(toneLooks + (code != 0 ? code - 1u : u32(render::kToneCount)));
        };
        if (shelled || toned || !meshPaint_.empty() || paintsParts || faded || appliedFaceTones_) {
            std::vector<u16> marked = looks_.ofOccurrence;
            if (toned || !meshPaint_.empty() || paintsTones || appliedFaceTones_) {
                // The tones' looks and the quiet one, after the scene's own.
                const render::ToneTable& table = render::toneTable(settings_.style);
                for (const std::array<u32, 3>& texels : table.tones) {
                    palette.insert(palette.end(), texels.begin(), texels.end());
                }
                palette.insert(palette.end(), table.quiet.begin(), table.quiet.end());
            }
            const auto room = [&]() { return palette.size() / 3 < render::kMaxLooks; };
            // A part made quiet takes the quiet look with a trace of its own colour: its scene
            // look's quiet twin, made when first wanted while the palette has room, else the quiet
            // look itself, as a drawing's mesh takes.
            std::vector<u16> quietOf;
            const auto quietFor = [&](u16 own) {
                if (own >= toneLooks) {
                    return lookOf(0);
                }
                if (quietOf.empty()) {
                    quietOf.assign(toneLooks, 0xFFFF);
                }
                if (quietOf[own] == 0xFFFF) {
                    quietOf[own] = lookOf(0);
                    const std::array<u32, 3>& quiet = render::toneTable(settings_.style).quiet;
                    const usize at = usize(own) * 3;
                    const std::array<u32, 3> twin = render::quietTexels(
                        style, quiet, {palette[at], palette[at + 1], palette[at + 2]});
                    if (twin != quiet && room()) {
                        quietOf[own] = u16(palette.size() / 3);
                        palette.insert(palette.end(), twin.begin(), twin.end());
                    }
                }
                return quietOf[own];
            };
            if (toned) {
                for (usize o = 0; o < count; ++o) {
                    marked[o] =
                        tones_[o] != 0 ? lookOf(tones_[o]) : quietFor(looks_.ofOccurrence[o]);
                }
            }
            // An extension's paint, then its opacity, over the scene's looks and the kit's tones.
            // Each colour is a look of its own, and so is each look made fainter: its first texel
            // carries the opacity in its alpha, which the ghost pass reads, the part ghosted in the
            // state copy. Past the palette's room, a colour or a fainter look is left out.
            std::unordered_map<u32, u16> ofColor;
            std::unordered_map<u32, u16> ofFaded;
            const auto painted = [&](u32 paint, u16 otherwise, u16 own) {
                if ((paint & annotate::Applied::kPaintTone) != 0) {
                    const u8 code = u8(paint & kFaceToneCodes);
                    return code != 0 ? lookOf(code) : quietFor(own);
                }
                if ((paint & annotate::Applied::kPaintColor) == 0) {
                    return otherwise;
                }
                const u32 rgb = paint & 0x00FFFFFFu;
                auto found = ofColor.find(rgb);
                if (found == ofColor.end() && room()) {
                    const std::array<u32, 3> texels = render::ownTexels(style, rgb);
                    found = ofColor.emplace(rgb, u16(palette.size() / 3)).first;
                    palette.insert(palette.end(), texels.begin(), texels.end());
                }
                return found != ofColor.end() ? found->second : otherwise;
            };
            const auto fainter = [&](u16 look, u8 alpha) {
                if (alpha == 0 || alpha == 255) {
                    return look;
                }
                const u32 key = u32(look) << 8 | alpha;
                auto found = ofFaded.find(key);
                if (found == ofFaded.end() && room()) {
                    const usize from = usize(look) * 3;
                    const std::array<u32, 3> texels = {(palette[from] & 0x00FFFFFFu) | u32(alpha)
                                                                                           << 24,
                                                       palette[from + 1], palette[from + 2]};
                    found = ofFaded.emplace(key, u16(palette.size() / 3)).first;
                    palette.insert(palette.end(), texels.begin(), texels.end());
                }
                return found != ofFaded.end() ? found->second : look;
            };
            if (paintsParts) {
                for (usize o = 0; o < count; ++o) {
                    marked[o] = painted(appliedPaint_[o], marked[o], looks_.ofOccurrence[o]);
                }
            }
            if (faded) {
                for (usize o = 0; o < count; ++o) {
                    marked[o] = fainter(marked[o], appliedAlpha_[o]);
                }
            }
            if (shelled) {
                for (usize o = 0; o < count; ++o) {
                    marked[o] = u16(marked[o] | (shells_[o] != 0 ? kLookShell : 0));
                }
            }
            // The meshes', after the scene's occurrences: a tone, the quiet look, or a drawing's
            // own colour, perhaps fainter; or a field's look, at the mesh's opacity.
            struct FieldPlace {
                u16 look;
                u32 field;
            };
            std::vector<FieldPlace> fieldLooks;
            std::unordered_map<u32, u16> ofField;
            for (usize m = 0; m < meshPaint_.size(); ++m) {
                const u8 alpha = m < meshAlpha_.size() ? meshAlpha_[m] : 255;
                const u32 f = m < meshFields_.ofOccurrence.size() ? meshFields_.ofOccurrence[m]
                                                                  : MeshFields::kNone;
                if (f != MeshFields::kNone && f < meshFields_.fields.size()) {
                    const u32 key = f << 8 | alpha;
                    auto found = ofField.find(key);
                    if (found == ofField.end() && room()) {
                        // Its first texel the map's middle, as a cap or a lost value shows it.
                        const render::ColourMap& map = meshFields_.fields[f].map;
                        const u32 middle = render::colourAt(map, 0.5f) & 0x00FFFFFFu;
                        const std::array<u32, 3> texels = render::ownTexels(style, middle);
                        found = ofField.emplace(key, u16(palette.size() / 3)).first;
                        fieldLooks.push_back({found->second, f});
                        palette.insert(palette.end(),
                                       {(texels[0] & 0x00FFFFFFu) | u32(alpha) << 24, 0u, 0u});
                    }
                    if (found != ofField.end()) {
                        marked.push_back(found->second);
                        continue;
                    }
                }
                marked.push_back(fainter(painted(meshPaint_[m], lookOf(0), u16(toneLooks)), alpha));
            }
            // Past the looks: each map's colours once, then each field's values.
            std::vector<u32> rowOf(meshFields_.fields.size(), 0), baseOf(rowOf.size(), 0);
            std::vector<std::pair<const render::ColourMap*, u32>> rows;
            for (const FieldPlace& place : fieldLooks) {
                if (baseOf[place.field] != 0) {
                    continue;
                }
                const FieldLook& field = meshFields_.fields[place.field];
                const auto same = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
                    return *row.first == field.map;
                });
                if (same != rows.end()) {
                    rowOf[place.field] = same->second;
                } else {
                    rowOf[place.field] = u32(palette.size());
                    rows.push_back({&field.map, u32(palette.size())});
                    palette.insert(palette.end(), field.map.begin(), field.map.end());
                }
                baseOf[place.field] = u32(palette.size());
                const usize at = palette.size();
                palette.resize(at + field.along.size());
                std::memcpy(palette.data() + at, field.along.data(),
                            field.along.size() * sizeof(float));
            }
            for (const FieldPlace& place : fieldLooks) {
                palette[usize(place.look) * 3 + 1] = baseOf[place.field];
                palette[usize(place.look) * 3 + 2] = rowOf[place.field];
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
    return render::swatchColors(style(), looks_);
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

namespace {
GeoSheet sheetOf(const geo::render::Style& s) {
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
} // namespace

GeoSheet geo_style_sheet(GeoStyle style) {
    return sheetOf(styleOf(style));
}

bool geo_style_read(const char* json, size_t length, GeoStyleFacts* facts, char* error,
                    size_t error_length) {
    std::string why;
    const std::optional<geo::render::StyleData> data = geo::render::parseStyle(
        json != nullptr ? std::string_view(json, length) : std::string_view(), why);
    if (!data) {
        if (error != nullptr && error_length > 0) {
            const size_t n = std::min(why.size(), error_length - 1);
            std::memcpy(error, why.data(), n);
            error[n] = '\0';
        }
        return false;
    }
    if (facts != nullptr) {
        facts->base = GeoStyle(data->style.name);
        facts->on_dark = data->style.dark;
        facts->casts_shadow = data->style.shadow.on;
        facts->color_modes = data->style.colorModes;
        facts->grain = data->style.sheet.grain;
        facts->wobble = data->style.wobble;
        facts->sheet = sheetOf(data->style);
    }
    return true;
}
