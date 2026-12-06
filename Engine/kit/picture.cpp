#include "kit/picture.h"

#include "base/fmt.h"
#include "kit/emphasis.h"
#include "kit/focus.h"
#include "kit/marks.h"
#include "shaders/shared/gpu_types.h"

namespace geo::kit {

bool Picture::make(std::string_view layer, const scene::Scene& scene, std::string_view focusId,
                   u32 place, GeoFocusContext context, bool drawsMeshes, std::string& error) {
    layers_.setMeshesDrawn(drawsMeshes);
    // The file's name isn't known, so the layer is taken to be for it.
    const std::vector<annotate::OpenFile> files{{{}, true}};
    const std::optional<LayerSet::Reported> reported = layers_.set(layer, files, scene);
    report_ = reported ? reported->json : "null";
    const bool focusing = !focusId.empty();
    std::optional<Focus> focus;
    for (usize l = 0; focusing && l < layers_.layers().size(); ++l) {
        const std::vector<Item>& items = layers_.layers()[l].layer.items;
        for (u32 i = 0; i < items.size() && !focus; ++i) {
            if (items[i].id == focusId) {
                focus = Focus{l, i};
                item_ = &items[i];
            }
        }
    }
    if (focusing && !focus) {
        error = fmt("The annotation layer has no item {}.", focusId);
        return false;
    }
    if (place > 0 && !focusing) {
        error = "A place needs a focus.";
        return false;
    }
    std::optional<Aabb> placementBox; // a placement of a part it names, if one is asked for
    if (focus && place > 0) {
        if (place <= item_->places.size()) {
            place_ = &item_->places[place - 1];
            focus->place = i32(place - 1);
        } else if (item_->places.empty()) {
            const LayerSet::Shown& layerShown = layers_.layers()[focus->layer];
            const std::vector<u32> nodes = placementNodes(layerShown, focus->item, scene);
            if (place <= nodes.size()) {
                placementBox = nodeBox(scene, layerShown.document, nodes[place - 1]);
            }
        }
        if (place_ == nullptr && !placementBox) {
            error = fmt("The item {} has no place {}.", focusId, place);
            return false;
        }
    }
    composed = compose(layers_, scene, focus ? &*focus : nullptr);
    marks = buildMarks(layers_, scene);
    std::optional<Aabb> marked;
    if (const std::optional<u32> mark =
            focus ? marks.find(u32(focus->layer), focus->item) : std::nullopt) {
        marked = marks.items[*mark].bounds;
        drawing.markFocus = *mark + 1;
    } else if (focus) {
        drawing.markFocus = kMarkFocusElsewhere; // focused, with no marks: the rest are all aside
    }
    if (placementBox) {
        focusBox = placementBox;
        placement_ = true;
    } else if (item_ != nullptr) {
        focusBox = kit::focusBox(*item_, scene, composed, place_ ? std::nullopt : marked, place_);
    }
    shown = {.focused = item_ != nullptr,
             .context = annotate::Context(context),
             .reveal = item_ == nullptr || item_->reveal};
    // As the view shows them: by their items' disclosure, and in the context beside a focus.
    const bool quiet = context == GeoFocusQuiet;
    drawing.meshContext = u8(item_ == nullptr || quiet  ? 0
                             : context == GeoFocusGlass ? kStateGhost
                                                        : kStateHidden);
    drawing.quietMeshes = item_ != nullptr && quiet;
    return true;
}

void Picture::look(nav::Camera& camera) const {
    if (focusBox && !placement_) {
        lookFrom(*item_, *focusBox, camera, place_);
    }
}

render::Section Picture::section() const {
    return item_ != nullptr ? focusSection(*item_, place_) : render::Section{};
}

std::optional<annotate::DetailView> Picture::detail() const {
    if (item_ == nullptr) {
        return std::nullopt;
    }
    return place_ != nullptr && place_->view.detail ? place_->view.detail : item_->view.detail;
}

} // namespace geo::kit
