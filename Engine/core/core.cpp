#include "core/core.h"

#include "base/fmt.h"
#include "base/for_size.h"
#include "base/json.h"
#include "base/trace.h"
#include "model/visibility.h"
#include "render/refinement.h"
#include "render/shell.h"
#include "render/style_data.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace geo::engine {
namespace {

// ProMotion drops its refresh rate when presents stop, so frames keep flowing briefly after the
// last input, which keeps the next interaction at full rate.
constexpr double kLingerSeconds = 0.25;
constexpr double kFitMargin = 1.12;
constexpr double kDefaultAzimuth = 35.0 * M_PI / 180.0;
constexpr double kDefaultElevation = 25.0 * M_PI / 180.0;
// Refinement waits for the view to settle, so a drag never starts work it would then outrun.
constexpr double kRefineDelaySeconds = 0.3;
// Camera flights, as to a standard view, take this long unless motion is reduced.
constexpr double kFlightSeconds = 0.55;
// See-through fades in and out over this long, as in Colorfigures.
constexpr double kSeeThroughSeconds = 0.7;
// The square views that classify the shell, in pixels.
constexpr u32 kShellViewSize = 160;

nav::Button toButton(GeoPointerButton button) {
    switch (button) {
    case GeoButtonLeft:
        return nav::Button::Left;
    case GeoButtonRight:
        return nav::Button::Right;
    case GeoButtonMiddle:
        return nav::Button::Middle;
    case GeoButtonNone:
        return nav::Button::None;
    }
    return nav::Button::None;
}

model::Tool toTool(GeoTool tool) {
    switch (tool) {
    case GeoToolHide:
        return model::Tool::Hide;
    case GeoToolGhost:
        return model::Tool::Ghost;
    case GeoToolSelect:
        return model::Tool::Select;
    }
    return model::Tool::Select;
}

model::SelectionMode toMode(GeoSelectionMode mode) {
    switch (mode) {
    case GeoSelectBodies:
        return model::SelectionMode::Body;
    case GeoSelectParts:
        return model::SelectionMode::Part;
    case GeoSelectTriangles:
        return model::SelectionMode::Triangle;
    case GeoSelectFaces:
        return model::SelectionMode::Face;
    }
    return model::SelectionMode::Face;
}

// The last component of a path, for naming a file to the app.
std::string fileName(const std::string& path) {
    const usize slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

} // namespace

GEO_FOR_SIZE Core::Core(render::Backend& renderer, Host& host)
    : renderer_(renderer), host_(host),
      pointer_(camera_, viewport_, orbit_, [this](double x, double y) { return pickAt(x, y); }),
      traceLaunch_(traceEnabled()) {}

void Core::emit(GeoEventKind kind, const char* message, u32 document, u32 node, u32 done,
                u32 total) {
    if (traceLaunch_ && kind != GeoEventProgress) {
        std::fprintf(stderr, "trace: event %d: %s\n", int(kind), message);
    }
    const GeoEvent event{kind, document, node, done, total, message};
    host_.emit(event);
}

void Core::requestFrame() {
    needsFrame_ = true;
    lastActivity_ = host_.now();
    host_.runFrames(true);
}

void Core::setOverlayShown(bool shown) {
    if (shown == overlayShown_) {
        return;
    }
    overlayShown_ = shown;
    cubeHover_ = 0;
    cubePressed_ = 0;
    requestFrame();
}

// The view cube's face under a pixel, plus one, or zero.
u32 Core::cubeFaceAt(double x, double y) const {
    if (!overlayShown_) {
        return 0;
    }
    const std::optional<render::PixelHit> pixel = pixelAt(x, y);
    return pixel && pixel->id >= kCubeIdBase ? pixel->id - kCubeIdBase + 1 : 0;
}

// The annotation mark under a pixel, a line's or a mesh's, as its place among the marks' items
// plus one, or zero.
u32 Core::markAt(double x, double y) const {
    if (marks_.empty() && !meshes_) {
        return 0;
    }
    const std::optional<render::PixelHit> pixel = pixelAt(x, y);
    return pixel ? markOf(pixel->id) : 0;
}

// The annotation mark a pick id falls on, a line's or a mesh's, as markAt gives it.
u32 Core::markOf(u32 id) const {
    if (const std::optional<u32> mesh = meshAt(id)) {
        const u32 mark = meshes_->marks[*mesh].mark;
        return mark < marks_.items.size() ? mark + 1 : 0;
    }
    return id >= kMarkIdBase && id < kCubeIdBase && id - kMarkIdBase < marks_.items.size()
               ? id - kMarkIdBase + 1
               : 0;
}

// The mesh a pick id falls on, as its place in the drawn meshes' marks: their ids follow the
// scene's.
std::optional<u32> Core::meshAt(u32 id) const {
    if (!meshes_ || id == 0 || id >= kMarkIdBase) {
        return std::nullopt;
    }
    u32 index = id - 1;
    for (u32 d = 0; d < scene_.documentCount(); ++d) {
        if (scene_.document(d).hasModel()) {
            if (index < scene_.document(d).idCount()) {
                return std::nullopt;
            }
            index -= scene_.document(d).idCount();
        }
    }
    const scene::Document& document = *meshes_->document;
    if (index >= document.idCount()) {
        return std::nullopt;
    }
    const usize count = meshes_->meshOfOccurrence.size();
    u32 low = 0, high = u32(count);
    while (high - low > 1) {
        const u32 middle = (low + high) / 2;
        (document.idBase(middle) <= index ? low : high) = middle;
    }
    return meshes_->meshOfOccurrence[low];
}

// The model's surface under a pixel. The view cube and the marks are not surfaces: they are no
// pivot to turn about, and clicking them is handled on its own.
std::optional<nav::SurfaceHit> Core::pickAt(double x, double y) {
    const std::optional<render::PixelHit> pixel = pixelAt(x, y);
    return pixel ? surfaceOf(*pixel, x, y) : std::nullopt;
}

std::optional<nav::SurfaceHit> Core::surfaceOf(const render::PixelHit& pixel, double x,
                                               double y) const {
    if (pixel.id >= kMarkIdBase || meshAt(pixel.id)) {
        return std::nullopt;
    }
    const double ndcX = 2.0 * x / viewport_.width - 1.0;
    const double ndcY = 1.0 - 2.0 * y / viewport_.height;
    return nav::SurfaceHit{pixel.id, camera_.unproject(ndcX, ndcY, pixel.viewDepth, viewport_),
                           pixel.viewDepth};
}

// What hover lights up: a tree row the pointer is over, or else the surface under the pointer;
// while a program answers hover, what it says, the default held back until it does.
void Core::refreshHover() {
    bool hooked = (hooked_ & GeoHookHover) != 0;
    if (hooked && !hoveredNode_) {
        HookSubject subject = hoverSubject();
        const HookAsked asked = hookAsked(GeoHookHover, subject);
        if (!asked.any) {
            // In no answering session's scope: the viewer's own hover, at once.
            if (hoverAsk_) {
                clearHoverAnswer();
                hoverAsk_.reset();
            }
            kitHovers(true);
            hooked = false;
        } else {
            std::string under = asked.faces ? subject.under : subject.body;
            if (!hoverAsk_ || hoverAsk_->under != under) {
                askHover(std::move(under), std::move(subject.body),
                         hookScoped_ ? asked.owners : std::string());
            }
        }
    }
    const std::pair<u32, u32> range = hoveredNode_ ? interaction_.nodeRange(*hoveredNode_)
                                      : hooked && hoverHeld() ? std::pair<u32, u32>{0, 0}
                                                              : interaction_.hoverRange(hoveredId_);
    if (range != hover_) {
        hover_ = range;
        requestFrame();
    }
    // The app labels what is under the pointer, so it hears when that changes, not per frame:
    // an item, a part, or nothing. The kit's item is said as a pick says it while hover is a
    // program's, so holding back the kit's preview changes nothing said.
    std::optional<std::pair<model::NodeRef, u32>> part;
    std::string item = (hooked_ & GeoHookHover) != 0 && markHover_ != 0
                           ? describeMark(markHover_ - 1)
                           : hooks_->hovered();
    if (item.empty() && markHover_ != 0 && drawnMark(markHover_ - 1)) {
        item = describeMark(markHover_ - 1); // a drawing's item
    }
    if (!hoveredNode_ && item.empty()) {
        part = interaction_.partAt(hoveredId_);
    }
    hoveredPart_ = part;
    std::string said;
    if (!item.empty()) {
        said = item;
    } else if (part) {
        said = fmt("{} {} {}", part->first.document, part->first.node, part->second);
    }
    if (said == saidHover_) {
        return;
    }
    saidHover_ = said;
    if (!item.empty()) {
        emit(GeoEventHoverChanged, said.c_str());
    } else if (part) {
        emit(GeoEventHoverChanged, "", part->first.document, part->first.node, part->second);
    } else {
        emit(GeoEventHoverChanged, "", 0, GEO_NO_NODE);
    }
}

// Reading the ID buffer costs nanoseconds and no GPU work. A frame is drawn only if the surface
// under the pointer actually changed.
void Core::updateHover() {
    if (pointer_.isPressed()) {
        return;
    }
    u32 id = 0;
    u32 cube = 0;
    u32 mark = 0; // an item's pin or label, marks or meshes
    u32 count = 0; // a count's first item's mark plus one: the count, or a line of its list
    std::optional<nav::SurfaceHit> surface;
    if (cursorInside_) {
        const std::optional<render::PixelHit> pixel = pixelAt(cursorX_, cursorY_);
        if (pixel && overlayShown_ && pixel->id >= kCubeIdBase) {
            cube = pixel->id - kCubeIdBase + 1;
        }
        if (const annotate::LabelHit* over = labels_.hitAt(float(cursorX_), float(cursorY_))) {
            mark = over->count == 1 ? over->mark + 1 : 0; // a label is no surface to light up
            count = over->count > 1 ? over->mark + 1 : over->listOf;
        } else if (pixel) {
            mark = markOf(pixel->id);
            if (mark == 0 && (surface = surfaceOf(*pixel, cursorX_, cursorY_))) {
                id = surface->id;
            }
        }
    }
    if (triangleMode()) {
        hoverTriangle(cube == 0 ? surface : std::nullopt);
    }
    if (cube != cubeHover_) {
        cubeHover_ = cube;
        requestFrame();
    }
    if (count != countHover_) {
        countHover_ = count; // its list shows, or goes
        requestFrame();
    }
    // Both before either is said, so passing from an item to a part is said once.
    bool changed = id != hoveredId_;
    hoveredId_ = id;
    if (mark != markHover_) {
        const bool drawn =
            (mark != 0 && drawnMark(mark - 1)) || (markHover_ != 0 && drawnMark(markHover_ - 1));
        markHover_ = mark;
        requestFrame();
        // The kit hears of its own items only, and while hover is a program's, only once the
        // default is taken (hoverFalls): what is under is asked again whatever it is.
        const u32 kitMark = mark != 0 && drawnMark(mark - 1) ? 0 : mark;
        const bool hooked = (hooked_ & GeoHookHover) != 0;
        changed = hooks_->hover(hooked ? 0 : kitMark) || drawn || hooked || changed;
    }
    if (changed) {
        refreshHover();
    }
}

// Flies the camera to a standard view of everything shown.
void Core::flyTo(nav::StandardView view) {
    if (!scene_.hasGeometry()) {
        return;
    }
    flyTo(nav::standardView(camera_, view, visible_, viewport_, kFitMargin, insets_));
}

void Core::flyTo(const nav::Camera& target) {
    flight_.start(camera_, target, host_.now(), host_.reduceMotion() ? 0.0 : kFlightSeconds);
    requestFrame();
}

void Core::settleCamera() {
    if (flight_.active()) {
        camera_ = flight_.destination();
        flight_.cancel();
        orbit_.navigated();
        navigated();
        requestFrame();
    }
}

void Core::flyToFit(const Aabb& box) {
    nav::Camera target = camera_;
    nav::fit(target, box, viewport_, kFitMargin, insets_);
    flyTo(target);
}

// Flies to frame what is selected, or everything if nothing is.
void Core::fitSelection() {
    const std::optional<Aabb> selected =
        triangleMode() && !triangles_.empty() ? triangleBounds() : selectionBounds();
    if (!selected) {
        perform(GeoActionFit);
        return;
    }
    flyToFit(*selected);
}

// Bounds of the occurrences with anything selected, from their definitions' bounds.
std::optional<Aabb> Core::selectionBounds() const {
    const model::FaceState& state = interaction_.state();
    return model::boundsWhere(
        scene_, [&](u32 occurrence) { return state.anyFace(occurrence, kStateSelected); });
}

// After anything changes what is hidden, ghosted or selected.
void Core::stateChanged() {
    refreshHover();
    requestFrame();
    publishState();
    if (interaction_.state().visibilityVersion() != seenVisibility_) {
        visibilityChanged();
    }
    // Only a change of selection, so hiding from the tree does not scroll it to the selection.
    const std::optional<model::NodeRef> focus = interaction_.focus();
    if (interaction_.state().selectionVersion() == seenSelection_ && focus == seenFocus_) {
        return;
    }
    seenSelection_ = interaction_.state().selectionVersion();
    seenFocus_ = focus;
    if ((hooked_ & GeoHookCard) != 0) {
        publishDetail(); // the card is about the selection: asked again
    }
    if (focus) {
        emit(GeoEventSelectionChanged, "", focus->document, focus->node);
    } else {
        emit(GeoEventSelectionChanged, "", 0, GEO_NO_NODE);
    }
}

// Hands the app each occurrence's swatch colour when the looks change: rarely, never per frame.
void Core::publishSwatches() {
    if (!look_.swatchesChanged()) {
        return;
    }
    std::vector<u32> swatches = look_.takeSwatches();
    std::vector<u32> bases(scene_.documentCount());
    for (u32 d = 0; d < bases.size(); ++d) {
        bases[d] = scene_.occurrenceBase(d);
    }
    host_.publishSwatches(std::move(swatches), std::move(bases));
    emit(GeoEventLooksChanged);
}

// After what is shown changes, by hiding, ghosting or opening files: rotation and framing follow
// what is shown, as though it were all that had been opened, and the end of an isolate returns the
// view it began from.
void Core::visibilityChanged() {
    const model::FaceState& state = interaction_.state();
    seenVisibility_ = state.visibilityVersion();
    visible_ = model::visibleBounds(scene_, state).value_or(bounds_);
    orbit_.setVisibleBounds(visible_);
    u32 hidden = 0, ghosted = 0;
    for (u32 o = 0; o < state.occurrenceCount(); ++o) {
        hidden += state.anyFace(o, kStateHidden) ? 1 : 0;
        ghosted += state.anyFace(o, kStateGhost) ? 1 : 0;
    }
    hiddenBodies_ = hidden;
    if (cameraBeforeIsolate_ && hidden == 0) {
        flyTo(*cameraBeforeIsolate_);
        cameraBeforeIsolate_.reset();
    }
    std::vector<std::vector<model::NodeVisibility>> states(scene_.documentCount());
    for (u32 d = 0; d < states.size(); ++d) {
        states[d] = model::nodeStates(scene_, state, d);
    }
    host_.publishNodeStates(std::move(states));
    emit(GeoEventVisibilityChanged, "", 0, GEO_NO_NODE, hidden, ghosted);
}

bool Core::validNode(u32 document, u32 node) const {
    return document < scene_.documentCount() && scene_.document(document).hasModel() &&
           node < scene_.document(document).model().nodes.size();
}

// A tree row's button.
void Core::nodeAction(u32 document, u32 node, GeoNodeAction action) {
    if (!validNode(document, node)) {
        return;
    }
    const model::NodeRef ref{document, node};
    switch (action) {
    case GeoNodeHide:
        interaction_.setNode(ref, kStateHidden, true);
        break;
    case GeoNodeShow:
        interaction_.setNode(ref, kStateHidden, false);
        break;
    case GeoNodeGhost:
        interaction_.setNode(ref, kStateGhost, true);
        break;
    case GeoNodeUnghost:
        interaction_.setNode(ref, kStateGhost, false);
        break;
    case GeoNodeIsolate: {
        const u64 before = interaction_.state().visibilityVersion();
        interaction_.isolateNode(ref);
        stateChanged();
        if (interaction_.state().visibilityVersion() != before) {
            frameIsolated();
        }
        return;
    }
    }
    stateChanged();
}

// Isolating frames what is kept, as if it alone had been opened, and remembers the view to return
// to when everything is shown again.
void Core::frameIsolated() {
    if (hiddenBodies_ == 0) {
        return; // everything was kept, so nothing was isolated
    }
    if (!cameraBeforeIsolate_) {
        cameraBeforeIsolate_ = flight_.active() ? flight_.destination() : camera_;
    }
    flyToFit(visible_);
}

void Core::pointer(const GeoPointerEvent& event) {
    lastActivity_ = host_.now();
    pointerModifiers_ = event.modifiers;
    if (event.kind == GeoPointerDown) {
        buttonsDown_ |= 1u << event.button;
    } else if (event.kind == GeoPointerUp) {
        buttonsDown_ &= ~(1u << event.button);
    } else if (event.kind == GeoPointerCancel) {
        buttonsDown_ = 0;
    }
    if ((reports_ & GeoReportPointer) != 0) {
        // A press is said before it does anything, with what hover found there; a release, its
        // button let go; a move, once the next frame has found what is under it.
        if (event.kind == GeoPointerDown || event.kind == GeoPointerUp) {
            emitPointer(event.kind == GeoPointerDown ? "down" : "up", event.x, event.y,
                        event.button);
        } else if (event.kind == GeoPointerMove) {
            pointerMoved_ = true;
            host_.runFrames(true);
        }
    }
    if (event.kind == GeoPointerLeave) {
        cursorInside_ = false;
        updateHover();
        return;
    }
    if (event.kind == GeoPointerCancel) {
        pointer_.cancel();
        cubePressed_ = 0;
        updateHover();
        return;
    }
    cursorX_ = event.x;
    cursorY_ = event.y;
    cursorInside_ = true;

    nav::PointerResponse response;
    switch (event.kind) {
    case GeoPointerMove:
        response = pointer_.move(event.x, event.y);
        break;
    case GeoPointerDown:
        host_.runFrames(true);
        flight_.cancel();
        cubePressed_ = event.button == GeoButtonLeft ? cubeFaceAt(event.x, event.y) : 0;
        labelPressed_.reset();
        if (event.button == GeoButtonLeft && cubePressed_ == 0) {
            if (const annotate::LabelHit* hit = labels_.hitAt(float(event.x), float(event.y))) {
                labelPressed_ = *hit;
            }
        }
        markPressed_ = event.button == GeoButtonLeft && cubePressed_ == 0 && !labelPressed_
                           ? markAt(event.x, event.y)
                           : 0;
        response = pointer_.press(toButton(event.button), event.modifiers, event.x, event.y);
        break;
    case GeoPointerUp:
        response = pointer_.release(toButton(event.button), event.x, event.y);
        break;
    case GeoPointerScroll:
    case GeoPointerMagnify:
        response = pointer_.scroll(event.delta, event.x, event.y, event.timestamp);
        break;
    case GeoPointerLeave:
    case GeoPointerCancel:
        break;
    }

    if (response.cameraMoved) {
        userMovedCamera_ = true;
        navigated();
        pendingInputTime_ = pendingInputTime_ == 0.0 ? event.timestamp : pendingInputTime_;
        requestFrame();
    }
    // What the person clicked, as a pick answers, for programs that asked to hear of it: before
    // the click changes anything.
    if (response.clicked && cubePressed_ == 0 && (reports_ & GeoReportPicks) != 0) {
        const std::optional<std::string> picked = pickJson(event.x, event.y, 0);
        emit(GeoEventPicked, picked ? picked->c_str() : "{}");
    }
    const bool extend = (event.modifiers & (nav::kModifierShift | nav::kModifierCommand)) != 0;
    if (response.clicked && cubePressed_ != 0) {
        flyTo(nav::StandardView(cubePressed_ - 1));
    } else if (response.clicked && triangleMode() && !labelPressed_ && markPressed_ == 0) {
        clickTriangle(event.x, event.y, extend);
    } else if (response.clicked) {
        // A label's, an item's or the surface's: asked of the program that answers clicks, if
        // one does, else done now.
        ClickAsk click;
        click.label = labelPressed_;
        click.mark = labelPressed_ ? 0 : markPressed_;
        click.clickedId = response.clickedId.value_or(0);
        click.extend = extend;
        if (!askClick(click, event.x, event.y, extend)) {
            clickDefault(click);
        }
    }
    if (event.kind == GeoPointerUp) {
        cubePressed_ = 0;
        markPressed_ = 0;
    }
}

// What a click does without a program that answers clicks: a label's, an item's or the surface's.
void Core::clickDefault(const ClickAsk& click) {
    if (click.label) {
        clickLabel(*click.label);
    } else if (click.mark != 0) {
        clickMark(click.mark - 1);
    } else {
        interaction_.click(click.clickedId, toTool(tool_), click.extend);
        stateChanged();
    }
}

void Core::pointerSettled() {
    updateHover();
    answerPicks();
}

void Core::resetCamera() {
    const Vec3 direction = simd_make_double3(
        std::cos(kDefaultElevation) * std::sin(kDefaultAzimuth),
        -std::cos(kDefaultElevation) * std::cos(kDefaultAzimuth), std::sin(kDefaultElevation));
    camera_.lookAt(bounds_.center() + direction, bounds_.center(),
                   simd_make_double3(0.0, 0.0, 1.0));
    nav::fit(camera_, bounds_, viewport_, kFitMargin, insets_);
}

void Core::perform(GeoAction action) {
    lastActivity_ = host_.now();
    switch (action) {
    case GeoActionFit:
        if (scene_.hasGeometry()) {
            nav::fit(camera_, visible_, viewport_, kFitMargin, insets_);
            orbit_.navigated();
            navigated();
        }
        break;
    case GeoActionToggleProjection:
        camera_.perspective = !camera_.perspective;
        if (scene_.hasGeometry()) {
            nav::fit(camera_, visible_, viewport_, kFitMargin, insets_);
        }
        orbit_.navigated();
        navigated();
        break;
    case GeoActionClearSelection:
        interaction_.clearSelection();
        if (triangles_.clear()) {
            trianglesChanged();
        }
        break;
    case GeoActionShowAll:
        interaction_.showAll();
        break;
    case GeoActionUnghostAll:
        interaction_.unghostAll();
        break;
    case GeoActionIsolate: {
        const u64 before = interaction_.state().visibilityVersion();
        interaction_.isolate();
        stateChanged();
        if (interaction_.state().visibilityVersion() != before) {
            frameIsolated();
        }
        return;
    }
    case GeoActionHideSelection:
        interaction_.hideSelection();
        break;
    case GeoActionGhostSelection:
        interaction_.ghostSelection();
        break;
    case GeoActionUndo:
        interaction_.undo();
        break;
    case GeoActionRedo:
        interaction_.redo();
        break;
    case GeoActionViewFront:
    case GeoActionViewBack:
    case GeoActionViewLeft:
    case GeoActionViewRight:
    case GeoActionViewTop:
    case GeoActionViewBottom:
    case GeoActionViewIso:
        flyTo(nav::StandardView(action - GeoActionViewFront));
        return;
    case GeoActionFitSelection:
        fitSelection();
        return;
    case GeoActionLeaveFocus:
        hooks_->leaveFocus();
        return;
    case GeoActionNextItem:
    case GeoActionPreviousItem:
        focusStep(action == GeoActionNextItem ? 1 : -1);
        return;
    case GeoActionNextPlacement:
    case GeoActionPreviousPlacement:
        focusPlacement(action == GeoActionNextPlacement ? 1 : -1);
        return;
    case GeoActionToggleSeeThrough:
        if (seeThroughTarget_ == 0.0f && !look_.hasShells()) {
            classifyShells();
        }
        seeThroughFrom_ = seeThrough_;
        seeThroughTarget_ = seeThroughTarget_ > 0.0f ? 0.0f : 1.0f;
        seeThroughStart_ = host_.now();
        if (host_.reduceMotion()) {
            seeThrough_ = seeThroughTarget_;
        }
        requestFrame();
        return;
    }
    stateChanged();
}

void Core::setSelectionMode(GeoSelectionMode mode) {
    const model::SelectionMode next = toMode(mode);
    if (next == interaction_.mode()) {
        return;
    }
    // Switching between triangles and the rest clears the other kind of selection.
    if (next == model::SelectionMode::Triangle) {
        if (!hasMeshes()) {
            return;
        }
        interaction_.clearSelection();
        interaction_.setMode(next);
        stateChanged();
    } else if (triangleMode()) {
        interaction_.setMode(next);
        leaveTriangles();
    }
    interaction_.setMode(next);
    publishedStateVersion_ = ~u64(0);
    publishState();
    refreshHover();
}

void Core::setTool(GeoTool tool) {
    tool_ = tool;
    requestFrame(); // ghosts become clickable, or stop being
}

void Core::selectNode(u32 document, u32 node, bool extend) {
    if (validNode(document, node)) {
        interaction_.selectNode({document, node}, extend);
        stateChanged();
    }
}

void Core::hoverNode(u32 document, u32 node) {
    hoveredNode_.reset();
    if (node != GEO_NO_NODE && validNode(document, node)) {
        hoveredNode_ = model::NodeRef{document, node};
    }
    refreshHover();
}

void Core::setLook(const GeoLook& look) {
    look_.set(lookSettings(look));
    requestFrame();
    publishDetail(); // its tones' colours
}

std::string Core::setStyleData(std::string_view json) {
    if (json.empty()) {
        look_.setCustom(std::nullopt);
    } else {
        std::string error;
        std::optional<render::StyleData> data = render::parseStyle(json, error);
        if (!data) {
            return error;
        }
        look_.setCustom(std::move(data->style));
    }
    requestFrame();
    publishDetail();
    return {};
}

void Core::setTriangleLines(bool shown) {
    renderer_.setTriangleLines(shown);
    requestFrame();
}

// Your section replaces the focused item's, which you can then move, and a session's.
void Core::setSection(const GeoSection& section) {
    section_ = {};
    for (int axis = 0; axis < 3; ++axis) {
        section_.enabled[axis] = section.enabled[axis];
        section_.position[axis] = section.position[axis];
        section_.flip[axis] = section.flip[axis];
    }
    focusSection_ = {};
    ownerSection_.reset();
    requestFrame();
}

void Core::setSectionPlanes(std::span<const GeoPlane> planes) {
    section_ = {};
    for (const GeoPlane& plane : planes) {
        section_.addPlane(simd_make_double3(plane.point[0], plane.point[1], plane.point[2]),
                          simd_make_double3(plane.normal[0], plane.normal[1], plane.normal[2]));
    }
    focusSection_ = {};
    ownerSection_.reset();
    requestFrame();
}

void Core::setMouse(const GeoMouseSettings& settings) {
    std::vector<nav::MouseBinding> bindings;
    const u32 count = std::min<u32>(settings.binding_count, GEO_MAX_MOUSE_BINDINGS);
    for (u32 i = 0; i < count; ++i) {
        const GeoMouseBinding& b = settings.bindings[i];
        bindings.push_back({toButton(GeoPointerButton(b.button)), b.modifiers,
                            nav::Gesture(std::min<u32>(u32(b.gesture), 3))});
    }
    pointer_.setBindings(std::move(bindings));
    pointer_.setZoom({settings.zoom_toward_pointer, settings.invert_wheel,
                      std::clamp(double(settings.zoom_speed), 0.1, 10.0)});
}

void Core::setViewDirection(double azimuthDegrees, double elevationDegrees, bool perspective) {
    const double azimuth = azimuthDegrees * M_PI / 180.0;
    const double elevation = elevationDegrees * M_PI / 180.0;
    const Vec3 direction =
        simd_make_double3(std::cos(elevation) * std::sin(azimuth),
                          -std::cos(elevation) * std::cos(azimuth), std::sin(elevation));
    const Aabb box = visible_.min.x <= visible_.max.x ? visible_ : bounds_;
    flight_.cancel();
    camera_.perspective = perspective;
    camera_.lookAt(box.center() + direction, box.center(), simd_make_double3(0.0, 0.0, 1.0));
    nav::fit(camera_, box, viewport_, kFitMargin, insets_);
    userMovedCamera_ = true;
    navigated();
    requestFrame();
}

u64 Core::sceneFaces() const {
    u64 faces = 0;
    for (u32 d = 0; d < scene_.documentCount(); ++d) {
        faces += scene_.document(d).idCount();
    }
    return faces;
}

// Every placed triangle, counted from the scene rather than from the renderer, which knows only
// once a frame has synced it.
u64 Core::sceneTriangles() const {
    u64 triangles = 0;
    for (u32 d = 0; d < scene_.documentCount(); ++d) {
        const scene::Document& document = scene_.document(d);
        if (!document.hasModel()) {
            continue;
        }
        for (const format::OccurrenceRecord& occurrence : document.model().occurrences) {
            if (const format::DefinitionRecord* geometry =
                    document.geometry(occurrence.definition)) {
                triangles += geometry->triangleCount;
            }
        }
    }
    return triangles;
}

void Core::setDetailBudget(u64 triangles, u64 edgeSegments) {
    detailTriangles_ = triangles;
    detailEdgeSegments_ = edgeSegments;
}

void Core::resize(u32 width, u32 height, float pixelsPerPoint) {
    viewport_ = {double(width), double(height)};
    pointer_.setPixelsPerPoint(pixelsPerPoint);
    pixelsPerPoint_ = pixelsPerPoint;
    look_.setRaster({.pixelsPerPoint = pixelsPerPoint});
    applyInsets();
    renderer_.resize(width, height);
    orbit_.navigated();
    requestFrame();
}

void Core::setInsets(const nav::Insets& points) {
    insetPoints_ = points;
    applyInsets();
}

void Core::setDetail(float width, const nav::Insets& points) {
    detailPoints_ = points;
    applyInsets();
    detailWidth_ = width;
    publishDetail();
}

void Core::setDetailFolded(bool folded) {
    detailFolded_ = folded;
    publishDetail();
}

// Lays out the focused item's card again and publishes it if it changed, or that there is none.
void Core::publishDetail() {
    if (detailWidth_ <= 0.0f) {
        return;
    }
    if (cardHeld()) {
        return; // the card shown stays until a program answers what it shows, or its time passes
    }
    float height = 0.0f;
    const gallery::Display* d = detail(detailWidth_, height);
    std::optional<std::pair<std::string, float>> now;
    if (d != nullptr) {
        const std::vector<GeoGalleryItem>& items = d->items();
        std::string bytes(reinterpret_cast<const char*>(items.data()),
                          items.size() * sizeof(GeoGalleryItem));
        bytes += d->textBuffer();
        now = std::pair{std::move(bytes), height};
    }
    if (now == publishedDetail_) {
        return;
    }
    publishedDetail_ = std::move(now);
    const bool programs = (hooked_ & GeoHookCard) != 0 && cardAnswered_;
    host_.publishDetail(d, height, d != nullptr && !programs ? hooks_->cardText() : std::string());
    emit(GeoEventDetailChanged);
}

// The cards' insets in pixels, with the detail card's while an item is focused.
void Core::applyInsets() {
    const nav::Insets d = cardShown_ ? detailPoints_ : nav::Insets{};
    insets_ = {(insetPoints_.left + d.left) * pixelsPerPoint_,
               (insetPoints_.top + d.top) * pixelsPerPoint_,
               (insetPoints_.right + d.right) * pixelsPerPoint_,
               (insetPoints_.bottom + d.bottom) * pixelsPerPoint_};
}

std::optional<u32> Core::documentOf(u64 token) const {
    for (u32 d = 0; d < documents_.size(); ++d) {
        if (documents_[d].token == token) {
            return d;
        }
    }
    return std::nullopt;
}

void Core::closeAll() {
    abandonQueries(); // they read the documents closing
    for (const OpenDocument& document : documents_) {
        host_.cancelImport(document.token);
    }
    host_.cancelRefinement();
    refining_ = false;
    classifying_.reset();
    hooks_->closeAll(); // its layers hold views of the documents' models
    if (marksSent_) {
        renderer_.syncMarks({});
        marksSent_ = false;
    }
    if (outlinesSent_) {
        renderer_.syncOutlines({});
        outlinesSent_ = false;
    }
    outlineEye_.reset();
    marks_ = {};
    kitMarks_ = {};
    kitApart_ = false;
    kitItems_ = 0;
    drawnItems_.clear();
    // Drawings go with the files they were drawn over, as layers do: said, so whoever keeps a copy
    // for pictures lets it go.
    drawingsDirty_ = false;
    appearancesDirty_ = false;
    applied_ = {};
    look_.setApplied({}, {}, false);
    if (!drawings_.empty() || !appearances_.empty()) {
        drawings_.clearAll();
        appearances_.clearAll();
        emit(GeoEventDrawing, R"({"cleared": true})", 0, GEO_NO_NODE, 0);
    }
    dropMeshes();
    markPressed_ = 0;
    faceReads_.clear();
    focusSection_ = {};
    ownerSection_.reset();
    extraView_.reset();
    ownerViews_.clear();
    ownerFocus_.reset();
    ownerHover_.reset();
    ownerHoverMark_ = 0;
    cameraBeforeTurn_.reset();
    cardShown_ = false;
    composed_ = {};
    shown_ = {};
    drawingFocus_ = kitFocus_ = {};
    focusDrawn_ = false;
    presentedState_ = {};
    presenting_ = false;
    ++presentation_;
    look_.setTones({});
    documents_.clear();
    scene_.clear();
    leaveTriangles();
    interaction_.reset();
    if (triangleMode()) {
        interaction_.setMode(model::SelectionMode::Face); // no mesh is left to select in
    }
    look_.sceneChanged();
    host_.clearModels();
    hasFramed_ = false;
    userMovedCamera_ = false;
    cameraBeforeIsolate_.reset();
    seenVisibility_ = ~u64(0);
    seenSelection_ = ~u64(0);
    seenFocus_.reset();
    host_.publishNodeStates({});
    hoveredId_ = 0;
    hoveredNode_.reset();
    hover_ = {0, 0};
    // The app labels what was under the pointer: it hears that nothing is, before anything else
    // about the file closed.
    hoveredPart_.reset();
    markHover_ = labelHover_ = 0;
    if (!saidHover_.empty()) {
        saidHover_.clear();
        emit(GeoEventHoverChanged, "", 0, GEO_NO_NODE);
    }
    // See-through and section belong to the file they were set on: the next starts without.
    seeThrough_ = seeThroughTarget_ = seeThroughFrom_ = 0.0f;
    section_ = {};
}

void Core::close() {
    closeAll();
    sceneChanged_ = true;
    requestFrame();
}

std::vector<annotate::OpenFile> Core::openFiles() const {
    std::vector<annotate::OpenFile> files(documents_.size());
    for (usize d = 0; d < documents_.size(); ++d) {
        files[d].facts = {fileName(documents_[d].path), documents_[d].sourceBytes,
                          documents_[d].sourceHash};
        files[d].ready = documents_[d].opened && scene_.document(u32(d)).hasModel();
    }
    return files;
}

// ---- annotate::Capabilities, for the kit

std::optional<u64> Core::readFaces(u32 document, const std::vector<u32>& definitions) {
    const u64 read = nextRead_++;
    if (document >= documents_.size() ||
        !host_.readFaces(read, documents_[document].path, definitions)) {
        return std::nullopt;
    }
    faceReads_.emplace_back(read, documents_[document].token);
    return read;
}

// What the kit draws on the model from now on, drawn with the drawings'.
void Core::setMarks(annotate::Marks marks) {
    (kitApart_ ? kitMarks_ : marks_) = std::move(marks);
    labelHistory_ = {}; // the items' places have changed
    mergeMarks();
}

// The kit's marks, then the drawings', as the renderer and the labels take them. With no drawings,
// the kit's are drawn as they are, never copied. Meshes are packed again only when they changed.
void Core::mergeMarks() {
    drawingsDirty_ = false;
    drawnItems_.clear();
    if (drawings_.empty()) {
        if (kitApart_) {
            marks_ = std::move(kitMarks_);
            kitMarks_ = {};
            kitApart_ = false;
        }
        kitItems_ = u32(marks_.items.size());
    } else {
        if (!kitApart_) {
            kitMarks_ = std::move(marks_);
            kitApart_ = true;
        }
        marks_ = kitMarks_;
        kitItems_ = u32(marks_.items.size());
        drawings_.build(scene_, marks_, drawnItems_);
    }
    markHover_ = 0;
    refocus();           // a session's focus and hover, on their items' new marks
    outlineEye_.reset(); // found again for the next frame
    std::vector<MarkSegment> scratch;
    const std::span<const MarkSegment> upload = marks_.uploaded(scratch);
    if (marksSent_ || !upload.empty()) {
        renderer_.syncMarks(upload);
        marksSent_ = !upload.empty();
    }
    if (marks_.meshRequest != meshRequest_) {
        requestMeshes();
    } else if (meshes_ && !meshesPacking_) {
        meshesAsMarks(); // the same meshes, whose looks and values may have changed
    }
}

void Core::setDrawing(std::string owner, u32 request, std::string_view text) {
    annotate::Drawing drawing;
    std::string error, report;
    if (annotate::readDrawing(text, drawing, error)) {
        report = drawings_.set(owner, std::move(drawing), scene_);
        drawingsDirty_ = true;
        requestFrame();
    } else {
        report = "{\"error\": ";
        json::writeString(report, error);
        report += "}";
    }
    // Whose it is, ahead of the rest.
    std::string said = "{\"owner\": ";
    json::writeString(said, owner);
    said += ", " + report.substr(1);
    emit(GeoEventDrawing, said.c_str(), 0, GEO_NO_NODE, request);
}

void Core::clearDrawings(std::string_view owner, std::string_view id) {
    // Its focus and hover go with the drawing.
    const auto gone = [&](const DrawnRef& ref) {
        return ref.owner == owner && (id.empty() || ref.drawing == id);
    };
    if (ownerFocus_ && gone(ownerFocus_->item)) {
        ownerFocus_.reset();
    }
    if (ownerHover_ && gone(*ownerHover_)) {
        ownerHover_.reset();
    }
    if (drawings_.clear(owner, id)) {
        drawingsDirty_ = true;
        requestFrame();
    }
}

void Core::setAppearance(std::string owner, u32 request, std::string_view text) {
    annotate::Appearance appearance;
    std::string error, report;
    if (annotate::readAppearance(text, appearance, error)) {
        report = appearances_.set(owner, std::move(appearance), scene_);
        appearancesDirty_ = true;
        requestFrame();
    } else {
        report = "{\"error\": ";
        json::writeString(report, error);
        report += "}";
    }
    std::string said = "{\"owner\": ";
    json::writeString(said, owner);
    said += ", " + report.substr(1);
    emit(GeoEventDrawing, said.c_str(), 0, GEO_NO_NODE, request);
}

void Core::clearAppearances(std::string_view owner, std::string_view id) {
    if (appearances_.clear(owner, id)) {
        appearancesDirty_ = true;
        requestFrame();
    }
}

std::string Core::describeMark(u32 mark) const {
    if (!drawnMark(mark)) {
        return hooks_->describe(mark);
    }
    const annotate::DrawnItem& drawn = drawnItems_[mark - kitItems_];
    std::string out = "{\"owner\": ";
    json::writeString(out, drawings_.owner(drawn.drawing));
    out += ", \"drawing\": ";
    json::writeString(out, drawings_.id(drawn.drawing));
    out += fmt(", \"item\": {}}}", drawn.item);
    return out;
}

void Core::clickMark(u32 mark) {
    if (!drawnMark(mark)) {
        hooks_->click(mark);
    }
}

void Core::setLabelHover(u32 mark) {
    if (mark != labelHover_) {
        labelHover_ = mark;
        requestFrame(); // its label shows
    }
}

void Core::setComposed(const annotate::Composed& composed) {
    if (composed != composed_) {
        composed_ = composed;
        look_.setTones(composed_.tones);
    }
    ++presentation_;
}

void Core::setPresentation(const annotate::Presentation& shown,
                           const annotate::DrawingFocus& drawing) {
    if (shown != shown_ || drawing != kitFocus_) {
        shown_ = shown;
        kitFocus_ = drawing;
        ++presentation_; // the meshes show by it too
        refocus();
    }
}

void Core::frame(const Aabb& box, const nav::Camera& looking, bool turnAbout) {
    if (turnAbout && !cameraBeforeTurn_) {
        cameraBeforeTurn_ = camera();
    }
    nav::Camera target = looking;
    nav::fit(target, box, viewport_, kFitMargin, insets_);
    flyTo(target);
    if (turnAbout) {
        orbit_.setVisibleBounds(box);
    }
}

void Core::setSection(const render::Section& section) {
    focusSection_ = section;
}

void Core::setExtraView(const std::optional<annotate::DetailView>& view) {
    extraView_ = view;
}

void Core::setCardShown(bool shown) {
    cardShown_ = shown;
    applyInsets();
}

void Core::emit(GeoEventKind kind, std::string_view message) {
    emit(kind, std::string(message).c_str());
}

GEO_FOR_SIZE void Core::facesRead(u64 read, const std::optional<std::array<u8, 16>>& sourceHash,
                                  const annotate::ReadFaces& faces) {
    const auto found = std::find_if(faceReads_.begin(), faceReads_.end(),
                                    [read](const auto& r) { return r.first == read; });
    if (found == faceReads_.end()) {
        return; // its file closed
    }
    const u64 token = found->second;
    faceReads_.erase(found);
    const auto document = std::find_if(documents_.begin(), documents_.end(),
                                       [token](const OpenDocument& d) { return d.token == token; });
    // Records from another version of the file name other faces: its faces stay unread.
    const bool same = document != documents_.end() &&
                      !(sourceHash && document->sourceHash && *sourceHash != *document->sourceHash);
    hooks_->facesRead(read, same ? faces : annotate::ReadFaces{});
}

annotate::LabelView Core::labelView(const render::ViewState& view) const {
    return annotate::LabelView{
        .camera = camera_,
        .viewport = viewport_,
        .pixelsPerPoint = pixelsPerPoint_,
        .sectionPlanes = {view.uniforms.sectionPlanes, view.uniforms.sectionPlaneCount},
        // An item lit from a count's list is laid out where it was: previewed as a focus, its pin
        // would leave the count and take the list from under the pointer; hovered, it would head
        // the count, which would move. Its parts still show the preview.
        .markFocus = countHover_ != 0 && markHover_ != 0 && drawingFocus_.markFocus == markHover_
                         ? 0
                         : drawingFocus_.markFocus,
        .markHover = countHover_ != 0   ? 0
                     : markHover_ != 0  ? markHover_
                     : labelHover_ != 0 ? labelHover_
                                        : ownerHoverMark_,
        .countHover = countHover_,
        .countLit = countHover_ != 0 ? markHover_ : 0,
        .focusDrawn = focusDrawn_,
        .style = look_.settings().style,
        .styleData = &look_.style(),
        .insets = insets_,
        .keepOut = overlayShown_ ? render::overlayAreas(viewport_, pixelsPerPoint_, overlayLayout())
                                 : std::array<simd_float4, 2>{},
        .detail = detailPlacement_ ? &*detailPlacement_ : nullptr,
    };
}

std::optional<render::DetailFrame> Core::placeDetail(const render::ViewState& view) {
    detailPlacement_.reset();
    if (const annotate::DetailView* shown = shownView()) {
        detailPlacement_ = annotate::placeDetail(*shown, labelView(view));
    }
    if (!detailPlacement_) {
        return std::nullopt;
    }
    return render::detailFrame(view, detailPlacement_->camera, detailPlacement_->rect,
                               marks_.reach(bounds_));
}

std::optional<render::PixelHit> Core::pixelAt(double x, double y) const {
    if (detailPlacement_) {
        const simd_float4 r = detailPlacement_->rect;
        if (x >= r.x && x < r.z && y >= r.y && y < r.w) {
            return std::nullopt;
        }
    }
    return renderer_.readPixel(int(x), int(y), depthDecoder_);
}

void Core::syncOutlines(const render::ViewState& view) {
    const FrameUniforms& u = view.uniforms;
    // A point, or in an orthographic view the way toward the eye.
    const simd_float4 eye = u.perspective != 0
                                ? simd_make_float4(u.eye.x, u.eye.y, u.eye.z, 1.0f)
                                : simd_make_float4(-u.forward.x, -u.forward.y, -u.forward.z, 0.0f);
    if (outlineEye_ && outlineEye_->x == eye.x && outlineEye_->y == eye.y &&
        outlineEye_->z == eye.z && outlineEye_->w == eye.w) {
        return;
    }
    outlineEye_ = eye;
    std::vector<MarkSegment> scratch;
    const std::span<const MarkSegment> upload =
        marks_.outlined({simd_make_double3(eye.x, eye.y, eye.z), u.perspective != 0}, scratch);
    if (outlinesSent_ || !upload.empty()) {
        renderer_.syncOutlines(upload);
        outlinesSent_ = !upload.empty();
    }
}

void Core::syncLabels(const render::ViewState& view) {
    // Nothing to lay out, and nothing laid out before to take away. Drawings' fixed text (labels)
    // is laid out too: without it here, a drawing with no pins showed no text in the view.
    if (marks_.texts.empty() && marks_.pins.empty() && marks_.labels.empty() &&
        labels_.glyphs.empty() && !detailPlacement_) {
        return;
    }
    annotate::LabelLayout next = annotate::layoutLabels(marks_, labelView(view), &labelHistory_);
    if (next == labels_) {
        return;
    }
    labels_ = std::move(next);
    renderer_.syncLabels(labels_.glyphs);
}

// Asks the host to pack the marks' meshes. Those drawn stay, as they were, until these are packed;
// with no meshes asked for, they go now.
void Core::requestMeshes() {
    if (marks_.meshRequest.empty()) {
        dropMeshes();
        return;
    }
    if (meshesPacking_) {
        host_.cancelImport(meshesPacking_->token);
        meshesPacking_.reset();
    }
    meshRequest_ = marks_.meshRequest;
    meshesPacking_.emplace();
    meshesPacking_->token = nextToken_++;
    meshesPacking_->document = std::make_shared<scene::Document>();
    meshesPacking_->askedAt = host_.now();
    meshesPacking_->document->setAnnotation(true);
    host_.packMeshes(meshesPacking_->token, meshRequest_);
}

void Core::dropMeshes() {
    if (meshesPacking_) {
        host_.cancelImport(meshesPacking_->token);
        meshesPacking_.reset();
    }
    forgetDrawnMeshes();
    meshRequest_.clear();
}

void Core::forgetDrawnMeshes() {
    if (meshes_) {
        meshes_.reset();
        look_.setMeshLooks({}, {});
        ++fieldsVersion_;
        sceneChanged_ = true;
        ++presentation_;
        requestFrame();
    }
}

void Core::meshesAsMarks() {
    meshes_->marks = marks_.meshes;
    meshes_->fields = marks_.fields;
    meshes_->kitItems = kitItems_;
    ++presentation_;
    ++fieldsVersion_;
}

// The meshes asked for are packed: drawn from now on, if the document is the one asked for, a part
// for each mesh, placed as many times as asked. Otherwise they are not drawn.
void Core::meshesPacked(const ImportResult& result) {
    MeshDocument packed = std::move(*meshesPacking_);
    meshesPacking_.reset();
    const scene::Document& document = *packed.document;
    bool whole = result.ok && document.hasModel() && document.isComplete() &&
                 document.model().definitionInfos.size() == marks_.meshes.size();
    for (u32 m = 0; whole && m < marks_.meshes.size(); ++m) {
        packed.meshOfOccurrence.insert(packed.meshOfOccurrence.end(), marks_.meshes[m].placements,
                                       m);
    }
    whole = whole && packed.meshOfOccurrence.size() == document.model().occurrences.size();
    for (u32 o = 0; whole && o < packed.meshOfOccurrence.size(); ++o) {
        whole = document.model().occurrences[o].definition == packed.meshOfOccurrence[o];
    }
    if (!whole) {
        if (traceLaunch_) {
            std::fprintf(stderr, "trace: annotation meshes not drawn: %s\n",
                         result.ok ? "the packed document is not the one asked for"
                                   : result.message.c_str());
        }
        forgetDrawnMeshes(); // the last request's, no longer the marks'
        return;
    }
    if (traceLaunch_) {
        std::fprintf(
            stderr,
            "trace: annotation meshes drawn: %zu meshes, %zu placed, %.1f ms after asked%s\n",
            marks_.meshes.size(), packed.meshOfOccurrence.size(),
            (host_.now() - packed.askedAt) * 1000.0, result.fromCache ? ", from the cache" : "");
    }
    packed.blobPath = result.blobPath;
    meshes_ = std::move(packed);
    meshesAsMarks();
    sceneChanged_ = true;
    requestFrame();
    // A new time step is a new pack, and a new cache file: kept to the cache's budget.
    evictCache();
}

// Brings the renderer's scene up to date, before the state that goes with it: the marks first,
// since a change to the layers can take meshes away or ask for others.
void Core::syncScene() {
    hooks_->syncDrawing();
    if (!sceneChanged_) {
        return;
    }
    sceneChanged_ = false;
    // Extensions' drawings' frames and appearances' targets resolve again, against the new scene.
    drawings_.sceneChanged();
    drawingsDirty_ = drawingsDirty_ || !drawings_.empty();
    appearances_.sceneChanged();
    appearancesDirty_ = appearancesDirty_ || !appearances_.empty();
    scopeRanges_.assign(hookScopes_.size(), std::nullopt); // hooks' targets, too
    scopeAddresses_.clear();
    if (meshes_) {
        renderer_.syncScene(drawnScene());
    } else {
        renderer_.syncScene(scene_);
    }
    if (traceLaunch_) {
        host_.traceMemory("scene synced");
    }
}

// What the renderer draws: the open files, then the annotation meshes, if any.
scene::Scene Core::drawnScene() const {
    scene::Scene drawn = scene_;
    if (meshes_) {
        drawn.addShared(meshes_->document);
    }
    return drawn;
}

// Each mesh occurrence's tone code: its item's tone, or, while another item is focused and the
// context is quiet, or another is hovered, the quiet look.
Core::MeshLooks Core::meshLooks() const {
    MeshLooks out;
    if (!meshes_) {
        return out;
    }
    out.paint.reserve(meshes_->meshOfOccurrence.size());
    for (const u32 m : meshes_->meshOfOccurrence) {
        const annotate::MarkMesh& mesh = meshes_->marks[m];
        if (drawnMesh(m)) {
            // A drawing's: its own colour or tone, at its own opacity, whatever the kit focuses;
            // the quiet look while a session focuses another item and asks it.
            const bool quiet = focusDrawn_ && drawingFocus_.quietMeshes &&
                               drawingFocus_.markFocus != mesh.mark + 1;
            out.paint.push_back(quiet        ? 0
                                : mesh.color ? annotate::Applied::kPaintColor | *mesh.color
                                             : annotate::Applied::kPaintTone |
                                                   annotate::toneCode(mesh.tone));
            const u8 alpha = u8(std::lround(std::clamp(mesh.opacity, 0.0f, 1.0f) * 255.0f));
            if (alpha != 255 && out.alpha.empty()) {
                out.alpha.assign(out.paint.size() - 1, 255);
            }
            if (!out.alpha.empty()) {
                out.alpha.push_back(alpha);
            }
            continue;
        }
        const bool quiet = drawingFocus_.quietMeshes && drawingFocus_.markFocus != mesh.mark + 1;
        out.paint.push_back(quiet ? 0
                                  : annotate::Applied::kPaintTone | annotate::toneCode(mesh.tone));
        if (!out.alpha.empty()) {
            out.alpha.push_back(255);
        }
    }
    return out;
}

// Sizes the renderer's copy of the state for the meshes too, which no one can hide or select;
// while another item is focused, they take the context: ghosted in glass, gone in hidden. A mesh
// whose item doesn't show it now, by its disclosure, is gone.
void Core::presentMeshes(model::FaceState& state) const {
    std::vector<u32> faces = scene_.faceCounts();
    const usize first = faces.size();
    const format::SegmentView& model = meshes_->document->model();
    for (const format::OccurrenceRecord& occurrence : model.occurrences) {
        faces.push_back(model.definitionInfos[occurrence.definition].faceCount);
    }
    state.resize(faces);
    const u8 context = drawingFocus_.meshContext;
    for (usize o = 0; o < meshes_->meshOfOccurrence.size(); ++o) {
        const u32 m = meshes_->meshOfOccurrence[o];
        const annotate::MarkMesh& mesh = meshes_->marks[m];
        const u32 mark = mesh.mark;
        if (drawnMesh(m)) {
            // A drawing's: fainter as its opacity says, none of the kit's focus; coloured by its
            // field, if it has one. While a session focuses another item, it takes the context
            // that asks, and the quiet look leaves its field.
            const bool aside = focusDrawn_ && drawingFocus_.markFocus != mark + 1;
            if (o < meshFieldOf_.size() && meshFieldOf_[o] != MeshFields::kNone &&
                !(aside && drawingFocus_.quietMeshes)) {
                state.setField(u32(first + o));
            }
            // See-through below an opacity of 1, and clicked through to what lies behind, as a
            // ghost is (protocol-2.md, "A mesh"): unlike a part faded by an appearance, which the
            // pointer still finds.
            const u8 own = mesh.opacity <= 0.0f  ? kStateHidden
                           : mesh.opacity < 1.0f ? kStateGhost
                                                 : 0;
            const u8 flag = aside && context == kStateHidden ? kStateHidden
                            : aside && own == 0              ? context
                                                             : own;
            if (flag != 0) {
                state.set({u32(first + o), model::Target::kWholeOccurrence}, flag, true);
            }
            state.setDrawn(u32(first + o), mesh.drawn); // its cap, edges and outline
            continue;
        }
        const u8 flag = mark >= marks_.items.size() ||
                                annotate::shownNow(marks_.items[mark], mark,
                                                   drawingFocus_.markFocus) != annotate::Shown::All
                            ? kStateHidden
                        : drawingFocus_.markFocus != mark + 1 ? context
                                                              : 0;
        if (flag != 0) {
            state.set({u32(first + o), model::Target::kWholeOccurrence}, flag, true);
        }
    }
}

// Clicking an item's mark focuses the item, and clicking the focused item's leaves it.
// A click on a pin or its label focuses its item, as one on its marks does; one on a count frames
// its items' pins, which part as the view comes closer.
void Core::clickLabel(const annotate::LabelHit& hit) {
    if (hit.count <= 1) {
        clickMark(hit.mark);
        return;
    }
    // A count brings the view nearer its items, looking the same way, by as much as parts them;
    // one of items on one spot, which no nearer view parts, focuses the first of them, and the
    // keys step through the rest.
    if (hit.zoom <= 0.0f) {
        clickMark(hit.mark);
        return;
    }
    const Vec3 middle = hit.anchors.center();
    const Vec3 forward = camera_.forward(), right = camera_.right(), up = camera_.up();
    const double depth = std::max(simd_dot(middle - camera_.position, forward), 1e-6);
    const double halfHeight = camera_.halfHeightAt(depth) / double(hit.zoom);
    nav::Camera target = camera_;
    target.orthoHalfHeight = halfHeight;
    target.focusDistance = camera_.perspective ? depth / double(hit.zoom) : depth;
    // Its middle in the middle of the clear area, as a fit puts it.
    const double worldPerPixel = 2.0 * halfHeight / viewport_.height;
    const double shiftRight = (insets_.left - insets_.right) * 0.5 * worldPerPixel;
    const double shiftUp = (insets_.bottom - insets_.top) * 0.5 * worldPerPixel;
    target.position = middle - forward * target.focusDistance - right * shiftRight - up * shiftUp;
    flyTo(target);
}

// The person's state and looks for the renderer, with what the layers tone, or the focus shows,
// over them: recomposed when the layers or the focus change, or the scene does while something is
// toned; the copy made again when either it or your state changes.
void Core::syncStateAndLooks() {
    hooks_->syncAppearance();
    if (drawingsDirty_) {
        mergeMarks();
    }
    if (appearancesDirty_) {
        appearancesDirty_ = false;
        annotate::Applied applied = appearances_.compose(scene_);
        if (applied != applied_) {
            applied_ = std::move(applied);
            const bool faceTones =
                std::any_of(applied_.faces.begin(), applied_.faces.end(),
                            [](const annotate::Applied::Face& face) { return face.tone != 0; });
            look_.setApplied(applied_.paint, applied_.alpha, faceTones);
            ++presentation_;
        }
    }
    // Drawn meshes' fields, found again at their packed vertices only when the fields or the
    // packed meshes change.
    if (fieldsAt_ != fieldsVersion_) {
        fieldsAt_ = fieldsVersion_;
        MeshFields fields = meshes_ ? meshFields(meshes_->marks, meshes_->fields,
                                                 *meshes_->document, meshes_->meshOfOccurrence)
                                    : MeshFields{};
        meshFieldOf_ = fields.ofOccurrence;
        look_.setMeshFields(std::move(fields));
        ++presentation_;
    }
    const model::FaceState& own = interaction_.state();
    if (presentedAt_ != presentation_ || composedFrom_ != own.version()) {
        presentedAt_ = presentation_;
        composedFrom_ = own.version();
        const annotate::Presentation& shown = shown_;
        const bool wasPresenting = presenting_;
        // The meshes are drawn after the scene, so the state the renderer has must reach them.
        presenting_ =
            meshes_ || annotate::needsCopy(own, composed_, shown) || applied_.changesState();
        if (presenting_) {
            presentedState_ = own;
            annotate::present(presentedState_, composed_, shown);
            annotate::apply(presentedState_, applied_); // extensions' over the kit's
            if (meshes_) {
                presentMeshes(presentedState_);
            }
        } else if (wasPresenting) {
            presentedState_ = {}; // its memory back
        }
        MeshLooks looks = meshLooks();
        look_.setMeshLooks(std::move(looks.paint), std::move(looks.alpha));
    }
    renderer_.syncState(presenting_ ? presentedState_ : own);
    look_.apply(renderer_, scene_);
}


void Core::openFile(const std::string& path, bool add) {
    if (!add) {
        closeAll();
    }
    const u32 index = scene_.addDocument();
    OpenDocument& document = documents_.emplace_back();
    document.token = nextToken_++;
    document.path = path;
    document.started = host_.now();
    emit(GeoEventLoading, fileName(path).c_str(), index);
    sceneChanged_ = true;
    requestFrame();
    // The import can take seconds, and the core must keep drawing meanwhile.
    host_.startImport(document.token, path);
}

void Core::addSegment(u64 token, const std::shared_ptr<scene::Segment>& segment) {
    if (meshesPacking_ && token == meshesPacking_->token) {
        std::string error;
        if (!meshesPacking_->document->add(segment, error)) {
            host_.cancelImport(token);
            meshesPacked(ImportResult(false, false, error, {}));
        }
        return;
    }
    const std::optional<u32> index = documentOf(token);
    if (!index) {
        return;
    }
    scene::Document& document = scene_.document(*index);
    const bool hadModel = document.hasModel();
    std::string error;
    if (!document.add(segment, error)) {
        emit(GeoEventFailed, error.c_str(), *index);
        return;
    }
    sceneChanged_ = true;
    if (!hadModel && document.hasModel()) {
        interaction_.sceneChanged();
        look_.sceneChanged();
        // The summary first, which says whether a mesh is open, for triangle mode, so the model's
        // arrival finds it.
        publishedStateVersion_ = ~u64(0);
        publishState();
        publishModel(*index);
    }
    if (!hasFramed_) {
        frameScene(true);
    } else if (!hadModel && document.hasModel()) {
        visibilityChanged(); // a file added to what is shown
    }
    requestFrame();
}

void Core::publishModel(u32 index) {
    for (const std::shared_ptr<scene::Segment>& segment : scene_.document(index).segments()) {
        if (segment->view().hasModel()) {
            host_.publishModel(index, segment);
        }
    }
    emit(GeoEventModelReady, "", index);
}

void Core::importProgress(u64 token, u32 done, u32 total) {
    if (const std::optional<u32> index = documentOf(token)) {
        emit(GeoEventProgress, "", *index, GEO_NO_NODE, done, total);
    }
}

// Takes new scene bounds, and frames them unless the user has already moved the camera.
void Core::frameScene(bool reset) {
    const std::optional<Aabb> current = scene_.bounds();
    if (!current) {
        return;
    }
    bounds_ = *current;
    if (reset) {
        resetCamera();
        hasFramed_ = true;
    } else if (!userMovedCamera_) {
        nav::fit(camera_, bounds_, viewport_, kFitMargin, insets_);
    }
    visibilityChanged();
}

// Keeps the cache within its budget, sparing what is open.
void Core::evictCache() {
    std::vector<std::string> keep;
    for (const OpenDocument& open : documents_) {
        if (!open.blobPath.empty()) {
            keep.push_back(open.blobPath);
        }
    }
    if (meshes_ && !meshes_->blobPath.empty()) {
        keep.push_back(meshes_->blobPath);
    }
    host_.evictCache(std::move(keep));
}

void Core::importFinished(u64 token, const ImportResult& result) {
    if (meshesPacking_ && token == meshesPacking_->token) {
        meshesPacked(result);
        return;
    }
    const std::optional<u32> index = documentOf(token);
    if (!index) {
        return; // closed, or replaced by another file
    }
    OpenDocument& document = documents_[*index];
    document.importing = false;
    navigated();
    if (!result.ok) {
        emit(GeoEventFailed, result.message.c_str(), *index);
        return;
    }
    document.blobPath = result.blobPath;
    document.opened = true;
    document.sourceBytes = result.sourceBytes;
    document.sourceHash = result.sourceHash;
    if (!result.fromCache) {
        evictCache();
    }
    hooks_->fileOpened();
    frameScene(false); // estimated bounds become exact now that all geometry is here
    if (seeThroughTarget_ > 0.0f) {
        classifyShells(); // the shell is found again for the scene as it is now
    }
    requestFrame();
    if (traceLaunch_) {
        std::fprintf(stderr, "trace: scene ready %.1f ms after opening\n",
                     (host_.now() - document.started) * 1e3);
    }
    if (std::none_of(documents_.begin(), documents_.end(),
                     [](const OpenDocument& open) { return open.importing; })) {
        emit(GeoEventSceneReady, "", *index);
    }
}

// The view moved: refinement and full detail wait until it has been still a moment.
void Core::navigated() {
    lastNavigation_ = host_.now();
    host_.scheduleRefinement(kRefineDelaySeconds);
}

void Core::refinementDue() {
    if (detailReduced_) {
        requestFrame(); // in full
    }
    refine();
}

// Asks for finer geometry where the settled view shows more than half a pixel of chord error.
void Core::refine() {
    if (refining_) {
        return;
    }
    for (u32 index = 0; index < documents_.size(); ++index) {
        if (!documents_[index].importing && refineDocument(index)) {
            return;
        }
    }
}

bool Core::refineDocument(u32 index) {
    const scene::Document& document = scene_.document(index);
    if (!document.hasModel() || document.model().modelInfo.empty()) {
        return false;
    }
    const format::SegmentView& model = document.model();
    const format::ModelInfo& info = model.modelInfo[0];
    const render::RefinementPolicy policy{info.linearDeflection,
                                          std::min(info.maxLevel, refinementLimit_), 0.5};
    if (policy.linearDeflection <= 0.0) {
        return false;
    }

    std::vector<render::PlacedExtent> placed;
    placed.reserve(model.occurrences.size());
    for (const format::OccurrenceRecord& occurrence : model.occurrences) {
        const format::DefinitionInfo& definition = model.definitionInfos[occurrence.definition];
        const std::array<float, 12>& t = occurrence.transform;
        const simd_double3 lo = {definition.boundsMin[0], definition.boundsMin[1],
                                 definition.boundsMin[2]};
        const simd_double3 hi = {definition.boundsMax[0], definition.boundsMax[1],
                                 definition.boundsMax[2]};
        const simd_double3 c = (lo + hi) * 0.5;
        const Vec3 center = {t[0] * c.x + t[3] * c.y + t[6] * c.z + t[9],
                             t[1] * c.x + t[4] * c.y + t[7] * c.z + t[10],
                             t[2] * c.x + t[5] * c.y + t[8] * c.z + t[11]};
        placed.push_back({center, simd_length(hi - lo) * 0.5, occurrence.definition});
    }
    const std::vector<u32> needed =
        render::neededLevels(placed, model.definitionInfos.size(), camera_, viewport_, policy);

    std::vector<u32>& requested = documents_[index].requestedLevels;
    requested.resize(needed.size(), 0);
    u32 level = 0;
    std::vector<u32> definitions;
    for (u32 d = 0; d < needed.size(); ++d) {
        const format::DefinitionRecord* geometry = document.geometry(d);
        const u32 have = std::max(requested[d], geometry ? geometry->level : 0);
        // A flat definition is exact already: meshing it finer gives the same triangles.
        if (needed[d] <= have || (geometry && (geometry->flags & kDefinitionFlat) != 0)) {
            continue;
        }
        // The finest level needed goes first: it is what the view is closest to.
        if (needed[d] > level) {
            level = needed[d];
            definitions.clear();
        }
        if (needed[d] == level) {
            definitions.push_back(d);
        }
    }
    if (definitions.empty()) {
        return false;
    }
    for (const u32 d : definitions) {
        requested[d] = level;
    }
    refining_ = true;
    if (traceLaunch_) {
        std::fprintf(stderr, "trace: refining %zu definitions to level %u\n", definitions.size(),
                     level);
        host_.traceMemory("refinement started");
    }
    host_.startRefinement(documents_[index].token, documents_[index].path, level,
                          std::move(definitions));
    return true;
}

void Core::refinementFinished(u64 token, bool ok, u32 definitions, u32 level, double started) {
    if (!documentOf(token)) {
        return;
    }
    refining_ = false;
    if (traceLaunch_) {
        host_.traceMemory("refinement finished");
        std::fprintf(stderr, "trace: refined %u definitions to level %u in %.1f ms%s\n",
                     definitions, level, (host_.now() - started) * 1e3, ok ? "" : " (failed)");
    }
    if (ok) {
        refine(); // there may be more to do at coarser levels
    }
}

// Counts for the app, refreshed when the state changes rather than every frame.
void Core::publishState() {
    const model::FaceState& state = interaction_.state();
    if (state.version() == publishedStateVersion_) {
        return;
    }
    publishedStateVersion_ = state.version();
    Summary summary;
    for (u32 o = 0; o < state.occurrenceCount(); ++o) {
        summary.selectedOccurrences += state.anyFace(o, kStateSelected) ? 1 : 0;
        summary.hiddenOccurrences += state.anyFace(o, kStateHidden) ? 1 : 0;
    }
    const auto [occurrences, faces] = interaction_.selectionCounts();
    const std::optional<model::NodeRef> focus = interaction_.focus();
    summary.selection = {occurrences,
                         faces,
                         focus ? focus->document : 0,
                         focus ? focus->node : GEO_NO_NODE,
                         u32(interaction_.mode()),
                         u32(triangles_.size()),
                         hasMeshes()};
    host_.publishSummary(summary);
}

// Finds the shell that see-through fades, from 14 small views of occurrence ids, in two rounds.
// Each separate assembly is classified on its own, framed alone and with the others left out, so a
// row of motors or two belt axes side by side each come out as they would alone. Then, level by
// level, so is each sub-assembly inside them: a motor bolted to a belt axis's plate is judged as a
// motor, not beside the whole axis, where the plate and rail do nearly all the hiding. A part is
// shell if any level finds it so. Runs once, when see-through is first asked for, and again after
// the scene changes. The views are read back at once on the Mac, and frames later in the browser,
// where every group's views of a round are in flight together.
void Core::classifyShells() {
    const std::optional<Aabb> sceneBounds = scene_.bounds();
    if (!sceneBounds || !scene_.hasGeometry()) {
        return;
    }
    ShellClassification& c = classifying_.emplace();
    c.generation = ++classifyGeneration_;
    c.started = host_.now();
    // Each occurrence's name and world bounds: the geometry's own once it has arrived, else the
    // estimate the structure gave. And each document's tree, its rows and occurrences numbered
    // after the documents before it.
    std::vector<render::ShellPart>& parts = c.parts;
    parts.reserve(scene_.occurrenceCount());
    for (u32 d = 0; d < scene_.documentCount(); ++d) {
        const scene::Document& document = scene_.document(d);
        if (!document.hasModel()) {
            continue;
        }
        const format::SegmentView& model = document.model();
        const u32 base = u32(parts.size()), rowBase = u32(c.rows.size());
        for (const format::NodeRecord& node : model.nodes) {
            c.rows.push_back({base + node.firstOccurrence, base + node.occurrenceEnd,
                              rowBase + node.subtreeEnd,
                              node.kind == u32(format::NodeKind::Assembly)});
        }
        for (const format::OccurrenceRecord& o : model.occurrences) {
            // An unnamed body goes by its part's name: one part of four planet gears is four
            // bodies, and only the part says they are gears.
            u32 named = o.node;
            while (model.nodes[named].nameLength == 0 &&
                   model.nodes[named].parent != format::kNoParent) {
                named = model.nodes[named].parent;
            }
            const format::NodeRecord& node = model.nodes[named];
            const std::string_view name(model.strings.data() + node.nameOffset, node.nameLength);
            const format::DefinitionInfo& info = model.definitionInfos[o.definition];
            const format::DefinitionRecord* geometry = document.geometry(o.definition);
            const std::array<float, 3>& lo =
                geometry != nullptr ? geometry->boundsMin : info.boundsMin;
            const std::array<float, 3>& hi =
                geometry != nullptr ? geometry->boundsMax : info.boundsMax;
            Aabb box{simd_make_double3(INFINITY, INFINITY, INFINITY),
                     simd_make_double3(-INFINITY, -INFINITY, -INFINITY)};
            for (int corner = 0; corner < 8; ++corner) {
                const double x = (corner & 1) ? hi[0] : lo[0];
                const double y = (corner & 2) ? hi[1] : lo[1];
                const double z = (corner & 4) ? hi[2] : lo[2];
                const std::array<float, 12>& t = o.transform;
                const Vec3 p = simd_make_double3(t[0] * x + t[3] * y + t[6] * z + t[9],
                                                 t[1] * x + t[4] * y + t[7] * z + t[10],
                                                 t[2] * x + t[5] * y + t[8] * z + t[11]);
                box.min = simd_min(box.min, p);
                box.max = simd_max(box.max, p);
            }
            parts.push_back({name, box, u64(d) << 32 | o.definition});
        }
    }

    // The groups: each assembly of two or more parts, the largest first; past kMaxShellGroups the
    // rest are classified together. A part alone has nothing inside it to show.
    constexpr usize kMaxShellGroups = 16;
    std::vector<Aabb> boxes(parts.size());
    for (usize p = 0; p < parts.size(); ++p) {
        boxes[p] = parts[p].bounds;
    }
    const std::vector<u32> component = render::clusterParts(boxes);
    const u32 componentCount =
        component.empty() ? 0 : *std::max_element(component.begin(), component.end()) + 1;
    std::vector<u32> size(componentCount, 0);
    for (const u32 k : component) {
        ++size[k];
    }
    std::vector<u32> order;
    for (u32 k = 0; k < componentCount; ++k) {
        if (size[k] >= 2) {
            order.push_back(k);
        }
    }
    std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) { return size[a] > size[b]; });
    std::vector<u32> groupOfComponent(componentCount, 0);
    for (usize i = 0; i < order.size(); ++i) {
        groupOfComponent[order[i]] = u32(std::min(i, kMaxShellGroups)) + 1;
    }
    std::vector<u32> groupOf(parts.size(), 0);
    for (usize p = 0; p < parts.size(); ++p) {
        groupOf[p] = groupOfComponent[component[p]];
    }
    c.found.assign(parts.size(), 0);
    if (order.empty()) {
        // No part touches another, so none has anything inside it: the whole file turns to glass.
        c.found.assign(parts.size(), 1);
        look_.setShells(c.found);
        classifying_.reset();
        requestFrame();
        return;
    }

    // The views draw what the renderer has: geometry that arrived since the last frame included.
    syncScene();
    syncStateAndLooks();
    classifyShellLevel(std::move(groupOf));
}

// Starts one level: its groups, from each occurrence's group numbered from 1, each framed alone.
void Core::classifyShellLevel(std::vector<u32> groupOf) {
    ShellClassification& c = *classifying_;
    const u32 count = groupOf.empty() ? 0 : *std::max_element(groupOf.begin(), groupOf.end());
    c.groupOf = std::move(groupOf);
    c.local.assign(c.parts.size(), 0);
    c.groups.assign(count, ShellGroup{});
    for (usize p = 0; p < c.parts.size(); ++p) {
        const u32 group = c.groupOf[p];
        if (group == 0) {
            continue;
        }
        ShellGroup& g = c.groups[group - 1];
        c.local[p] = u32(g.members.size());
        g.bounds = g.members.empty() ? c.parts[p].bounds
                                     : Aabb{simd_min(g.bounds.min, c.parts[p].bounds.min),
                                            simd_max(g.bounds.max, c.parts[p].bounds.max)};
        g.members.push_back(u32(p));
        g.parts.push_back(c.parts[p]);
    }
    renderer_.setShellGroups(c.groupOf);
    requestShellViews(false);
}

void Core::requestShellViews(bool excludeShells) {
    ShellClassification& c = *classifying_;
    c.secondRound = excludeShells;
    c.arrived = 0;
    const u32 round = ++c.round;
    const std::vector<Vec3> directions = render::shellViewDirections();
    c.expected = u32(c.groups.size() * directions.size());
    for (ShellGroup& g : c.groups) {
        g.counts = render::ShellCounts(u32(g.parts.size()));
    }
    const nav::Viewport square{double(kShellViewSize), double(kShellViewSize)};
    const u64 generation = c.generation;
    for (u32 group = 0; group < u32(c.groups.size()); ++group) {
        const Aabb bounds = c.groups[group].bounds;
        const double radius = std::max(bounds.radius(), 1e-9);
        for (const Vec3 direction : directions) {
            nav::Camera view;
            const Vec3 up = std::abs(direction.z) > 0.9 ? simd_make_double3(0, 1, 0)
                                                        : simd_make_double3(0, 0, 1);
            view.lookAt(bounds.center() - direction * (2.0 * radius), bounds.center(), up);
            view.orthoHalfHeight = radius;
            render::ViewState state = render::makeView(view, square, bounds);
            state.uniforms.excludeShells = excludeShells ? 1 : 0;
            state.uniforms.classifyGroup = group + 1;
            renderer_.requestOccurrenceIds(state, kShellViewSize,
                                           [this, alive = std::weak_ptr<int>(alive_), generation,
                                            round, group](render::OccurrenceIds ids) {
                                               if (alive.lock()) {
                                                   shellViewArrived(generation, round, group, ids);
                                               }
                                           });
            // On the Mac each view arrives within the call, and the last may have ended this round
            // and gone on to the next.
            if (!classifying_ || classifying_->generation != generation ||
                classifying_->round != round) {
                return;
            }
        }
    }
}

void Core::shellViewArrived(u64 generation, u32 round, u32 group,
                            const render::OccurrenceIds& ids) {
    if (!classifying_ || classifying_->generation != generation || classifying_->round != round) {
        return; // a newer classification or round, or the scene it measured is gone
    }
    ShellClassification& c = *classifying_;
    // Ids name occurrences in global order, plus one: counted by their index in the group.
    const auto toLocal = [&](std::span<const u32> in) {
        std::vector<u32> out(in.size(), 0);
        for (usize i = 0; i < in.size(); ++i) {
            const u32 id = in[i];
            if (id != 0 && id <= c.groupOf.size() && c.groupOf[id - 1] == group + 1) {
                out[i] = c.local[id - 1] + 1;
            }
        }
        return out;
    };
    if (group < c.groups.size()) {
        c.groups[group].counts.accumulate(toLocal(ids.front), toLocal(ids.behind));
    }
    if (++c.arrived < c.expected) {
        return;
    }

    std::vector<render::ShellScore> scores;
    std::vector<render::ShellScore>* traced = traceLaunch_ ? &scores : nullptr;
    const auto trace = [&](const char* round, u32 g) {
        if (traced == nullptr) {
            return;
        }
        for (usize p = 0; p < scores.size(); ++p) {
            const render::ShellScore& s = scores[p];
            const std::string_view name = c.groups[g].parts[p].name;
            std::fprintf(stderr,
                         "trace: shell %u.%s group %u %-28.*s exposure %.2f occlusion %.2f "
                         "share %.3f hiding %.3f wraps %d%s\n",
                         c.level, round, g + 1, int(name.size()), name.data(), s.exposure,
                         s.occlusion, s.share, s.hiding, int(s.wraps), s.shell ? "  SHELL" : "");
        }
    };
    if (!c.secondRound) {
        for (u32 g = 0; g < u32(c.groups.size()); ++g) {
            const ShellGroup& group_ = c.groups[g];
            const std::vector<u8> first =
                render::decideShell(group_.counts, group_.parts, 0.3, traced);
            trace("1", g);
            for (usize p = 0; p < first.size(); ++p) {
                c.found[group_.members[p]] |= first[p];
            }
        }
        look_.setShells(c.found);
        // A second layer, with what is shell so far left out, must hide inner parts decisively,
        // so the mechanism stays solid.
        const bool any = std::any_of(c.groups.begin(), c.groups.end(), [&](const ShellGroup& g) {
            return std::any_of(g.members.begin(), g.members.end(),
                               [&](u32 o) { return c.found[o] != 0; });
        });
        if (any) {
            look_.apply(renderer_, scene_);
            requestShellViews(true);
            return;
        }
    } else {
        for (u32 g = 0; g < u32(c.groups.size()); ++g) {
            const ShellGroup& group_ = c.groups[g];
            const std::vector<u8> second =
                render::decideShell(group_.counts, group_.parts, 0.5, traced);
            trace("2", g);
            // Something of each assembly stays solid, or its second layer is not taken.
            usize solid = 0;
            for (usize p = 0; p < second.size(); ++p) {
                solid += (c.found[group_.members[p]] | second[p]) == 0 ? 1 : 0;
            }
            if (solid == 0) {
                continue;
            }
            for (usize p = 0; p < second.size(); ++p) {
                c.found[group_.members[p]] |= second[p];
            }
        }
        look_.setShells(c.found);
    }
    shellLevelDone();
}

// After a level's rounds: the next level inside it, or the end. A level is classified whole or
// not at all, so copies of one assembly always come out alike.
void Core::shellLevelDone() {
    constexpr u32 kMaxNestedLevels = 4;
    constexpr u32 kMaxNestedGroups = 64;
    ShellClassification& c = *classifying_;
    if (c.level < kMaxNestedLevels) {
        std::vector<u32> next = render::nestedGroups(c.rows, c.groupOf);
        const u32 count = next.empty() ? 0 : *std::max_element(next.begin(), next.end());
        if (count > 0 && c.nestedGroups + count <= kMaxNestedGroups) {
            ++c.level;
            c.nestedGroups += count;
            classifyShellLevel(std::move(next));
            return;
        }
    }
    // Nothing anywhere covers anything, as in a row of nuts: rather than T doing nothing, the
    // whole file turns to glass, its front faces faint over its far walls, bores and pockets.
    if (std::none_of(c.found.begin(), c.found.end(), [](u8 shell) { return shell != 0; })) {
        c.found.assign(c.found.size(), 1);
        look_.setShells(c.found);
    }
    if (traceLaunch_) {
        std::fprintf(stderr, "trace: shell classified in %.1f ms, %u levels, %u sub-assemblies\n",
                     (host_.now() - c.started) * 1e3, c.level + 1, c.nestedGroups);
    }
    classifying_.reset();
    requestFrame();
}

render::OverlayLayout Core::overlayLayout() const {
    render::OverlayLayout layout;
    if (look_.style().dark) {
        layout.ink = render::kOverlayInkOnDark;
    }
    return layout;
}

render::ViewState Core::frameView() const {
    render::ViewState view = render::makeView(camera_, viewport_, marks_.reach(bounds_));
    view.uniforms.hoverFirst = hover_.first;
    view.uniforms.markFocus = drawingFocus_.markFocus;
    view.uniforms.markFocusDrawn = focusDrawn_ ? 1 : 0;
    render::setLitColors(view.uniforms, applied_.litColors);
    view.uniforms.hoverEnd = hover_.second;
    view.uniforms.ghostPickable = tool_ == GeoToolGhost ? 1 : 0;
    view.uniforms.hoverHides = tool_ == GeoToolHide ? 1 : 0;
    view.uniforms.aoRadius = float(0.025 * simd_length(bounds_.max - bounds_.min));
    view.uniforms.aoSamples = 12;
    // The focused item's section, else a session's, else yours.
    render::applySection(focusSection_.any() ? focusSection_
                         : ownerSection_     ? ownerSection_->section
                                             : section_,
                         bounds_, view.uniforms);
    view.uniforms.seeThrough = seeThrough_;
    // Nothing to cast a shadow, so none: the sheet would otherwise read a mask no pass wrote, and
    // the Mac's empty window came out shadow blue where the page's is paper.
    if (!scene_.hasGeometry()) {
        view.uniforms.shadowVisibility = 0.0f;
    }
    return view;
}

std::optional<Frame> Core::frame() {
    // The surface under a still pointer changes as the camera moves, so hover is checked here too.
    updateHover();
    if (pointerMoved_) {
        pointerMoved_ = false;
        if ((reports_ & GeoReportPointer) != 0 && cursorInside_) {
            emitPointer("move", cursorX_, cursorY_, GeoButtonNone);
        }
    }
    takeTriangleAnswer();
    if (!heldPicks_.empty()) {
        answerPicks();
        // Asking again reads the ids around the pick's point from the next frame: one is drawn.
        needsFrame_ = needsFrame_ || !heldPicks_.empty();
    }
    const double now = host_.now();
    if (seeThrough_ != seeThroughTarget_) {
        const double t = std::clamp((now - seeThroughStart_) / kSeeThroughSeconds, 0.0, 1.0);
        seeThrough_ = seeThroughFrom_ + (seeThroughTarget_ - seeThroughFrom_) * float(nav::ease(t));
        if (t >= 1.0) {
            seeThrough_ = seeThroughTarget_;
        }
        needsFrame_ = true;
        lastActivity_ = now;
    }
    hookDeadlines(now);
    if (flight_.active()) {
        camera_ = flight_.at(now);
        orbit_.navigated();
        needsFrame_ = true;
        lastActivity_ = now;
        if (!flight_.active()) {
            navigated();
        }
    }
    if (!needsFrame_) {
        if (now - lastActivity_ > kLingerSeconds) {
            host_.runFrames(false);
        }
        return std::nullopt;
    }
    needsFrame_ = false;
    reportCamera();
    syncScene();
    syncStateAndLooks();
    publishSwatches();
    const bool heavy = renderer_.sceneTriangles() > detailTriangles_ ||
                       renderer_.sceneEdgeSegments() > detailEdgeSegments_;
    detailReduced_ = heavy && (flight_.active() || now - lastNavigation_ < kRefineDelaySeconds);
    renderer_.setReducedDetail(detailReduced_);
    publishState();

    Frame frame;
    frame.started = now;
    frame.view = frameView();
    frame.view.serial = ++frames_;
    frame.inputTime = pendingInputTime_;
    pendingInputTime_ = 0.0;
    depthDecoder_ = frame.view.depth;
    frame.detail = placeDetail(frame.view);
    syncOutlines(frame.view);
    syncLabels(frame.view);
    if (scene_.hasGeometry() && overlayShown_) {
        frame.overlay = render::makeOverlay(camera_, viewport_, frame.view.uniforms.viewRotation,
                                            pixelsPerPoint_, renderer_.glyphAdvance(), cubeHover_,
                                            overlayLayout());
    }
    return frame;
}

std::vector<u8> Core::snapshot(bool withOverlay) {
    syncScene();
    syncStateAndLooks();
    const render::ViewState view = frameView();
    const std::optional<render::DetailFrame> detail = placeDetail(view);
    syncOutlines(view);
    syncLabels(view);
    render::Overlay overlay;
    if (withOverlay && scene_.hasGeometry() && overlayShown_) {
        overlay =
            render::makeOverlay(camera_, viewport_, view.uniforms.viewRotation, pixelsPerPoint_,
                                renderer_.glyphAdvance(), cubeHover_, overlayLayout());
    }
    return renderer_.renderOffscreen(view, &overlay, detail ? &*detail : nullptr);
}

} // namespace geo::engine
