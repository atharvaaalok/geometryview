// The kit in pictures (`gcli render --annotations`, the MCP tools' pictures, the goldens), where
// no hook is asked: what a file with an annotation layer shows, focused as the live view focuses,
// for the core to draw. The same decisions as kit/kit.h makes live, made once.
#pragma once

#include "annotate/appearance.h"
#include "annotate/hooks.h"
#include "annotate/marks.h"
#include "engine.h"
#include "kit/layer_set.h"
#include "kit/names.h"
#include "math/geometry.h"
#include "nav/camera.h"
#include "render/view.h"
#include "scene/scene.h"

#include <optional>
#include <string>
#include <string_view>

namespace geo::kit {

class Picture {
public:
    Picture() = default;
    Picture(const Picture&) = delete; // it points into its own layers
    Picture& operator=(const Picture&) = delete;

    /// Reads `layer` for the file in `scene`, which is taken to be the file it was made for, and
    /// focuses its item `focus`, if not empty, at its place `place`, from 1 (0 for the whole
    /// item), with the rest in `context`. False, with the reason, for an item or place the layer
    /// doesn't have.
    bool make(std::string_view layer, const scene::Scene& scene, std::string_view focus, u32 place,
              GeoFocusContext context, bool drawsMeshes, std::string& error);

    /// The layer's report, as JSON, or "null" for a document that is not a layer.
    const std::string& report() const { return report_; }
    annotate::Composed composed;
    annotate::Presentation shown;
    annotate::DrawingFocus drawing;
    annotate::Marks marks;
    /// What a focus fits in view: the item's box, its place's, or a placement of a part it names.
    std::optional<Aabb> focusBox;

    bool focused() const { return item_ != nullptr; }
    /// Turns `camera` to look at the focus as the item or its place says, if it does.
    void look(nav::Camera& camera) const;
    /// The focus's own section; empty for none.
    render::Section section() const;
    /// The close view the focus gives, if any.
    std::optional<annotate::DetailView> detail() const;

private:
    LayerSet layers_;
    std::string report_ = "null";
    const Item* item_ = nullptr;
    const Place* place_ = nullptr;
    bool placement_ = false; // the focus box is a placement of a part, seen as the view looks
};

} // namespace geo::kit
