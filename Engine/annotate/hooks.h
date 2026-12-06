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

/// What the core does for the owner of its hook points: api/2's groups, as the kit uses them.
class Capabilities {
public:
    // ---- Scene
    virtual const scene::Scene& scene() const = 0;
    /// The files open, in the scene's order.
    virtual std::vector<OpenFile> openFiles() const = 0;
    /// Asks for the face records of `definitions` (sorted) of open file `document`, read again
    /// from its cache file; the read's number, answered by Hooks::facesRead, or none if they can't
    /// be read.
    virtual std::optional<u64> readFaces(u32 document, const std::vector<u32>& definitions) = 0;
    /// Whether meshes given in marks can be drawn here.
    virtual bool drawsMeshes() const = 0;
    /// The style the person chose.
    virtual render::StyleName style() const = 0;

    // ---- Drawing
    /// What is drawn on the model from now on: lines, pins, labels, values and meshes. A drawing
    /// unchanged costs nothing; meshes are packed again only when they change.
    virtual void setMarks(Marks marks) = 0;
    virtual const Marks& marks() const = 0;
    /// The item whose label shows as hovered, though the pointer isn't over it, plus one; or 0.
    virtual void setLabelHover(u32 mark) = 0;

    // ---- Appearance
    /// The tones over the person's state, and how the rest shows while something is focused.
    virtual void setComposed(const Composed& composed) = 0;
    virtual void setPresentation(const Presentation& shown, const DrawingFocus& drawing) = 0;

    // ---- Views
    /// Where the view is, or is going while it flies.
    virtual nav::Camera camera() const = 0;
    /// Fits `box` in the clear part of the view, looking as `looking` does, and flies there; the
    /// view then turns about `box` if `turnAbout`, else about what it turned about before.
    virtual void frame(const Aabb& box, const nav::Camera& looking, bool turnAbout) = 0;
    /// Flies back to `camera`, if given, and turns about everything shown again.
    virtual void flyBack(const std::optional<nav::Camera>& camera) = 0;
    /// A section of the owner's, drawn until the person sets one; empty for none.
    virtual void setSection(const render::Section& section) = 0;
    /// A close view beside the main one, placed clear of the labels; none for none.
    virtual void setExtraView(const std::optional<DetailView>& view) = 0;

    // ---- UI
    /// Whether the detail card shows, so the view is framed clear of it.
    virtual void setCardShown(bool shown) = 0;
    /// The card's content may have changed: it is asked for again (Hooks::card).
    virtual void cardChanged() = 0;
    /// What is under the pointer may be said differently (Hooks::hovered).
    virtual void hoverChanged() = 0;
    virtual void emit(GeoEventKind kind, std::string_view message = {}) = 0;
    virtual void requestFrame() = 0;

protected:
    ~Capabilities() = default;
};

/// What the core asks the owner of its hook points: the kit, by default (ADR 0023, decision 3).
class Hooks {
public:
    virtual ~Hooks() = default;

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
    /// The card's content, laid out `width` points wide, and its height; null for no card.
    virtual const gallery::Display* card(float width, float& height) = 0;
    /// What the card's Copy puts on the clipboard.
    virtual std::string cardText() const = 0;
};

} // namespace geo::annotate
