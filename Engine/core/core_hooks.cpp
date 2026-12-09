// Hook points programs answer in place of the viewer's own defaults (ADR 0023, decision 3): what
// the pointer lights, and what a click selects. The core asks (GeoEventHookAsk) and holds the
// default back until the answer comes or its time runs out; nothing here runs per frame but the
// check of that time while an ask waits.

#include "annotate/address.h"
#include "annotate/read.h"
#include "base/fmt.h"
#include "base/json.h"
#include "core/core.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace geo::engine {
namespace {

// From outside the viewer (ADR 0023, decision 3). The hub's kHookBudgetMs (sessions.js) are the
// same, as Launcher/test/hub.test.mjs holds them.
constexpr double kHoverSeconds = 0.050;
constexpr double kClickSeconds = 0.200;
constexpr double kCardSeconds = 0.200;
constexpr u32 kCardSelected = 16; // of the selection, what the card is asked about
constexpr std::string_view kHoverAppearance = "#hover"; // no program's id: they have no '#'

} // namespace

void Core::setHooks(u32 hooks) {
    const u32 was = hooked_;
    hooked_ = hooks & (GeoHookHover | GeoHookClick | GeoHookCard);
    if ((hooked_ & GeoHookHover) == 0 && hoverAsk_) {
        hoverFalls();
        hoverAsk_.reset();
    }
    if ((hooked_ & GeoHookClick) == 0 && clickAsk_) {
        const ClickAsk click = *clickAsk_;
        clickAsk_.reset();
        clickDefault(click);
    }
    // Answered now, the card is asked at once; no longer, the viewer's shows.
    if (((was ^ hooked_) & GeoHookCard) != 0) {
        cardAsk_.reset();
        cardAnswered_ = false;
        cardProgram_.clear();
        publishDetail();
    }
}

void Core::askHover(std::string under, std::string body, const std::string& owners) {
    // Another face of the body whose answer shows: it stays until the next answer, so hover
    // doesn't blink at a face's edge. One with the default shows too, beside the kit's.
    std::string kept;
    if (hoverAsk_ && hoverAsk_->body == body &&
        (!hoverAsk_->fallen || !hoverAsk_->shownBy.empty())) {
        kept = std::move(hoverAsk_->shownBy);
    } else {
        clearHoverAnswer();
    }
    const bool kitShows = !hoverAsk_ || hoverAsk_->fallen;
    hoverAsk_.emplace();
    hoverAsk_->ask = nextHookAsk_++;
    hoverAsk_->under = std::move(under);
    hoverAsk_->body = std::move(body);
    hoverAsk_->shownBy = std::move(kept);
    hoverAsk_->deadline = host_.now() + kHoverSeconds;
    if (kitShows) {
        kitHovers(false); // its preview held back until the answer
    }
    std::string message = hoverAsk_->under;
    if (!owners.empty()) {
        message =
            (message == "{}" ? std::string("{") : message.substr(0, message.size() - 1) + ", ") +
            "\"for\": " + owners + "}";
    }
    emit(GeoEventHookAsk, message.c_str(), 0, GEO_NO_NODE, hoverAsk_->ask, GeoHookHover);
    requestFrame(); // and so the frame clock runs to the ask's time
}

void Core::hoverFalls() {
    if (!hoverAsk_ || hoverAsk_->fallen) {
        return;
    }
    hoverAsk_->fallen = true;
    clearHoverAnswer();
    // The kit hears of its own item hovered now, and shows its preview.
    kitHovers(true);
    refreshHover();
    requestFrame();
}

void Core::kitHovers(bool shows) {
    const u32 kitMark = shows && markHover_ != 0 && !drawnMark(markHover_ - 1) ? markHover_ : 0;
    hooks_->hover(kitMark);
    if (listRow_ && shows) {
        hooks_->hoverRow(listRow_->layer, listRow_->item);
    } else {
        hooks_->hoverRow("", "");
    }
}

void Core::hoverItem(std::string_view layer, std::string_view item) {
    std::optional<ListRow> row;
    if (!item.empty()) {
        row = ListRow{std::string(layer), std::string(item)};
    }
    if (row == listRow_) {
        return;
    }
    listRow_ = std::move(row);
    if ((hooked_ & GeoHookHover) == 0) {
        hooks_->hoverRow(layer, item);
        return;
    }
    refreshHover(); // asked, or the kit's preview at once where no scope takes the row in
}

void Core::setHookScopes(std::string_view text) {
    hookScopes_.clear();
    scopeRanges_.clear();
    hookScoped_ = false;
    json::Reader r(text);
    if (r.peek() != json::Reader::Kind::Array) {
        return;
    }
    hookScoped_ = true;
    r.beginArray();
    while (r.nextItem()) {
        if (r.peek() != json::Reader::Kind::Object) {
            r.skip();
            continue;
        }
        HookScope scope;
        std::optional<bool> faces;
        r.beginObject();
        std::string name;
        while (r.nextMember(name)) {
            if (name == "owner" && r.peek() == json::Reader::Kind::String) {
                r.string(scope.owner);
            } else if (name == "points" && r.peek() == json::Reader::Kind::Array) {
                r.beginArray();
                while (r.nextItem()) {
                    std::string point;
                    r.string(point);
                    scope.points |= point == "hover"   ? u32(GeoHookHover)
                                    : point == "click" ? u32(GeoHookClick)
                                    : point == "card"  ? u32(GeoHookCard)
                                                       : 0u;
                }
            } else if (name == "scope" && r.peek() == json::Reader::Kind::String) {
                std::string value;
                r.string(value);
                scope.own = value == "own";
            } else if (name == "faces" && r.peek() == json::Reader::Kind::Bool) {
                bool value = true;
                r.boolean(value);
                faces = value;
            } else if (name == "targets" && r.peek() == json::Reader::Kind::Array) {
                r.beginArray();
                while (r.nextItem()) {
                    annotate::AppearanceItem::Named named;
                    std::string why;
                    if (annotate::target(r, named.target, why, &named.document)) {
                        scope.targets.push_back(std::move(named));
                    }
                }
            } else {
                r.skip();
            }
        }
        // Asked from face to face unless it says not, or is scoped to its own, which are asked
        // as the pointer moves from body to body unless it says so.
        scope.faces = faces.value_or(!scope.own);
        hookScopes_.push_back(std::move(scope));
    }
    scopeRanges_.resize(hookScopes_.size());
    refreshHover();
}

bool Core::inTargets(usize k, u32 occurrence) const {
    if (k >= hookScopes_.size() || hookScopes_[k].targets.empty()) {
        return false;
    }
    if (scopeRanges_.size() != hookScopes_.size()) {
        scopeRanges_.assign(hookScopes_.size(), std::nullopt);
    }
    std::optional<std::vector<std::pair<u32, u32>>>& ranges = scopeRanges_[k];
    if (!ranges) {
        // Resolved once, and again as the scene changes: each node named, its occurrences.
        ranges.emplace();
        for (const annotate::AppearanceItem::Named& named : hookScopes_[k].targets) {
            if (named.document >= scene_.documentCount() ||
                !scene_.document(named.document).hasModel()) {
                continue;
            }
            const format::SegmentView& model = scene_.document(named.document).model();
            if (scopeAddresses_.size() < scene_.documentCount()) {
                scopeAddresses_.resize(scene_.documentCount());
            }
            std::unique_ptr<annotate::Addresses>& addresses = scopeAddresses_[named.document];
            if (!addresses || &addresses->model() != &model) {
                addresses = std::make_unique<annotate::Addresses>(model);
            }
            const u32 base = scene_.occurrenceBase(named.document);
            for (const u32 node : addresses->resolve(named.target).nodes) {
                if (node < model.nodes.size()) {
                    ranges->emplace_back(base + model.nodes[node].firstOccurrence,
                                         base + model.nodes[node].occurrenceEnd);
                }
            }
        }
    }
    return std::any_of(ranges->begin(), ranges->end(), [&](const std::pair<u32, u32>& range) {
        return occurrence >= range.first && occurrence < range.second;
    });
}

Core::HookAsked Core::hookAsked(u32 point, const HookSubject& subject) const {
    HookAsked asked;
    if (!hookScoped_) {
        asked.any = true; // as before scopes: every one asked of everything, face to face
        asked.faces = true;
        return asked;
    }
    std::vector<std::string_view> owners;
    for (usize k = 0; k < hookScopes_.size(); ++k) {
        const HookScope& scope = hookScopes_[k];
        if ((scope.points & point) == 0) {
            continue;
        }
        const bool takes =
            !scope.own || (!subject.owner.empty() && subject.owner == scope.owner) ||
            (!scope.owner.empty() && subject.layer.size() > scope.owner.size() &&
             subject.layer.starts_with(scope.owner) && subject.layer[scope.owner.size()] == ':') ||
            (subject.occurrence && inTargets(k, *subject.occurrence));
        if (takes) {
            owners.push_back(scope.owner);
            asked.faces = asked.faces || scope.faces;
        }
    }
    asked.any = !owners.empty();
    asked.owners = "[";
    for (usize k = 0; k < owners.size(); ++k) {
        if (k != 0) {
            asked.owners += ", ";
        }
        json::writeString(asked.owners, owners[k]);
    }
    asked.owners += "]";
    return asked;
}

Core::HookSubject Core::markSubject(u32 mark) const {
    HookSubject subject;
    subject.under = subject.body = describeMark(mark);
    if (drawnMark(mark)) {
        subject.owner = drawings_.owner(drawnItems_[mark - kitItems_].drawing);
        return subject;
    }
    json::Reader r(subject.under);
    if (r.peek() == json::Reader::Kind::Object) {
        r.beginObject();
        std::string name;
        while (r.nextMember(name)) {
            if (name == "layer" && r.peek() == json::Reader::Kind::String) {
                r.string(subject.layer);
            } else {
                r.skip();
            }
        }
    }
    return subject;
}

Core::HookSubject Core::partSubject(u32 id) const {
    HookSubject subject;
    const std::optional<scene::PickTarget> target =
        id != 0 ? scene_.resolve(id) : std::optional<scene::PickTarget>();
    const std::optional<std::pair<model::NodeRef, u32>> part =
        id != 0 ? interaction_.partAt(id) : std::nullopt;
    const std::optional<model::NodeRef> body =
        target ? interaction_.bodyOf(target->globalOccurrence) : std::nullopt;
    if (!part || !body) {
        subject.under = subject.body = "{}";
        return subject;
    }
    subject.body = fmt(R"({{"document": {}, "node": {}, "part": {}}})", body->document, body->node,
                       part->first.node);
    subject.under = fmt(R"({{"document": {}, "node": {}, "part": {}, "face": {}}})", body->document,
                        body->node, part->first.node, part->second);
    subject.occurrence = target->globalOccurrence;
    return subject;
}

void Core::emitPointer(std::string_view kind, double x, double y, GeoPointerButton button) {
    static constexpr std::array<std::string_view, 4> kButtons = {"", "left", "right", "middle"};
    static constexpr std::array<std::pair<u32, std::string_view>, 4> kModifiers = {{
        {nav::kModifierShift, "shift"},
        {nav::kModifierControl, "control"},
        {nav::kModifierOption, "alt"},
        {nav::kModifierCommand, "command"},
    }};
    const double scale = pixelsPerPoint_ > 0.0f ? double(pixelsPerPoint_) : 1.0;
    std::string out = "{\"kind\": ";
    json::writeString(out, kind);
    out += fmt(", \"x\": {}, \"y\": {}", std::round(x / scale * 100.0) / 100.0,
               std::round(y / scale * 100.0) / 100.0);
    if (button > GeoButtonNone && u32(button) < kButtons.size()) {
        out += ", \"button\": ";
        json::writeString(out, kButtons[button]);
    }
    const auto list = [&](std::string_view name, auto&& each) {
        out += fmt(", \"{}\": [", name);
        bool first = true;
        each([&](std::string_view word) {
            out += first ? "" : ", ";
            first = false;
            json::writeString(out, word);
        });
        out += "]";
    };
    list("buttons", [&](auto&& say) {
        for (u32 b = 1; b < kButtons.size(); ++b) {
            if ((buttonsDown_ & (1u << b)) != 0) {
                say(kButtons[b]);
            }
        }
    });
    list("modifiers", [&](auto&& say) {
        for (const auto& [bit, word] : kModifiers) {
            if ((pointerModifiers_ & bit) != 0) {
                say(word);
            }
        }
    });
    out += ", \"under\": ";
    out += markHover_ != 0 ? markSubject(markHover_ - 1).under : partSubject(hoveredId_).under;
    out += "}";
    emit(GeoEventPointer, out.c_str());
}

Core::HookSubject Core::hoverSubject() const {
    if (listRow_) {
        HookSubject subject;
        subject.under = "{\"layer\": ";
        json::writeString(subject.under, listRow_->layer);
        subject.under += ", \"item\": ";
        json::writeString(subject.under, listRow_->item);
        subject.under += "}";
        subject.body = subject.under;
        subject.layer = listRow_->layer;
        return subject;
    }
    return markHover_ != 0 ? markSubject(markHover_ - 1) : partSubject(hoveredId_);
}

void Core::clearHoverAnswer() {
    if (hoverAsk_ && !hoverAsk_->shownBy.empty()) {
        appearances_.clear(hoverAsk_->shownBy, kHoverAppearance);
        hoverAsk_->shownBy.clear();
        appearancesDirty_ = true;
        requestFrame();
    }
}

bool Core::askClick(const ClickAsk& click, double x, double y, bool shift) {
    (void)x;
    (void)y;
    if ((hooked_ & GeoHookClick) == 0) {
        return false;
    }
    // A click still waiting is done as it would be without the hook: clicks are never lost.
    if (clickAsk_) {
        const ClickAsk waiting = *clickAsk_;
        clickAsk_.reset();
        clickDefault(waiting);
    }
    const u32 mark = click.label ? click.label->mark + 1 : click.mark;
    const HookSubject subject = mark != 0 ? markSubject(mark - 1) : partSubject(click.clickedId);
    const HookAsked asked = hookAsked(GeoHookClick, subject);
    if (!asked.any) {
        return false; // in no answering session's scope: the viewer's own click
    }
    std::string under = subject.under;
    const auto add = [&](std::string_view member) {
        under = under == "{}"
                    ? "{" + std::string(member) + "}"
                    : under.substr(0, under.size() - 1) + ", " + std::string(member) + "}";
    };
    if (shift) {
        add(R"("shift": true)");
    }
    if (hookScoped_) {
        add("\"for\": " + asked.owners);
    }
    clickAsk_ = click;
    clickAsk_->ask = nextHookAsk_++;
    clickAsk_->deadline = host_.now() + kClickSeconds;
    emit(GeoEventHookAsk, under.c_str(), 0, GEO_NO_NODE, clickAsk_->ask, GeoHookClick);
    requestFrame();
    return true;
}

// Selects what the targets name, in place of the selection, as a click on them would.
void Core::selectTargets(std::string_view text) {
    json::Reader r(text);
    if (r.peek() != json::Reader::Kind::Array) {
        return;
    }
    bool extend = false;
    r.beginArray();
    while (r.nextItem()) {
        annotate::Target target;
        std::string why;
        u32 document = 0;
        if (!annotate::target(r, target, why, &document) || document >= scene_.documentCount() ||
            !scene_.document(document).hasModel()) {
            continue;
        }
        const annotate::Addresses addresses(scene_.document(document).model());
        for (const u32 node : addresses.resolve(target).nodes) {
            interaction_.selectNode({document, node}, extend);
            extend = true;
        }
    }
    if (!extend) {
        interaction_.clearSelection();
    }
    stateChanged();
}

void Core::answerHook(std::string owner, u32 ask, std::string_view text) {
    // {"default": true}, {"show": [...]}, {"select": [...]}, {"rows": [...]}, or {} for nothing.
    bool fallBack = false;
    std::string_view show, select, rows;
    std::string title, program;
    json::Reader r(text);
    if (r.peek() == json::Reader::Kind::Object) {
        r.beginObject();
        std::string name;
        while (r.nextMember(name)) {
            if (name == "default") {
                bool value = false;
                fallBack = r.boolean(value) && value;
            } else if (name == "show") {
                r.raw(show);
            } else if (name == "select") {
                r.raw(select);
            } else if (name == "rows") {
                r.raw(rows);
            } else if (name == "title" && r.peek() == json::Reader::Kind::String) {
                r.string(title);
            } else if (name == "program" && r.peek() == json::Reader::Kind::String) {
                r.string(program);
            } else {
                r.skip();
            }
        }
    }
    if (hoverAsk_ && hoverAsk_->ask == ask && (hooked_ & GeoHookHover) != 0) {
        HoverAsk& asked = *hoverAsk_;
        if (asked.answered) {
            return; // an ask is answered once
        }
        asked.answered = true;
        if (fallBack) {
            // The kit's own hover; and with a show, that as well.
            hoverFalls();
        } else if (asked.fallen) {
            // Late: it replaces the default, the pointer being where it was asked.
            asked.fallen = false;
            kitHovers(false);
            refreshHover();
        }
        clearHoverAnswer();
        if (!show.empty()) {
            annotate::Appearance appearance;
            std::string error;
            const std::string params = "{\"id\": \"hover\", \"items\": " + std::string(show) + "}";
            if (annotate::readAppearance(params, appearance, error)) {
                appearance.id = std::string(kHoverAppearance);
                (void)appearances_.set(owner, std::move(appearance), scene_);
                asked.shownBy = std::move(owner);
                appearancesDirty_ = true;
            }
        }
        requestFrame();
        return;
    }
    if (cardAsk_ && cardAsk_->ask == ask && (hooked_ & GeoHookCard) != 0) {
        // Late, it still shows, the card being about what it was asked about.
        cardAsk_->settled = true;
        cardAnswered_ = !fallBack;
        cardProgram_.clear();
        if (cardAnswered_ && !rows.empty()) {
            u32 client = 0;
            if (owner.size() > 1 && owner[0] == 'c') {
                std::from_chars(owner.data() + 1, owner.data() + owner.size(), client);
            }
            std::string declared = fmt(R"([{{"client": {}, "name": )", client);
            json::writeString(declared, program.empty() ? std::string_view("program") : program);
            declared += R"(, "panels": [{"id": "card", "title": )";
            json::writeString(declared, title);
            declared += ", \"rows\": ";
            declared += rows;
            declared += "}]}]";
            std::string error;
            if (!annotate::readPrograms(declared, cardProgram_, error)) {
                cardProgram_.clear();
            }
        }
        publishDetail();
        return;
    }
    if (clickAsk_ && clickAsk_->ask == ask) {
        const ClickAsk click = *clickAsk_;
        clickAsk_.reset();
        if (fallBack) {
            clickDefault(click);
        } else if (!select.empty()) {
            selectTargets(select);
        }
        requestFrame();
    }
    // Anything else answers an ask gone by: a click done by default, a hover moved on.
}

std::string Core::cardAbout() const {
    std::string about = "{\"selection\": " + selectionJson(kCardSelected);
    if (const std::optional<std::pair<std::string, std::string>> focus = hooks_->focused()) {
        about += ", \"focus\": {\"layer\": ";
        json::writeString(about, focus->first);
        about += ", \"item\": ";
        json::writeString(about, focus->second);
        about += "}";
    }
    about += "}";
    return about;
}

bool Core::cardHeld() {
    if ((hooked_ & GeoHookCard) == 0) {
        return false;
    }
    std::string about = cardAbout();
    if (!cardAsk_ || cardAsk_->about != about) {
        cardAsk_.emplace();
        cardAsk_->ask = nextHookAsk_++;
        cardAsk_->about = std::move(about);
        cardAsk_->deadline = host_.now() + kCardSeconds;
        cardAnswered_ = false;
        emit(GeoEventHookAsk, cardAsk_->about.c_str(), 0, GEO_NO_NODE, cardAsk_->ask, GeoHookCard);
        requestFrame();
    }
    return !cardAsk_->settled;
}

const gallery::Display* Core::detail(float width, float& height) {
    if ((hooked_ & GeoHookCard) == 0 || !cardAnswered_) {
        return hooks_->card(width, detailFolded_, height);
    }
    height = 0.0f;
    cardDisplay_.clear();
    if (cardProgram_.empty()) {
        return nullptr; // answered with no card
    }
    height = annotate::layoutPrograms(cardProgram_, width, cardDisplay_, annotate::kCardPrograms,
                                      detailFolded_);
    return cardDisplay_.items().empty() ? nullptr : &cardDisplay_;
}

void Core::hookDeadlines(double now) {
    if (cardAsk_ && !cardAsk_->settled) {
        if (now >= cardAsk_->deadline) {
            cardAsk_->settled = true; // the viewer's card, until an answer comes
            publishDetail();
        } else {
            lastActivity_ = now;
        }
    }
    if (hoverAsk_ && !hoverAsk_->fallen && !hoverAsk_->answered) {
        if (now >= hoverAsk_->deadline) {
            hoverFalls();
        } else {
            lastActivity_ = now; // the frame clock runs on to its time
        }
    }
    if (clickAsk_) {
        if (now >= clickAsk_->deadline) {
            const ClickAsk click = *clickAsk_;
            clickAsk_.reset();
            clickDefault(click);
        } else {
            lastActivity_ = now;
        }
    }
}

} // namespace geo::engine
