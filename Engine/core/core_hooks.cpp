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

namespace geo::engine {
namespace {

constexpr double kHoverSeconds = 0.050; // from outside the viewer (ADR 0023, decision 3)
constexpr double kClickSeconds = 0.200;
constexpr std::string_view kHoverAppearance = "#hover"; // no program's id: they have no '#'

} // namespace

void Core::setHooks(u32 hooks) {
    hooked_ = hooks & (GeoHookHover | GeoHookClick);
    if ((hooked_ & GeoHookHover) == 0 && hoverAsk_) {
        hoverFalls();
        hoverAsk_.reset();
    }
    if ((hooked_ & GeoHookClick) == 0 && clickAsk_) {
        const ClickAsk click = *clickAsk_;
        clickAsk_.reset();
        clickDefault(click);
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
    // {"default": true}, {"show": [...]}, {"select": [...]}, or {} for nothing.
    bool fallBack = false;
    std::string_view show, select;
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

void Core::hookDeadlines(double now) {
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
