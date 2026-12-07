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
#include <charconv>

namespace geo::engine {
namespace {

constexpr double kHoverSeconds = 0.050; // from outside the viewer (ADR 0023, decision 3)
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

void Core::askHover(std::string under) {
    clearHoverAnswer();
    hoverAsk_.emplace();
    hoverAsk_->ask = nextHookAsk_++;
    hoverAsk_->under = std::move(under);
    hoverAsk_->deadline = host_.now() + kHoverSeconds;
    emit(GeoEventHookAsk, hoverAsk_->under.c_str(), 0, GEO_NO_NODE, hoverAsk_->ask, GeoHookHover);
    requestFrame(); // and so the frame clock runs to the ask's time
}

void Core::hoverFalls() {
    if (!hoverAsk_ || hoverAsk_->fallen) {
        return;
    }
    hoverAsk_->fallen = true;
    clearHoverAnswer();
    // The kit hears of its own item under the pointer now, and shows its preview.
    const u32 kitMark = markHover_ != 0 && drawnMark(markHover_ - 1) ? 0 : markHover_;
    hooks_->hover(kitMark);
    refreshHover();
    requestFrame();
}

void Core::clearHoverAnswer() {
    if (hoverAsk_ && !hoverAsk_->shownBy.empty()) {
        appearances_.clear(hoverAsk_->shownBy, kHoverAppearance);
        hoverAsk_->shownBy.clear();
        appearancesDirty_ = true;
        requestFrame();
    }
}

std::string Core::partUnder(u32 id) const {
    const std::optional<scene::PickTarget> target =
        id != 0 ? scene_.resolve(id) : std::optional<scene::PickTarget>();
    const std::optional<std::pair<model::NodeRef, u32>> part =
        id != 0 ? interaction_.partAt(id) : std::nullopt;
    const std::optional<model::NodeRef> body =
        target ? interaction_.bodyOf(target->globalOccurrence) : std::nullopt;
    if (!part || !body) {
        return "{}";
    }
    return fmt(R"({{"document": {}, "node": {}, "part": {}, "face": {}}})", body->document,
               body->node, part->first.node, part->second);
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
    std::string under = "{}";
    const u32 mark = click.label ? click.label->mark + 1 : click.mark;
    if (mark != 0) {
        under = describeMark(mark - 1);
    } else {
        under = partUnder(click.clickedId);
    }
    if (shift) {
        under = under == "{}" ? std::string(R"({"shift": true})")
                              : under.substr(0, under.size() - 1) + R"(, "shift": true})";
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
            hoverFalls();
            return;
        }
        if (asked.fallen) {
            // Late: it replaces the default, the pointer being where it was asked.
            asked.fallen = false;
            hooks_->hover(0);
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
    if (const std::optional<std::pair<std::string, std::string>> focus = kit_.focused()) {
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
        return hooks_->card(width, height);
    }
    height = 0.0f;
    cardDisplay_.clear();
    if (cardProgram_.empty()) {
        return nullptr; // answered with no card
    }
    height = annotate::layoutPrograms(cardProgram_, width, cardDisplay_, annotate::kCardPrograms);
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
