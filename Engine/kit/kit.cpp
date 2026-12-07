#include "kit/kit.h"

#include "base/fmt.h"
#include "base/json.h"
#include "kit/detail.h"
#include "kit/focus.h"
#include "kit/marks.h"
#include "shaders/shared/gpu_types.h"

#include <algorithm>
#include <cstdlib>

namespace geo::kit {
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
std::string addressOf(const Target& target) {
    std::string out;
    switch (target.form) {
    case Target::Form::Occurrence:
        for (usize i = 0; i < target.path.size(); ++i) {
            out += fmt("{}#{}", i == 0 ? "" : " › ", target.path[i]);
        }
        break;
    case Target::Form::Names:
        if (target.names.empty()) {
            out = "the root";
        }
        for (usize i = 0; i < target.names.size(); ++i) {
            const NameStep& step = target.names[i];
            out += i == 0 ? "" : " › ";
            out += step.name.empty() ? std::string("\"\"") : step.name;
            if (step.instance != NameStep::kOnly) {
                out += fmt("[{}]", step.instance);
            }
        }
        break;
    case Target::Form::Part:
        out = fmt("part #{}", target.part);
        break;
    }
    return out;
}

// One emphasis as the detail card lists it: what it names, or what it asked for and why nothing
// answered.
DetailName detailName(const Emphasis& emphasis, const Resolution& resolution,
                      const scene::Document& document) {
    DetailName name{.tone = emphasis.tone, .text = {}, .problem = false};
    const Target& target = emphasis.target;
    const std::string faces = target.faces.size() == 1 ? fmt(" · face #{}", target.faces[0])
                              : target.faces.empty()   ? std::string()
                                                       : fmt(" · {} faces", target.faces.size());
    if (resolution.status == Status::Ok && !resolution.nodes.empty() && document.hasModel()) {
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
    case Status::Ok:
        name.text = asked;
        break;
    case Status::Missing:
        name.text = resolution.missingFaces.empty()
                        ? asked + ": not found"
                        : fmt("{}: {} not found", asked, faceIds(resolution.missingFaces));
        break;
    case Status::Ambiguous:
        name.text = fmt("{}: {} match", asked, resolution.count);
        break;
    case Status::Stale:
        name.text = asked + ": not found in this version of the file";
        break;
    case Status::Unsupported:
        name.text = asked + ": this file keeps no such ids";
        break;
    }
    return name;
}

} // namespace

Kit::Kit(annotate::Capabilities& core) : core_(core) {
    layers_.setMeshesDrawn(core_.drawsMeshes());
}

// ---- The layers

void Kit::setAnnotations(std::string_view text) {
    const std::optional<LayerSet::Reported> report =
        layers_.set(text, core_.openFiles(), core_.scene());
    if (report) {
        emitReports({*report});
    } else {
        emphasisChanged(); // a layer it replaced may have toned something
        emitLayers();
    }
}

void Kit::clearAnnotations(std::string_view id) {
    if (layers_.clear(id)) {
        emphasisChanged();
        emitLayers();
    }
}

void Kit::showAnnotations(std::string_view id, bool shown) {
    if (layers_.setShown(id, shown)) {
        emphasisChanged(); // a focus on the layer's items ends as it is composed again
        emitLayers();
    }
}

void Kit::emitReports(const std::vector<LayerSet::Reported>& reports) {
    // A layer naming faces the geometry keeps no records of in memory, as in the page, reports
    // once they have been read again from the cache file.
    std::vector<std::string> waiting;
    for (const FaceRequest& request : layers_.askForFaces()) {
        if (const std::optional<u64> read =
                core_.readFaces(request.document, request.definitions)) {
            for (std::string& id : layers_.awaitFaces(request, *read)) {
                waiting.push_back(std::move(id));
            }
        }
    }
    for (const LayerSet::Reported& report : reports) {
        if (std::find(waiting.begin(), waiting.end(), report.id) == waiting.end()) {
            core_.emit(GeoEventAnnotations, report.json);
        }
    }
    emphasisChanged();
    emitLayers();
}

// The card's list of layers and items, after any change to it.
void Kit::emitLayers() {
    core_.emit(GeoEventAnnotationLayers, layers_.listJson());
    core_.cardChanged(); // its place among the items, and what it tones, as resolved
}

void Kit::emphasisChanged() {
    emphasisDirty_ = true;
    marksDirty_ = true;
    core_.requestFrame();
}

// ---- What happened

void Kit::closeAll() {
    const bool hadLayers = !layers_.empty();
    layers_.closeAll(); // holds views of the documents' models
    marksDirty_ = false;
    emphasisDirty_ = false;
    markFocus_ = 0;
    if (hadLayers) {
        emitLayers();
    }
    if (focused_) {
        focused_.reset();
        core_.emit(GeoEventFocusChanged);
    }
    cameraBeforeFocus_.reset();
    placement_ = -1;
    placements_ = 0;
    composed_ = {};
    previewing_ = previewWaits_ = false;
    focusReveals_ = true;
    hoveredRow_.reset();
    hoveredItem_.reset();
    markHover_ = rowMark_ = 0;
}

void Kit::fileOpened() {
    if (!layers_.empty()) {
        emitReports(layers_.resolveReady(core_.openFiles(), core_.scene()));
    }
}

void Kit::facesRead(u64 read, const annotate::ReadFaces& faces) {
    emitReports(layers_.facesRead(read, faces, core_.openFiles(), core_.scene()));
}

void Kit::syncDrawing() {
    refreshMarks();
}

// Composed again when the layers or the focus change, or the scene does while something is toned.
void Kit::syncAppearance() {
    refreshMarks();
    if (emphasisDirty_ ||
        (!composed_.empty() && composed_.tones.size() != core_.scene().occurrenceCount())) {
        recompose();
    }
}

// Lays the marks out again after the layers changed: what they draw, and where each item's are.
void Kit::refreshMarks() {
    if (!marksDirty_) {
        return;
    }
    marksDirty_ = false;
    core_.setMarks(layers_.empty() ? annotate::Marks{} : buildMarks(layers_, core_.scene()));
    markHover_ = 0;
    if (refreshItemHover()) {
        core_.hoverChanged();
    }
    updateMarkFocus(lookFocus());
}

// ---- Hover and click

bool Kit::hover(u32 mark) {
    if (mark == markHover_) {
        return false;
    }
    markHover_ = mark;
    return refreshItemHover();
}

std::string Kit::hovered() const {
    if (!hoveredItem_) {
        return {};
    }
    std::string said = "{\"layer\": ";
    json::writeString(said, hoveredItem_->layer);
    said += ", \"item\": ";
    json::writeString(said, hoveredItem_->item);
    said += "}";
    return said;
}

void Kit::hoverRow(std::string_view layer, std::string_view item) {
    std::optional<Focused> row;
    if (!item.empty()) {
        row = Focused{std::string(layer), std::string(item)};
    }
    if (row == hoveredRow_) {
        return;
    }
    hoveredRow_ = std::move(row);
    if (refreshItemHover()) {
        core_.hoverChanged();
    }
}

// The item hovered: its row in the list, else what of it is under the pointer, its pin or label,
// its marks or its meshes. While nothing is focused it shows as its focus would: recomposed when
// it changes, never per frame. Whether it changed, and so must be said.
bool Kit::refreshItemHover() {
    const annotate::Marks& marks = core_.marks();
    std::optional<Focused> next;
    u32 rowMark = 0;
    if (hoveredRow_) {
        if (const std::optional<Focus> found = findItem(hoveredRow_->layer, hoveredRow_->item)) {
            next = hoveredRow_;
            if (const std::optional<u32> mark = marks.find(u32(found->layer), found->item)) {
                rowMark = *mark + 1;
            }
        }
    } else if (markHover_ != 0 && markHover_ <= marks.items.size()) {
        const annotate::MarkItem& mark = marks.items[markHover_ - 1];
        const Layer& layer = layers_.layers()[mark.layer].layer;
        next = Focused{layer.id, layer.items[mark.item].id};
    }
    if (rowMark != rowMark_) {
        rowMark_ = rowMark;
        core_.setLabelHover(rowMark); // its label shows
    }
    if (next == hoveredItem_) {
        return false;
    }
    hoveredItem_ = std::move(next);
    previewWaits_ = false;
    if (!focused_) {
        emphasisDirty_ = true;
        core_.requestFrame();
    }
    return true;
}

// Clicking an item's mark focuses the item, and clicking the focused item's leaves it.
void Kit::click(u32 mark) {
    const annotate::Marks& marks = core_.marks();
    if (mark >= marks.items.size()) {
        return;
    }
    const annotate::MarkItem& m = marks.items[mark];
    const std::vector<LayerSet::Shown>& shown = layers_.layers();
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

// An annotation item, by its place among the marks' items.
std::string Kit::describe(u32 mark) const {
    const annotate::Marks& marks = core_.marks();
    if (mark >= marks.items.size()) {
        return "{}";
    }
    const annotate::MarkItem& m = marks.items[mark];
    const std::vector<LayerSet::Shown>& shown = layers_.layers();
    if (m.layer >= shown.size() || m.item >= shown[m.layer].layer.items.size()) {
        return "{}";
    }
    std::string out = "{\"layer\": ";
    json::writeString(out, shown[m.layer].layer.id);
    out += ", \"item\": ";
    json::writeString(out, shown[m.layer].layer.items[m.item].id);
    out += "}";
    return out;
}

// ---- Composing

// While an item is focused, the marks of the others step back, or show as their aside says.
void Kit::updateMarkFocus(const std::optional<Focus>& focus) {
    u32 next = 0;
    if (focus) {
        const std::optional<u32> mark = core_.marks().find(u32(focus->layer), focus->item);
        next = mark ? *mark + 1 : u32(kMarkFocusElsewhere);
    }
    const bool changed = next != markFocus_;
    markFocus_ = next;
    present();
    if (changed) {
        core_.requestFrame();
    }
}

void Kit::present() {
    const annotate::Presentation shown{
        .focused = focused_.has_value() || previewing_,
        .context = annotate::Context(focused_ ? focusContext_ : GeoFocusQuiet),
        .reveal = focusReveals_,
    };
    // Meshes: while another item is focused, they take the context, ghosted in glass, gone in
    // hidden; while it is quiet, or another is hovered, they take the quiet look.
    const annotate::DrawingFocus drawing{
        .markFocus = markFocus_,
        .meshContext = u8(!focused_ || focusContext_ == GeoFocusQuiet ? 0
                          : focusContext_ == GeoFocusGlass            ? kStateGhost
                                                                      : kStateHidden),
        .quietMeshes = focused_ ? focusContext_ == GeoFocusQuiet : previewing_,
    };
    core_.setPresentation(shown, drawing);
    const annotate::DetailView* detail = focusDetail();
    core_.setExtraView(detail != nullptr ? std::optional(*detail) : std::nullopt);
}

// Composes what the shown layers tone, or what the focused item names; a focus whose item has gone
// with its layer ends.
void Kit::recompose() {
    emphasisDirty_ = false;
    std::optional<Focus> focus = findFocus();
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
                                  : compose(layers_, core_.scene(), focus ? &*focus : nullptr);
    if (next != composed_) {
        composed_ = std::move(next);
    }
    core_.setComposed(composed_);
    updateMarkFocus(focus);
}

// The item focused, as places in the shown layers, if its layer is shown and resolved and has it.
std::optional<Focus> Kit::findFocus() const {
    if (!focused_) {
        return std::nullopt;
    }
    std::optional<Focus> found = findItem(focused_->layer, focused_->item);
    if (found && !layers_.layers()[found->layer].layer.items[found->item].places.empty()) {
        found->place = placement_;
    }
    return found;
}

// An item of a shown layer, by ids, as a focus on the whole of it.
std::optional<Focus> Kit::findItem(std::string_view layer, std::string_view item) const {
    const std::vector<LayerSet::Shown>& shown = layers_.layers();
    for (usize l = 0; l < shown.size(); ++l) {
        if (shown[l].layer.id != layer || !shown[l].report || shown[l].hidden) {
            continue;
        }
        const std::vector<Item>& items = shown[l].layer.items;
        for (u32 i = 0; i < items.size(); ++i) {
            if (items[i].id == item) {
                return Focus{l, i, -1};
            }
        }
    }
    return std::nullopt;
}

// The item shown as focused: the focus, else the item hovered, unless it was just left.
std::optional<Focus> Kit::lookFocus() const {
    if (focused_) {
        return findFocus();
    }
    return hoveredItem_ && !previewWaits_ ? findItem(hoveredItem_->layer, hoveredItem_->item)
                                          : std::nullopt;
}

const annotate::DetailView* Kit::focusDetail() const {
    const std::optional<Focus> focus = findFocus();
    if (!focus) {
        return nullptr;
    }
    const Item& item = layers_.layers()[focus->layer].layer.items[focus->item];
    const Place* place = placeOf(item, focus->place);
    if (place != nullptr && place->view.detail) {
        return &*place->view.detail;
    }
    return item.view.detail ? &*item.view.detail : nullptr;
}

// ---- Focus

std::optional<std::pair<std::string, std::string>> Kit::focused() const {
    if (!focused_) {
        return std::nullopt;
    }
    return std::pair{focused_->layer, focused_->item};
}

void Kit::focus(std::string_view layer, std::string_view item) {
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
    const std::optional<Focus> found = findFocus();
    if (!found) {
        focused_ = before; // no such item shown: nothing changes
        placement_ = placementBefore;
        placements_ = placementsBefore;
        return;
    }
    const Item& it = layers_.layers()[found->layer].layer.items[found->item];
    recompose();
    core_.setCardShown(true); // framed clear of the detail card
    if (!cameraBeforeFocus_) {
        cameraBeforeFocus_ = core_.camera();
    }
    core_.setSection(focusSection(it));
    // Framed in the clear part of the view, from its direction if it has one.
    refreshMarks();
    const annotate::Marks& marks = core_.marks();
    std::optional<Aabb> marked;
    if (const std::optional<u32> mark = marks.find(u32(found->layer), found->item)) {
        marked = marks.items[*mark].bounds;
    }
    const std::optional<Aabb> box = focusBox(it, core_.scene(), composed_, marked);
    if (!box && !it.places.empty()) {
        showPlace(*found, 0); // nothing of its own to frame: its first place
        return;
    }
    if (box && core_.scene().hasGeometry()) {
        nav::Camera target = core_.camera();
        lookFrom(it, *box, target);
        core_.frame(*box, target, true);
    }
    core_.requestFrame();
    emitFocus();
}

// Says what is focused: the layer and item, and the placement framed once stepped through.
void Kit::emitFocus() {
    present(); // the close view the item, or its place, gives
    if (!focused_) {
        core_.emit(GeoEventFocusChanged);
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
        if (const std::optional<Focus> at = findFocus()) {
            const Item& item = layers_.layers()[at->layer].layer.items[at->item];
            if (const Place* place = placeOf(item, placement_);
                place != nullptr && !place->title.empty()) {
                message += ", \"title\": ";
                json::writeString(message, place->title);
            }
        }
    }
    message += "}";
    core_.emit(GeoEventFocusChanged, message);
    core_.cardChanged();
}

u32 Kit::placesOf(const Focus& at, std::vector<u32>* nodes) const {
    const LayerSet::Shown& shown = layers_.layers()[at.layer];
    const Item& item = shown.layer.items[at.item];
    if (!item.places.empty()) {
        return u32(item.places.size());
    }
    std::vector<u32> named = placementNodes(shown, at.item, core_.scene());
    const u32 count = u32(named.size());
    if (nodes != nullptr) {
        *nodes = std::move(named);
    }
    return count;
}

void Kit::showPlace(const Focus& at, i32 index) {
    const LayerSet::Shown& shown = layers_.layers()[at.layer];
    const Item& item = shown.layer.items[at.item];
    std::vector<u32> nodes;
    const u32 count = placesOf(at, &nodes);
    if (index < 0 || u32(index) >= count) {
        emitFocus();
        return;
    }
    placement_ = index;
    placements_ = count;
    std::optional<Aabb> box;
    const Place* place = placeOf(item, index);
    if (place != nullptr) {
        // A place given: its tones, its section, its frame, from its direction or the item's.
        recompose();
        core_.setSection(focusSection(item, place));
        box = focusBox(item, core_.scene(), composed_, std::nullopt, place);
    } else {
        box = nodeBox(core_.scene(), shown.document, nodes[usize(index)]);
    }
    if (box && core_.scene().hasGeometry()) {
        // From where the view looks now, unless the place says, so the places are seen alike.
        nav::Camera target = core_.camera();
        if (place != nullptr) {
            lookFrom(item, *box, target, place);
        }
        core_.frame(*box, target, place != nullptr);
    }
    core_.requestFrame();
    emitFocus();
}

void Kit::focusPlacement(i32 step) {
    const std::optional<Focus> at = findFocus();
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

void Kit::focusPlace(u32 number) {
    const std::optional<Focus> at = findFocus();
    if (!at) {
        return;
    }
    if (number == 0) {
        focus(focused_->layer, focused_->item); // the whole item, as first focused
        return;
    }
    showPlace(*at, i32(number) - 1);
}

// Ends the focus: the view and section there were before it come back.
void Kit::endFocus() {
    if (!focused_) {
        return;
    }
    previewWaits_ = hoveredItem_ == focused_; // left from its pin: shown as it is, until left
    focused_.reset();
    core_.setCardShown(false);
    core_.setSection({});
    core_.flyBack(cameraBeforeFocus_);
    cameraBeforeFocus_.reset();
    core_.requestFrame();
    placement_ = -1;
    placements_ = 0;
    present();
    core_.emit(GeoEventFocusChanged);
    core_.cardChanged();
}

void Kit::leaveFocus() {
    if (focused_) {
        endFocus();
        emphasisChanged();
    }
}

void Kit::focusStep(i32 step) {
    // Items in the list's order, layer by layer, as one list.
    const std::vector<LayerSet::Shown>& shown = layers_.layers();
    const std::optional<Focus> at = findFocus();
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

void Kit::setFocusContext(GeoFocusContext context) {
    if (context < GeoFocusQuiet || context > GeoFocusHidden || context == focusContext_) {
        return;
    }
    focusContext_ = context;
    if (focused_) {
        present();
        core_.requestFrame();
    }
}

// ---- The card

// The focused item's card: its tone, layer and place among the items as `]` steps through them,
// title, body, and what it tones.
const gallery::Display* Kit::card(float width, float& height) {
    const std::optional<Focus> at = findFocus();
    if (!at) {
        return nullptr;
    }
    const std::vector<LayerSet::Shown>& shown = layers_.layers();
    const LayerSet::Shown& layer = shown[at->layer];
    const Item& item = layer.layer.items[at->item];
    Detail d{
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
        if (const Place* place = placeOf(item, placement_)) {
            d.placeTitle = place->title;
        }
    }
    const scene::Document& document = core_.scene().document(layer.document);
    for (const Outcome& outcome : layer.report->outcomes) {
        if (outcome.item != at->item ||
            !tonesNow(item, item.emphasis[outcome.emphasis], at->place)) {
            continue; // what it names here: the place's, at a place that gives its own
        }
        if (d.names.size() == kDetailNames) {
            ++d.moreNames;
            continue;
        }
        d.names.push_back(
            detailName(item.emphasis[outcome.emphasis], outcome.resolution, document));
    }
    card_.clear();
    height = layoutDetail(d, core_.style(), width, card_);
    return &card_;
}

std::string Kit::cardText() const {
    const std::optional<Focus> at = findFocus();
    return at ? factsText(layers_.layers()[at->layer].layer.items[at->item].facts) : std::string();
}

} // namespace geo::kit
