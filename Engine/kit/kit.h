// The kit (ADR 0023, decision 6): what GeometryView does with annotation layers, as the owner of
// the core's hook points by default. It keeps the layers shown, composes what they tone, builds
// what they draw, and decides what focusing an item, stepping through its places, previewing it
// under the pointer, clicking it and its card do. It reaches the core only through the capability
// layer (annotate/hooks.h), as an extension would.
#pragma once

#include "annotate/hooks.h"
#include "engine.h"
#include "kit/emphasis.h"
#include "kit/layer_set.h"
#include "kit/names.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace geo::kit {

class Kit final : public annotate::Hooks {
public:
    explicit Kit(annotate::Capabilities& capabilities);

    // ---- The layers (Docs/api/annotations-1.md), as the engine's C API hands them on
    /// Shows a layer on the open file it names, else the first, replacing one with the same id.
    /// Its report comes as GeoEventAnnotations: at once if the document is refused, else once its
    /// file has finished opening.
    void setAnnotations(std::string_view text) override;
    /// Takes away the layer `id`, or every layer if `id` is empty.
    void clearAnnotations(std::string_view id) override;
    /// Shows or hides the layer `id`; hidden, it tones nothing, and a focus on its items ends.
    void showAnnotations(std::string_view id, bool shown) override;
    const LayerSet& layers() const { return layers_; }
    usize layerCount() const override { return layers_.size(); }

    // ---- Focus
    /// Focuses an item of a shown layer; an empty `item` leaves the focus.
    void focus(std::string_view layer, std::string_view item) override;
    void leaveFocus() override;
    /// Focuses the next item, or the one before, through the shown layers in order.
    void focusStep(i32 step) override;
    /// Frames the focused item's next place, or the one before.
    void focusPlacement(i32 step) override;
    /// Frames the focused item's place `number`, from 1; 0 frames the item as a whole again.
    void focusPlace(u32 number) override;
    void setFocusContext(GeoFocusContext context) override;
    /// The item whose row in the Annotations list is under the pointer; an empty `item` for none.
    void hoverRow(std::string_view layer, std::string_view item) override;
    /// The layer and item focused, if any.
    std::optional<std::pair<std::string, std::string>> focused() const override;

    // ---- annotate::Hooks
    void closeAll() override;
    void fileOpened() override;
    void facesRead(u64 read, const annotate::ReadFaces& faces) override;
    void syncDrawing() override;
    void syncAppearance() override;
    bool hover(u32 mark) override;
    std::string hovered() const override;
    void click(u32 mark) override;
    std::string describe(u32 mark) const override;
    const gallery::Display* card(float width, bool folded, float& height) override;
    std::string cardText() const override;

private:
    // An item by ids, so a layer sent again keeps its focus.
    struct Focused {
        std::string layer, item;
        bool operator==(const Focused&) const = default;
    };

    void emitReports(const std::vector<LayerSet::Reported>& reports);
    void emitLayers();
    void emitFocus();
    void emphasisChanged();
    void refreshMarks();
    bool refreshItemHover();
    void updateMarkFocus(const std::optional<Focus>& focus);
    /// Tells the core how what is composed shows now, and the close view the focus gives.
    void present();
    void recompose();
    std::optional<Focus> findFocus() const;
    std::optional<Focus> findItem(std::string_view layer, std::string_view item) const;
    std::optional<Focus> lookFocus() const;
    /// How many places the focused item at `at` has: those it gives, else the nodes it names; and
    /// those nodes, in tree order.
    u32 placesOf(const Focus& at, std::vector<u32>* nodes = nullptr) const;
    /// Frames place `index` of the focused item at `at`, among `placesOf`'s.
    void showPlace(const Focus& at, i32 index);
    /// The detail view the focused item, or the place of it framed, gives; null for none.
    const annotate::DetailView* focusDetail() const;
    void endFocus();

    annotate::Capabilities& core_;
    LayerSet layers_;
    // What the shown layers tone: all of them, or while an item is focused, what it names.
    annotate::Composed composed_;
    bool marksDirty_ = false;
    bool emphasisDirty_ = false;
    u32 markHover_ = 0; // the item drawn under the pointer: mark + 1
    u32 rowMark_ = 0;   // the item whose list row is under the pointer: its mark plus one, or 0
    u32 markFocus_ = 0; // the focused item's place among the marks' items, plus one; 0 for none
    // The item focused, the view there was before it, and of its places, the one framed (-1 for
    // the whole item) and how many there are, once stepped through.
    std::optional<Focused> focused_;
    i32 placement_ = -1;
    u32 placements_ = 0;
    GeoFocusContext focusContext_ = GeoFocusQuiet;
    bool focusReveals_ = true; // the focused item's `reveal`
    // The item hovered, by ids: its row in the list, else what of it is under the pointer; and
    // whether it shows as its focus would, which it does while nothing is focused.
    std::optional<Focused> hoveredRow_, hoveredItem_;
    bool previewing_ = false;
    bool previewWaits_ = false; // the item just left, still hovered: not shown again until it isn't
    gallery::Display card_;     // the focused item's card, as last laid out
};

} // namespace geo::kit
