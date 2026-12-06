#include "core/core.h"

#include "annotate/detail.h"
#include "annotate/focus.h"
#include "base/fmt.h"
#include "base/for_size.h"
#include "base/json.h"
#include "base/trace.h"
#include "model/visibility.h"
#include "render/refinement.h"
#include "render/shell.h"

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
      traceLaunch_(traceEnabled()) {
    layers_.setMeshesDrawn(host_.packsMeshes());
}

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
        return marks_.meshes[*mesh].mark + 1;
    }
    return id >= kMarkIdBase && id < kCubeIdBase && id - kMarkIdBase < marks_.items.size()
               ? id - kMarkIdBase + 1
               : 0;
}

// The mesh a pick id falls on, as its place in marks_.meshes: the meshes' ids follow the scene's.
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

// What hover lights up: a tree row the pointer is over, or else the surface under the pointer.
void Core::refreshHover() {
    const std::pair<u32, u32> range =
        hoveredNode_ ? interaction_.nodeRange(*hoveredNode_) : interaction_.hoverRange(hoveredId_);
    if (range != hover_) {
        hover_ = range;
        requestFrame();
    }
    // The app labels what is under the pointer, so it hears when that changes, not per frame:
    // an item, a part, or nothing.
    std::optional<std::pair<model::NodeRef, u32>> part;
    if (!hoveredNode_ && !hoveredItem_) {
        part = interaction_.partAt(hoveredId_);
    }
    hoveredPart_ = part;
    std::string said;
    if (hoveredItem_) {
        said = "{\"layer\": ";
        json::writeString(said, hoveredItem_->layer);
        said += ", \"item\": ";
        json::writeString(said, hoveredItem_->item);
        said += "}";
    } else if (part) {
        said = fmt("{} {} {}", part->first.document, part->first.node, part->second);
    }
    if (said == saidHover_) {
        return;
    }
    saidHover_ = said;
    if (hoveredItem_) {
        emit(GeoEventHoverChanged, said.c_str());
    } else if (part) {
        emit(GeoEventHoverChanged, "", part->first.document, part->first.node, part->second);
    } else {
        emit(GeoEventHoverChanged, "", 0, GEO_NO_NODE);
    }
}

// The item hovered: its row in the list, else what of it is under the pointer, its pin or label,
// its marks or its meshes. While nothing is focused it shows as its focus would: recomposed when
// it changes, never per frame. Whether it changed, and so must be said.
bool Core::refreshItemHover() {
    std::optional<Focused> next;
    u32 rowMark = 0;
    if (hoveredRow_) {
        if (const std::optional<annotate::Focus> found =
                findItem(hoveredRow_->layer, hoveredRow_->item)) {
            next = hoveredRow_;
            if (const std::optional<u32> mark = marks_.find(u32(found->layer), found->item)) {
                rowMark = *mark + 1;
            }
        }
    } else if (markHover_ != 0 && markHover_ <= marks_.items.size()) {
        const annotate::MarkItem& mark = marks_.items[markHover_ - 1];
        const annotate::Layer& layer = layers_.layers()[mark.layer].layer;
        next = Focused{layer.id, layer.items[mark.item].id};
    }
    if (rowMark != rowMark_) {
        rowMark_ = rowMark;
        requestFrame(); // its label shows
    }
    if (next == hoveredItem_) {
        return false;
    }
    hoveredItem_ = std::move(next);
    previewWaits_ = false;
    if (!focused_) {
        emphasisDirty_ = true;
        requestFrame();
    }
    return true;
}

void Core::hoverItem(std::string_view layer, std::string_view item) {
    std::optional<Focused> row;
    if (!item.empty()) {
        row = Focused{std::string(layer), std::string(item)};
    }
    if (row == hoveredRow_) {
        return;
    }
    hoveredRow_ = std::move(row);
    if (refreshItemHover()) {
        refreshHover();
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
    std::optional<nav::SurfaceHit> surface;
    if (cursorInside_) {
        const std::optional<render::PixelHit> pixel = pixelAt(cursorX_, cursorY_);
        if (pixel && overlayShown_ && pixel->id >= kCubeIdBase) {
            cube = pixel->id - kCubeIdBase + 1;
        }
        if (const annotate::LabelHit* over = labels_.hitAt(float(cursorX_), float(cursorY_))) {
            mark = over->count == 1 ? over->mark + 1 : 0; // a label is no surface to light up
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
    // Both before either is said, so passing from an item to a part is said once.
    bool changed = id != hoveredId_;
    hoveredId_ = id;
    if (mark != markHover_) {
        markHover_ = mark;
        requestFrame();
        changed = refreshItemHover() || changed;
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
    if (response.clicked && cubePressed_ != 0) {
        flyTo(nav::StandardView(cubePressed_ - 1));
    } else if (response.clicked && labelPressed_) {
        clickLabel(*labelPressed_);
    } else if (response.clicked && markPressed_ != 0) {
        clickMark(markPressed_ - 1);
    } else if (response.clicked && triangleMode()) {
        clickTriangle(event.x, event.y,
                      (event.modifiers & (nav::kModifierShift | nav::kModifierCommand)) != 0);
    } else if (response.clicked) {
        const bool extend = (event.modifiers & (nav::kModifierShift | nav::kModifierCommand)) != 0;
        interaction_.click(response.clickedId.value_or(0), toTool(tool_), extend);
        stateChanged();
    }
    if (event.kind == GeoPointerUp) {
        cubePressed_ = 0;
        markPressed_ = 0;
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
        leaveFocus();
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

void Core::setTriangleLines(bool shown) {
    renderer_.setTriangleLines(shown);
    requestFrame();
}

// Your section replaces the focused item's, which you can then move.
void Core::setSection(const GeoSection& section) {
    section_ = {};
    for (int axis = 0; axis < 3; ++axis) {
        section_.enabled[axis] = section.enabled[axis];
        section_.position[axis] = section.position[axis];
        section_.flip[axis] = section.flip[axis];
    }
    focusSection_ = {};
    requestFrame();
}

void Core::setSectionPlanes(std::span<const GeoPlane> planes) {
    section_ = {};
    for (const GeoPlane& plane : planes) {
        section_.addPlane(simd_make_double3(plane.point[0], plane.point[1], plane.point[2]),
                          simd_make_double3(plane.normal[0], plane.normal[1], plane.normal[2]));
    }
    focusSection_ = {};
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

// Lays out the focused item's card again and publishes it if it changed, or that there is none.
void Core::publishDetail() {
    if (detailWidth_ <= 0.0f) {
        return;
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
    std::string facts;
    if (const std::optional<annotate::Focus> at = d != nullptr ? findFocus() : std::nullopt) {
        facts = annotate::factsText(layers_.layers()[at->layer].layer.items[at->item].facts);
    }
    host_.publishDetail(d, height, facts);
    emit(GeoEventDetailChanged);
}

// The cards' insets in pixels, with the detail card's while an item is focused.
void Core::applyInsets() {
    const nav::Insets d = focused_ ? detailPoints_ : nav::Insets{};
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
    for (const OpenDocument& document : documents_) {
        host_.cancelImport(document.token);
    }
    host_.cancelRefinement();
    refining_ = false;
    classifying_.reset();
    const bool hadLayers = !layers_.empty();
    layers_.closeAll(); // holds views of the documents' models
    if (!marks_.empty()) {
        renderer_.syncMarks({});
    }
    marks_ = {};
    dropMeshes();
    marksDirty_ = false;
    markFocus_ = 0;
    markPressed_ = 0;
    faceReads_.clear();
    if (hadLayers) {
        emitLayers();
    }
    if (focused_) {
        focused_.reset();
        emit(GeoEventFocusChanged);
    }
    cameraBeforeFocus_.reset();
    focusSection_ = {};
    composed_ = {};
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
    hoveredRow_.reset();
    hoveredItem_.reset();
    markHover_ = rowMark_ = 0;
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

GEO_FOR_SIZE void Core::emitReports(const std::vector<annotate::LayerSet::Reported>& reports) {
    // A layer naming faces the geometry keeps no records of in memory, as in the page, reports
    // once they have been read again from the cache file.
    std::vector<std::string> waiting;
    for (const annotate::FaceRequest& request : layers_.askForFaces()) {
        const u64 read = nextRead_++;
        if (request.document < documents_.size() &&
            host_.readFaces(read, documents_[request.document].path, request.definitions)) {
            faceReads_.emplace_back(read, documents_[request.document].token);
            for (std::string& id : layers_.awaitFaces(request, read)) {
                waiting.push_back(std::move(id));
            }
        }
    }
    for (const annotate::LayerSet::Reported& report : reports) {
        if (std::find(waiting.begin(), waiting.end(), report.id) == waiting.end()) {
            emit(GeoEventAnnotations, report.json.c_str());
        }
    }
    emphasisChanged();
    emitLayers();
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
    emitReports(layers_.facesRead(read, same ? faces : annotate::ReadFaces{}, openFiles(), scene_));
}

void Core::emphasisChanged() {
    emphasisDirty_ = true;
    marksDirty_ = true;
    requestFrame();
}

// Lays the marks out again after the layers changed: what they draw, and where each item's are.
void Core::refreshMarks() {
    if (!marksDirty_) {
        return;
    }
    marksDirty_ = false;
    const bool had = !marks_.empty();
    marks_ = layers_.empty() ? annotate::Marks{} : annotate::buildMarks(layers_, scene_);
    labelHistory_ = {}; // the items' places have changed
    markHover_ = 0;
    if (refreshItemHover()) {
        refreshHover();
    }
    if (had || !marks_.empty()) {
        renderer_.syncMarks(marks_.segments);
    }
    if (marks_.meshRequest != meshRequest_) {
        requestMeshes();
    } else if (meshes_) {
        ++presentation_; // the same meshes, whose items' tones may have changed
    }
    updateMarkFocus(lookFocus());
}

annotate::LabelView Core::labelView(const render::ViewState& view) const {
    return annotate::LabelView{
        .camera = camera_,
        .viewport = viewport_,
        .pixelsPerPoint = pixelsPerPoint_,
        .sectionPlanes = {view.uniforms.sectionPlanes, view.uniforms.sectionPlaneCount},
        .markFocus = markFocus_,
        .markHover = markHover_ != 0 ? markHover_ : rowMark_,
        .style = look_.settings().style,
        .insets = insets_,
        .keepOut = overlayShown_ ? render::overlayAreas(viewport_, pixelsPerPoint_, overlayLayout())
                                 : std::array<simd_float4, 2>{},
        .detail = detailPlacement_ ? &*detailPlacement_ : nullptr,
    };
}

const annotate::DetailView* Core::focusDetail() const {
    const std::optional<annotate::Focus> focus = findFocus();
    if (!focus) {
        return nullptr;
    }
    const annotate::Item& item = layers_.layers()[focus->layer].layer.items[focus->item];
    const annotate::Place* place = annotate::placeOf(item, focus->place);
    if (place != nullptr && place->view.detail) {
        return &*place->view.detail;
    }
    return item.view.detail ? &*item.view.detail : nullptr;
}

std::optional<render::DetailFrame> Core::placeDetail(const render::ViewState& view) {
    detailPlacement_.reset();
    if (const annotate::DetailView* detail = focusDetail()) {
        detailPlacement_ = annotate::placeDetail(*detail, labelView(view));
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

void Core::syncLabels(const render::ViewState& view) {
    if (marks_.texts.empty() && marks_.pins.empty() && labels_.glyphs.empty() &&
        !detailPlacement_) {
        return;
    }
    annotate::LabelLayout next = annotate::layoutLabels(marks_, labelView(view), &labelHistory_);
    if (next == labels_) {
        return;
    }
    labels_ = std::move(next);
    renderer_.syncLabels(labels_.glyphs);
}

// Asks the host to pack the marks' meshes, dropping those drawn, which are no longer the marks'.
void Core::requestMeshes() {
    dropMeshes();
    meshRequest_ = marks_.meshRequest;
    if (meshRequest_.empty()) {
        return;
    }
    meshesPacking_ =
        MeshDocument{nextToken_++, std::make_shared<scene::Document>(), {}, host_.now()};
    meshesPacking_->document->setAnnotation(true);
    host_.packMeshes(meshesPacking_->token, meshRequest_);
}

void Core::dropMeshes() {
    if (meshesPacking_) {
        host_.cancelImport(meshesPacking_->token);
        meshesPacking_.reset();
    }
    if (meshes_) {
        meshes_.reset();
        look_.setMeshTones({});
        sceneChanged_ = true;
        ++presentation_;
        requestFrame();
    }
    meshRequest_.clear();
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
        return;
    }
    if (traceLaunch_) {
        std::fprintf(
            stderr,
            "trace: annotation meshes drawn: %zu meshes, %zu placed, %.1f ms after asked%s\n",
            marks_.meshes.size(), packed.meshOfOccurrence.size(),
            (host_.now() - packed.askedAt) * 1000.0, result.fromCache ? ", from the cache" : "");
    }
    meshes_ = std::move(packed);
    sceneChanged_ = true;
    ++presentation_;
    requestFrame();
}

// Brings the renderer's scene up to date, before the state that goes with it: the marks first,
// since a change to the layers can take meshes away or ask for others.
void Core::syncScene() {
    refreshMarks();
    if (!sceneChanged_) {
        return;
    }
    sceneChanged_ = false;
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
std::vector<u8> Core::meshTones() const {
    std::vector<u8> tones;
    if (!meshes_) {
        return tones;
    }
    tones.reserve(meshes_->meshOfOccurrence.size());
    for (const u32 m : meshes_->meshOfOccurrence) {
        const annotate::MarkMesh& mesh = marks_.meshes[m];
        const bool quiet = (focused_ ? focusContext_ == GeoFocusQuiet : previewing_) &&
                           markFocus_ != mesh.mark + 1;
        tones.push_back(quiet ? 0 : annotate::toneCode(mesh.tone));
    }
    return tones;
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
    const u8 context = !focused_ || focusContext_ == GeoFocusQuiet ? 0
                       : focusContext_ == GeoFocusGlass            ? kStateGhost
                                                                   : kStateHidden;
    for (usize o = 0; o < meshes_->meshOfOccurrence.size(); ++o) {
        const u32 mark = marks_.meshes[meshes_->meshOfOccurrence[o]].mark;
        const u8 flag =
            annotate::shownNow(marks_.items[mark], mark, markFocus_) != annotate::Shown::All
                ? kStateHidden
            : markFocus_ != mark + 1 ? context
                                     : 0;
        if (flag != 0) {
            state.set({u32(first + o), model::Target::kWholeOccurrence}, flag, true);
        }
    }
}

// While an item is focused, the marks of the others step back, or show as their aside says.
void Core::updateMarkFocus(const std::optional<annotate::Focus>& focus) {
    u32 next = 0;
    if (focus) {
        const std::optional<u32> mark = marks_.find(u32(focus->layer), focus->item);
        next = mark ? *mark + 1 : u32(kMarkFocusElsewhere);
    }
    if (next != markFocus_) {
        markFocus_ = next;
        ++presentation_; // the meshes show by it
        requestFrame();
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

void Core::clickMark(u32 mark) {
    if (mark >= marks_.items.size()) {
        return;
    }
    const annotate::MarkItem& m = marks_.items[mark];
    const std::vector<annotate::LayerSet::Shown>& shown = layers_.layers();
    if (m.layer >= shown.size() || m.item >= shown[m.layer].layer.items.size()) {
        return;
    }
    const std::string& layer = shown[m.layer].layer.id;
    const std::string& item = shown[m.layer].layer.items[m.item].id;
    if (focused_ && focused_->layer == layer && focused_->item == item) {
        leaveFocus();
    } else {
        focus(std::string(layer), std::string(item));
    }
}

// The item focused, as places in the shown layers, if its layer is shown and resolved and has it.
std::optional<annotate::Focus> Core::findFocus() const {
    if (!focused_) {
        return std::nullopt;
    }
    std::optional<annotate::Focus> found = findItem(focused_->layer, focused_->item);
    if (found && !layers_.layers()[found->layer].layer.items[found->item].places.empty()) {
        found->place = placement_;
    }
    return found;
}

// An item of a shown layer, by ids, as a focus on the whole of it.
std::optional<annotate::Focus> Core::findItem(std::string_view layer, std::string_view item) const {
    const std::vector<annotate::LayerSet::Shown>& shown = layers_.layers();
    for (usize l = 0; l < shown.size(); ++l) {
        if (shown[l].layer.id != layer || !shown[l].report || shown[l].hidden) {
            continue;
        }
        const std::vector<annotate::Item>& items = shown[l].layer.items;
        for (u32 i = 0; i < items.size(); ++i) {
            if (items[i].id == item) {
                return annotate::Focus{l, i, -1};
            }
        }
    }
    return std::nullopt;
}

// The item shown as focused: the focus, else the item hovered, unless it was just left.
std::optional<annotate::Focus> Core::lookFocus() const {
    if (focused_) {
        return findFocus();
    }
    return hoveredItem_ && !previewWaits_ ? findItem(hoveredItem_->layer, hoveredItem_->item)
                                          : std::nullopt;
}

// Composes what the shown layers tone, or what the focused item names; a focus whose item has gone
// with its layer ends.
void Core::recompose() {
    emphasisDirty_ = false;
    std::optional<annotate::Focus> focus = findFocus();
    if (focused_ && !focus) {
        endFocus();
    }
    // While nothing is focused, the item hovered shows as its focus would, where the view is.
    previewing_ = false;
    if (!focused_ && (focus = lookFocus())) {
        previewing_ = true;
    }
    focusReveals_ = !focus || layers_.layers()[focus->layer].layer.items[focus->item].reveal;
    annotate::Composed next = layers_.empty()
                                  ? annotate::Composed{}
                                  : annotate::compose(layers_, scene_, focus ? &*focus : nullptr);
    if (next != composed_) {
        composed_ = std::move(next);
        look_.setTones(composed_.tones);
    }
    ++presentation_;
    updateMarkFocus(focus);
}

// The person's state and looks for the renderer, with what the layers tone, or the focus shows,
// over them: recomposed when the layers or the focus change, or the scene does while something is
// toned; the copy made again when either it or your state changes.
void Core::syncStateAndLooks() {
    refreshMarks();
    const model::FaceState& own = interaction_.state();
    if (emphasisDirty_ ||
        (!composed_.empty() && composed_.tones.size() != scene_.occurrenceCount())) {
        recompose();
    }
    if (presentedAt_ != presentation_ || composedFrom_ != own.version()) {
        presentedAt_ = presentation_;
        composedFrom_ = own.version();
        const annotate::Presentation shown{
            .focused = focused_.has_value() || previewing_,
            .context = annotate::Context(focused_ ? focusContext_ : GeoFocusQuiet),
            .reveal = focusReveals_,
        };
        const bool wasPresenting = presenting_;
        // The meshes are drawn after the scene, so the state the renderer has must reach them.
        presenting_ = meshes_ || annotate::needsCopy(own, composed_, shown);
        if (presenting_) {
            presentedState_ = own;
            annotate::present(presentedState_, composed_, shown);
            if (meshes_) {
                presentMeshes(presentedState_);
            }
        } else if (wasPresenting) {
            presentedState_ = {}; // its memory back
        }
        look_.setMeshTones(meshTones());
    }
    renderer_.syncState(presenting_ ? presentedState_ : own);
    look_.apply(renderer_, scene_);
}

std::optional<std::pair<std::string, std::string>> Core::focused() const {
    if (!focused_) {
        return std::nullopt;
    }
    return std::pair{focused_->layer, focused_->item};
}

namespace {

// A node's name, or its nearest named parent's: a body goes by its part's.
std::string_view nameOfNode(const format::SegmentView& model, u32 node) {
    while (model.nodes[node].nameLength == 0 && model.nodes[node].parent != format::kNoParent) {
        node = model.nodes[node].parent;
    }
    const format::NodeRecord& n = model.nodes[node];
    return {model.strings.data() + n.nameOffset, n.nameLength};
}

// Face ids as the file writes them: "#41", "#41, #42 and 3 more".
std::string faceIds(std::span<const u32> ids) {
    std::string out;
    for (usize i = 0; i < ids.size() && i < 3; ++i) {
        out += fmt("{}#{}", i == 0 ? "" : ", ", ids[i]);
    }
    if (ids.size() > 3) {
        out += fmt(" and {} more", ids.size() - 3);
    }
    return out;
}

// What a target asks for, as its address writes it.
std::string addressOf(const annotate::Target& target) {
    std::string out;
    switch (target.form) {
    case annotate::Target::Form::Occurrence:
        for (usize i = 0; i < target.path.size(); ++i) {
            out += fmt("{}#{}", i == 0 ? "" : " › ", target.path[i]);
        }
        break;
    case annotate::Target::Form::Names:
        for (usize i = 0; i < target.names.size(); ++i) {
            const annotate::NameStep& step = target.names[i];
            out += i == 0 ? "" : " › ";
            out += step.name;
            if (step.instance != annotate::NameStep::kOnly) {
                out += fmt("[{}]", step.instance);
            }
        }
        break;
    case annotate::Target::Form::Part:
        out = fmt("part #{}", target.part);
        break;
    }
    return out;
}

// One emphasis as the detail card lists it: what it names, or what it asked for and why nothing
// answered.
annotate::DetailName detailName(const annotate::Emphasis& emphasis,
                                const annotate::Resolution& resolution,
                                const scene::Document& document) {
    annotate::DetailName name{.tone = emphasis.tone, .text = {}, .problem = false};
    const annotate::Target& target = emphasis.target;
    const std::string faces = target.faces.size() == 1 ? fmt(" · face #{}", target.faces[0])
                              : target.faces.empty()   ? std::string()
                                                       : fmt(" · {} faces", target.faces.size());
    if (resolution.status == annotate::Status::Ok && !resolution.nodes.empty() &&
        document.hasModel()) {
        const format::SegmentView& model = document.model();
        const std::string_view first = nameOfNode(model, resolution.nodes[0]);
        const bool alike = std::all_of(resolution.nodes.begin(), resolution.nodes.end(),
                                       [&](u32 n) { return nameOfNode(model, n) == first; });
        const usize n = resolution.nodes.size();
        name.text = std::string(first.empty() ? std::string_view("Unnamed") : first);
        if (n > 1) {
            name.text += alike ? fmt(" × {}", n) : fmt(" and {} more", n - 1);
        }
        name.text += faces;
        if (!resolution.missingFaces.empty()) {
            name.text += fmt("; {} not found", faceIds(resolution.missingFaces));
            name.problem = true;
        }
        return name;
    }
    name.problem = true;
    const std::string asked = addressOf(target) + faces;
    switch (resolution.status) {
    case annotate::Status::Ok:
        name.text = asked;
        break;
    case annotate::Status::Missing:
        name.text = resolution.missingFaces.empty()
                        ? asked + ": not found"
                        : fmt("{}: {} not found", asked, faceIds(resolution.missingFaces));
        break;
    case annotate::Status::Ambiguous:
        name.text = fmt("{}: {} match", asked, resolution.count);
        break;
    case annotate::Status::Stale:
        name.text = asked + ": not found in this version of the file";
        break;
    case annotate::Status::Unsupported:
        name.text = asked + ": this file keeps no such ids";
        break;
    }
    return name;
}

} // namespace

// The focused item's card: its tone, layer and place among the items as `]` steps through them,
// title, body, and what it tones.
const gallery::Display* Core::detail(float width, float& height) {
    const std::optional<annotate::Focus> at = findFocus();
    if (!at) {
        return nullptr;
    }
    const std::vector<annotate::LayerSet::Shown>& shown = layers_.layers();
    const annotate::LayerSet::Shown& layer = shown[at->layer];
    const annotate::Item& item = layer.layer.items[at->item];
    annotate::Detail d{
        .tone = item.markTone(),
        .layer = layer.layer.title.empty() ? layer.layer.id : layer.layer.title,
        .index = 0,
        .count = 0,
        .title = item.title,
        .body = item.body,
        .facts = item.facts,
        .placement = 0,
        .placements = 0,
        .given = false,
        .placeTitle = {},
        .names = {},
        .moreNames = 0,
    };
    for (usize l = 0; l < shown.size(); ++l) {
        if (!shown[l].report || shown[l].hidden) {
            continue;
        }
        if (l == at->layer) {
            d.index = d.count + u32(layer.layer.placeInList(at->item)) + 1;
        }
        d.count += u32(shown[l].layer.items.size());
    }
    if (placement_ >= 0) {
        d.placement = u32(placement_) + 1;
        d.placements = placements_;
        d.given = !item.places.empty();
        if (const annotate::Place* place = annotate::placeOf(item, placement_)) {
            d.placeTitle = place->title;
        }
    }
    const scene::Document& document = scene_.document(layer.document);
    for (const annotate::Outcome& outcome : layer.report->outcomes) {
        if (outcome.item != at->item ||
            !annotate::tonesNow(item, item.emphasis[outcome.emphasis], at->place)) {
            continue; // what it names here: the place's, at a place that gives its own
        }
        if (d.names.size() == annotate::kDetailNames) {
            ++d.moreNames;
            continue;
        }
        d.names.push_back(
            detailName(item.emphasis[outcome.emphasis], outcome.resolution, document));
    }
    detail_.clear();
    height = annotate::layoutDetail(d, look_.settings().style, width, detail_);
    return &detail_;
}

// The bounds of what the focused item names, as composed.
void Core::focus(std::string_view layer, std::string_view item) {
    if (item.empty()) {
        leaveFocus();
        return;
    }
    const std::optional<Focused> before = focused_;
    const i32 placementBefore = placement_;
    const u32 placementsBefore = placements_;
    focused_ = Focused{std::string(layer), std::string(item)};
    placement_ = -1; // the whole item, until a place is stepped to
    placements_ = 0;
    const std::optional<annotate::Focus> found = findFocus();
    if (!found) {
        focused_ = before; // no such item shown: nothing changes
        placement_ = placementBefore;
        placements_ = placementsBefore;
        return;
    }
    const annotate::Item& it = layers_.layers()[found->layer].layer.items[found->item];
    recompose();
    applyInsets(); // clear of the detail card
    if (!cameraBeforeFocus_) {
        cameraBeforeFocus_ = flight_.active() ? flight_.destination() : camera_;
    }
    focusSection_ = annotate::focusSection(it);
    // Framed in the clear part of the view, from its direction if it has one.
    refreshMarks();
    std::optional<Aabb> marked;
    if (const std::optional<u32> mark = marks_.find(u32(found->layer), found->item)) {
        marked = marks_.items[*mark].bounds;
    }
    const std::optional<Aabb> box = annotate::focusBox(it, scene_, composed_, marked);
    if (!box && !it.places.empty()) {
        showPlace(*found, 0); // nothing of its own to frame: its first place
        return;
    }
    if (box && scene_.hasGeometry()) {
        nav::Camera target = flight_.active() ? flight_.destination() : camera_;
        annotate::lookFrom(it, *box, target);
        nav::fit(target, *box, viewport_, kFitMargin, insets_);
        flyTo(target);
        orbit_.setVisibleBounds(*box);
    }
    requestFrame();
    emitFocus();
}

// Says what is focused: the layer and item, and the placement framed once stepped through.
void Core::emitFocus() {
    if (!focused_) {
        emit(GeoEventFocusChanged);
        return;
    }
    std::string message = "{\"layer\": ";
    json::writeString(message, focused_->layer);
    message += ", \"item\": ";
    json::writeString(message, focused_->item);
    if (placement_ >= 0) {
        // `placement`, `placements` as 0.9 said them, for the places of either kind.
        message += fmt(", \"place\": {}, \"places\": {}, \"placement\": {}, \"placements\": {}",
                       placement_ + 1, placements_, placement_ + 1, placements_);
        if (const std::optional<annotate::Focus> at = findFocus()) {
            const annotate::Item& item = layers_.layers()[at->layer].layer.items[at->item];
            if (const annotate::Place* place = annotate::placeOf(item, placement_);
                place != nullptr && !place->title.empty()) {
                message += ", \"title\": ";
                json::writeString(message, place->title);
            }
        }
    }
    message += "}";
    emit(GeoEventFocusChanged, message.c_str());
    publishDetail();
}

u32 Core::placesOf(const annotate::Focus& at, std::vector<u32>* nodes) const {
    const annotate::LayerSet::Shown& shown = layers_.layers()[at.layer];
    const annotate::Item& item = shown.layer.items[at.item];
    if (!item.places.empty()) {
        return u32(item.places.size());
    }
    std::vector<u32> named = annotate::placementNodes(shown, at.item, scene_);
    const u32 count = u32(named.size());
    if (nodes != nullptr) {
        *nodes = std::move(named);
    }
    return count;
}

void Core::showPlace(const annotate::Focus& at, i32 index) {
    const annotate::LayerSet::Shown& shown = layers_.layers()[at.layer];
    const annotate::Item& item = shown.layer.items[at.item];
    std::vector<u32> nodes;
    const u32 count = placesOf(at, &nodes);
    if (index < 0 || u32(index) >= count) {
        emitFocus();
        return;
    }
    placement_ = index;
    placements_ = count;
    std::optional<Aabb> box;
    const annotate::Place* place = annotate::placeOf(item, index);
    if (place != nullptr) {
        // A place given: its tones, its section, its frame, from its direction or the item's.
        recompose();
        focusSection_ = annotate::focusSection(item, place);
        box = annotate::focusBox(item, scene_, composed_, std::nullopt, place);
    } else {
        box = annotate::nodeBox(scene_, shown.document, nodes[usize(index)]);
    }
    if (box && scene_.hasGeometry()) {
        // From where the view looks now, unless the place says, so the places are seen alike.
        nav::Camera target = flight_.active() ? flight_.destination() : camera_;
        if (place != nullptr) {
            annotate::lookFrom(item, *box, target, place);
        }
        nav::fit(target, *box, viewport_, kFitMargin, insets_);
        flyTo(target);
        if (place != nullptr) {
            orbit_.setVisibleBounds(*box);
        }
    }
    requestFrame();
    emitFocus();
}

void Core::focusPlacement(i32 step) {
    const std::optional<annotate::Focus> at = findFocus();
    if (!at) {
        return;
    }
    const i64 count = placesOf(*at);
    if (step == 0 || count == 0) {
        emitFocus(); // nothing to step through: said so, so a program waiting hears
        return;
    }
    showPlace(*at, placement_ < 0 ? (step > 0 ? 0 : i32(count - 1))
                                  : i32(((i64(placement_) + step) % count + count) % count));
}

void Core::focusPlace(u32 number) {
    const std::optional<annotate::Focus> at = findFocus();
    if (!at) {
        return;
    }
    if (number == 0) {
        focus(focused_->layer, focused_->item); // the whole item, as first focused
        return;
    }
    showPlace(*at, i32(number) - 1);
}

GEO_FOR_SIZE void Core::showAnnotations(std::string_view id, bool shown) {
    if (layers_.setShown(id, shown)) {
        emphasisChanged(); // a focus on the layer's items ends as it is composed again
        emitLayers();
    }
}

// The card's list of layers and items, after any change to it.
void Core::emitLayers() {
    emit(GeoEventAnnotationLayers, layers_.listJson().c_str());
    publishDetail(); // its place among the items, and what it tones, as resolved
}

// Ends the focus: the view and section there were before it come back.
void Core::endFocus() {
    if (!focused_) {
        return;
    }
    previewWaits_ = hoveredItem_ == focused_; // left from its pin: shown as it is, until left
    focused_.reset();
    applyInsets();
    focusSection_ = {};
    if (cameraBeforeFocus_) {
        flyTo(*cameraBeforeFocus_);
        cameraBeforeFocus_.reset();
    }
    orbit_.setVisibleBounds(visible_);
    requestFrame();
    placement_ = -1;
    placements_ = 0;
    emit(GeoEventFocusChanged);
    publishDetail();
}

void Core::leaveFocus() {
    if (focused_) {
        endFocus();
        emphasisChanged();
    }
}

void Core::focusStep(i32 step) {
    // Items in the list's order, layer by layer, as one list.
    const std::vector<annotate::LayerSet::Shown>& shown = layers_.layers();
    const std::optional<annotate::Focus> at = findFocus();
    usize total = 0, current = 0;
    for (usize l = 0; l < shown.size(); ++l) {
        if (!shown[l].report || shown[l].hidden) {
            continue;
        }
        if (at && at->layer == l) {
            current = total + shown[l].layer.placeInList(at->item);
        }
        total += shown[l].layer.items.size();
    }
    if (total == 0 || step == 0) {
        return;
    }
    const usize by = usize(std::abs(i64(step))) % total;
    usize next = !at        ? (step > 0 ? 0 : total - 1)
                 : step > 0 ? (current + by) % total
                            : (current + total - by) % total;
    for (usize l = 0; l < shown.size(); ++l) {
        if (!shown[l].report || shown[l].hidden) {
            continue;
        }
        if (next < shown[l].layer.items.size()) {
            focus(shown[l].layer.id, shown[l].layer.items[shown[l].layer.listed(next)].id);
            return;
        }
        next -= shown[l].layer.items.size();
    }
}

void Core::setFocusContext(GeoFocusContext context) {
    if (context < GeoFocusQuiet || context > GeoFocusHidden || context == focusContext_) {
        return;
    }
    focusContext_ = context;
    if (focused_) {
        ++presentation_;
        requestFrame();
    }
}

GEO_FOR_SIZE void Core::setAnnotations(std::string_view text) {
    const std::optional<annotate::LayerSet::Reported> report =
        layers_.set(text, openFiles(), scene_);
    if (report) {
        emitReports({*report});
    } else {
        emphasisChanged(); // a layer it replaced may have toned something
        emitLayers();
    }
}

GEO_FOR_SIZE void Core::clearAnnotations(std::string_view id) {
    if (layers_.clear(id)) {
        emphasisChanged();
        emitLayers();
    }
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
    if (!layers_.empty()) {
        emitReports(layers_.resolveReady(openFiles(), scene_));
    }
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
    if (render::styleNamed(look_.settings().style).dark) {
        layout.ink = render::kOverlayInkOnDark;
    }
    return layout;
}

render::ViewState Core::frameView() const {
    render::ViewState view = render::makeView(camera_, viewport_, marks_.reach(bounds_));
    view.uniforms.hoverFirst = hover_.first;
    view.uniforms.markFocus = markFocus_;
    view.uniforms.hoverEnd = hover_.second;
    view.uniforms.ghostPickable = tool_ == GeoToolGhost ? 1 : 0;
    view.uniforms.hoverHides = tool_ == GeoToolHide ? 1 : 0;
    view.uniforms.aoRadius = float(0.025 * simd_length(bounds_.max - bounds_.min));
    view.uniforms.aoSamples = 12;
    render::applySection(focusSection_.any() ? focusSection_ : section_, bounds_, view.uniforms);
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
