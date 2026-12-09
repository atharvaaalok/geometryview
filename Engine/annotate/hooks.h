// The capability layer's two sides (ADR 0023, decisions 1 to 3): what the core does for whoever
// draws on the model and decides what hover, a click and the card do; and what the core asks of
// them. The kit (Engine/kit) is the first on both sides, and is built on nothing else, as
// extensions will be through api/2; the layer check (Tools/check_layers.py) keeps it so.
#pragma once

#include "annotate/appearance.h"
#include "annotate/drawing.h"
#include "annotate/files.h"
#include "annotate/marks.h"
#include "base/types.h"
#include "engine.h"
#include "gallery/display.h"
#include "math/geometry.h"
#include "nav/camera.h"
#include "render/style.h"
#include "render/view.h"
#include "scene/scene.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace geo::annotate {

/// How the items drawn show beside the one emphasised, if any.
struct DrawingFocus {
    /// The item emphasised, as its place among the marks' items plus one; 0 for none, or
    /// kMarkFocusElsewhere for one with no marks. The others step back (FrameUniforms.markFocus).
    u32 markFocus = 0;
    /// The state the other items' meshes take: 0, kStateGhost or kStateHidden.
    u8 meshContext = 0;
    /// The other items' meshes drawn in the quiet look rather than their tones.
    bool quietMeshes = false;
    bool operator==(const DrawingFocus&) const = default;
};

/// What the core does for the owner of its hook points: api/2's groups, as the kit uses them. Each
/// method names the api/2 methods, events or hook points (protocol-2.md) through which an extension
/// does the same, after "api/2:"; the layer check (Tools/check_layers.py) holds every method to
/// naming some, so that what the kit builds, an extension can.
class Capabilities {
public:
    // ---- Scene
    /// api/2: `describe`, `model`
    virtual const scene::Scene& scene() const = 0;
    /// The files open, in the scene's order. api/2: `describe`, `model`
    virtual std::vector<OpenFile> openFiles() const = 0;
    /// Asks for the face records of `definitions` (sorted) of open file `document`, read again
    /// from its cache file; the read's number, answered by Hooks::facesRead, or none if they can't
    /// be read. api/2: `scene.faces`
    virtual std::optional<u64> readFaces(u32 document, const std::vector<u32>& definitions) = 0;
    /// Whether meshes given in marks can be drawn here. api/2: `hello` (the welcome's
    /// drawing.items lists mesh)
    virtual bool drawsMeshes() const = 0;
    /// The style the person chose. api/2: `style`
    virtual render::StyleName style() const = 0;

    // ---- Drawing
    /// What is drawn on the model from now on: lines, pins, labels, values and meshes. A drawing
    /// unchanged costs nothing; meshes are packed again only when they change. api/2: `draw.set`,
    /// `draw.clear`
    virtual void setMarks(Marks marks) = 0;
    /// api/2: `draw.set` (what it drew)
    virtual const Marks& marks() const = 0;
    /// The item whose label shows as hovered, though the pointer isn't over it, plus one; or 0.
    /// api/2: `draw.hover`
    virtual void setLabelHover(u32 mark) = 0;

    // ---- Appearance
    /// The tones over the person's state. api/2: `appearance.set`
    virtual void setComposed(const Composed& composed) = 0;
    /// How the rest shows while something is focused, and the items drawn beside the one
    /// emphasised. api/2: `appearance.set`, `draw.focus`
    virtual void setPresentation(const Presentation& shown, const DrawingFocus& drawing) = 0;

    // ---- Views
    /// Where the view is, or is going while it flies. api/2: `camera.get`
    virtual nav::Camera camera() const = 0;
    /// Fits `box` in the clear part of the view, looking as `looking` does, and flies there; the
    /// view then turns about `box` if `turnAbout`, else about what it turned about before. The
    /// first framing that turns keeps the view it left, for back(). api/2: `camera.frame`
    virtual void frame(const Aabb& box, const nav::Camera& looking, bool turnAbout) = 0;
    /// Flies back to the view the first framing that turned left, if one is kept, and turns about
    /// everything shown again. api/2: `camera.back`
    virtual void back() = 0;
    /// A section of the owner's, drawn until the person sets one; empty for none. api/2: `section`
    virtual void setSection(const render::Section& section) = 0;
    /// A close view beside the main one, placed clear of the labels; none for none. api/2:
    /// `views.set`, `views.clear`
    virtual void setExtraView(const std::optional<DetailView>& view) = 0;

    // ---- UI
    /// Whether the detail card shows, so the view is framed clear of it. api/2: `hook.card`
    virtual void setCardShown(bool shown) = 0;
    /// The card's content may have changed: it is asked for again (Hooks::card). api/2:
    /// `hook.card`
    virtual void cardChanged() = 0;
    /// What is under the pointer may be said differently (Hooks::hovered). api/2: `hook.hover`
    virtual void hoverChanged() = 0;
    /// What the host hears of the owner's layers and focus. api/2: `draw.set` (its report), `focus`
    virtual void emit(GeoEventKind kind, std::string_view message = {}) = 0;
    /// api/2: `draw.set` (any change is drawn)
    virtual void requestFrame() = 0;

protected:
    ~Capabilities() = default;
};

/// What the core asks the owner of its hook points: the kit, by default (ADR 0023, decision 3).
class Hooks {
public:
    virtual ~Hooks() = default;

    // ---- Layers and focus, as the C API hands them on (annotations-1.md)
    /// Shows a layer on the open file it names, else the first, replacing one with the same id.
    virtual void setAnnotations(std::string_view text) = 0;
    /// Takes away the layer `id`, or every layer if `id` is empty.
    virtual void clearAnnotations(std::string_view id) = 0;
    /// Shows or hides the layer `id`.
    virtual void showAnnotations(std::string_view id, bool shown) = 0;
    /// How many layers are shown or hidden.
    virtual usize layerCount() const = 0;
    /// Focuses an item of a shown layer; an empty `item` leaves the focus.
    virtual void focus(std::string_view layer, std::string_view item) = 0;
    virtual void leaveFocus() = 0;
    /// Focuses the next item, or the one before, through the shown layers in order.
    virtual void focusStep(i32 step) = 0;
    /// Frames the focused item's next place, or the one before.
    virtual void focusPlacement(i32 step) = 0;
    /// Frames the focused item's place `number`, from 1; 0 frames the item as a whole again.
    virtual void focusPlace(u32 number) = 0;
    virtual void setFocusContext(GeoFocusContext context) = 0;
    /// The item whose row in the Annotations list is under the pointer; an empty `item` for none.
    virtual void hoverRow(std::string_view layer, std::string_view item) = 0;
    /// The layer and item focused, if any.
    virtual std::optional<std::pair<std::string, std::string>> focused() const = 0;

    // ---- What happened
    /// Everything closed.
    virtual void closeAll() = 0;
    /// A file finished opening.
    virtual void fileOpened() = 0;
    /// The face records asked for as `read` (Capabilities::readFaces): none if they were not
    /// found, or came from another version of the file.
    virtual void facesRead(u64 read, const ReadFaces& faces) = 0;
    /// Before the scene is drawn: the drawing brought up to date.
    virtual void syncDrawing() = 0;
    /// Before the state is drawn: the drawing and the appearance brought up to date.
    virtual void syncAppearance() = 0;

    // ---- Hover and click
    /// The item drawn under the pointer, as its place among the marks' items plus one, or 0.
    /// Whether what hover says changed.
    virtual bool hover(u32 mark) = 0;
    /// What hover says of the item under the pointer, as JSON; empty while none is.
    virtual std::string hovered() const = 0;
    /// A click on the item drawn at `mark`, its place among the marks' items.
    virtual void click(u32 mark) = 0;
    /// The item drawn at `mark`, as a pick answers it: JSON, "{}" for none.
    virtual std::string describe(u32 mark) const = 0;

    // ---- The card
    /// The card's content, laid out `width` points wide, folded to its head or whole, and its
    /// height; null for no card.
    virtual const gallery::Display* card(float width, bool folded, float& height) = 0;
    /// What the card's Copy puts on the clipboard.
    virtual std::string cardText() const = 0;
};

} // namespace geo::annotate
