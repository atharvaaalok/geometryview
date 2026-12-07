// The look the user chose, and what of it the renderer has yet to hear about.
#pragma once

#include "core/fields.h"
#include "engine.h"
#include "render/looks.h"
#include "render/style.h"
#include "scene/scene.h"

#include <optional>
#include <vector>

namespace geo::render {
class Backend;
}

namespace geo::engine {

/// The settings a public look stands for, with out-of-range values brought into range.
render::LookSettings lookSettings(const GeoLook& look);

class LookState {
public:
    void set(const render::LookSettings& settings);
    void setRaster(const render::Raster& raster);
    /// Occurrences were added or removed, so every body's look must be decided again, and which
    /// are shell.
    void sceneChanged() {
        looksDirty_ = true;
        shells_.clear();
    }

    /// Where each document's colours start in the cycle, indexed by document; a document without
    /// one counts on from the documents before it.
    void setFirstColors(std::vector<std::optional<u32>> firstColors) {
        if (firstColors != firstColors_) {
            firstColors_ = std::move(firstColors);
            looksDirty_ = true;
        }
    }

    /// Marks which occurrences are the see-through shell, one flag each in global order.
    void setShells(std::vector<u8> shells) {
        shells_ = std::move(shells);
        paletteDirty_ = true;
    }
    bool hasShells() const { return !shells_.empty(); }

    /// Annotation tones, a code per occurrence in global order (annotate::toneCode), or none.
    /// While any are set, each toned occurrence takes its tone's look and the rest the quiet one;
    /// the palette gains the tones' looks only then.
    void setTones(std::vector<u8> tones) {
        if (tones != tones_) {
            tones_ = std::move(tones);
            paletteDirty_ = true;
        }
    }
    /// The looks of annotation meshes, drawn after the scene's occurrences: a paint each, as
    /// annotate::Applied has it, a tone or a drawing's colour, or 0 for the quiet look; and an
    /// alpha each, 255 for opaque, or none for all opaque. Their looks follow the scene's own, and
    /// the palette gains the tones' looks while there are any.
    void setMeshLooks(std::vector<u32> paint, std::vector<u8> alpha) {
        if (paint != meshPaint_ || alpha != meshAlpha_) {
            meshPaint_ = std::move(paint);
            meshAlpha_ = std::move(alpha);
            paletteDirty_ = true;
        }
    }
    /// The meshes' fields, which take the place of their paint. Each is a look of its own, whose
    /// second texel is where its values start in the palette and whose third is where its map's
    /// colours do; the maps and the values follow every look. Its occurrences are to carry
    /// kStateField, and none other.
    void setMeshFields(MeshFields fields) {
        if (!fields.empty() || !meshFields_.empty()) {
            meshFields_ = std::move(fields);
            paletteDirty_ = true;
        }
    }
    /// What extensions give the parts (annotate::Applied): a paint per occurrence, a colour or a
    /// tone, and an alpha per occurrence, 255 for opaque; each empty for none. `faceTones` says
    /// some face is given a tone, whose look the palette must hold. Each colour, and each look
    /// made fainter, is a look of its own, after the tones'.
    void setApplied(std::vector<u32> paint, std::vector<u8> alpha, bool faceTones) {
        if (paint != appliedPaint_ || alpha != appliedAlpha_ || faceTones != appliedFaceTones_) {
            appliedPaint_ = std::move(paint);
            appliedAlpha_ = std::move(alpha);
            appliedFaceTones_ = faceTones;
            paletteDirty_ = true;
        }
    }
    /// Which occurrences are the shell, one flag each in global order; empty until classified.
    const std::vector<u8>& shells() const { return shells_; }

    /// Uploads whatever changed since the last call, which is nothing on most frames.
    void apply(render::Backend& renderer, const scene::Scene& scene);

    const render::LookSettings& settings() const { return settings_; }

    /// A style from an extension, in place of the settings' own, or none (style_data.h).
    void setCustom(std::optional<render::Style> custom) {
        if (!custom && !custom_) {
            return;
        }
        custom_ = std::move(custom);
        paletteDirty_ = true;
        swatchesDirty_ = true;
        styleDirty_ = true;
    }
    /// The style frames are drawn in: an extension's, where one is set, else the settings'.
    const render::Style& style() const {
        return custom_ ? *custom_ : render::styleNamed(settings_.style);
    }

    /// Whether the swatch colours changed since they were last taken.
    bool swatchesChanged() const { return swatchesDirty_; }
    /// Each occurrence's swatch colour, RGBA8 in global order, as of the last apply.
    std::vector<u32> takeSwatches();

private:
    render::LookSettings settings_;
    std::optional<render::Style> custom_;
    render::LookAssignment looks_;
    std::vector<u8> shells_;
    std::vector<u8> tones_;
    std::vector<u32> meshPaint_;
    std::vector<u8> meshAlpha_;
    MeshFields meshFields_;
    std::vector<u32> appliedPaint_;
    std::vector<u8> appliedAlpha_;
    bool appliedFaceTones_ = false;
    u32 toneLooks_ = 0; // where the tones' looks start in the palette
    std::vector<std::optional<u32>> firstColors_;
    render::Raster raster_;
    bool looksDirty_ = true;
    bool paletteDirty_ = true;
    bool styleDirty_ = true;
    bool swatchesDirty_ = true;
};

} // namespace geo::engine
