// A session's say in what the view shows (protocol-2.md, "Views" and "Focus and hover"): a close
// view beside the main one, one of its drawn items focused while the others step back, or shown as
// hovered; and going back from a framing that turned about its box. These are the kit's own
// capabilities (annotate/hooks.h), offered to every session: the kit's focus and detail view come
// first, a session's show while the kit has none.

#include "base/for_size.h"
#include "base/json.h"
#include "core/core.h"

#include <algorithm>
#include <cmath>

namespace geo::engine {
namespace {

constexpr usize kMostViews = 64; // a session's, at most; the hub keeps them to fewer

// A drawn item: its drawing's id and its place among the drawing's items.
bool readItem(const json::Value& params, std::string& drawingId, u32& index) {
    const json::Value& drawing = params["drawing"];
    const json::Value& item = params["item"];
    if (!drawing.isString() || !item.isNumber()) {
        return false;
    }
    const double n = item.asNumber();
    if (!(n >= 0.0 && n < 1e9) || n != std::floor(n)) {
        return false;
    }
    drawingId = drawing.asString();
    index = u32(n);
    return true;
}

// The letters marking a view: 1 to 3 letters or digits, as a detail view's (annotate/drawing.h).
bool letterOk(std::string_view letter) {
    return !letter.empty() && letter.size() <= 3 &&
           std::all_of(letter.begin(), letter.end(), [](char c) {
               return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
           });
}

} // namespace

void Core::cameraBack(bool fly) {
    if (cameraBeforeTurn_) {
        const nav::Camera back = *cameraBeforeTurn_;
        cameraBeforeTurn_.reset();
        if (fly) {
            flyTo(back);
        } else {
            flight_.cancel();
            camera_ = back;
            orbit_.navigated();
            navigated();
        }
    }
    orbit_.setVisibleBounds(visible_);
    requestFrame();
}

std::optional<u32> Core::drawnMarkOf(const DrawnRef& ref) const {
    for (usize i = 0; i < drawnItems_.size(); ++i) {
        const annotate::DrawnItem& drawn = drawnItems_[i];
        if (drawn.item == ref.item && drawings_.owner(drawn.drawing) == ref.owner &&
            drawings_.id(drawn.drawing) == ref.drawing) {
            return kitItems_ + u32(i);
        }
    }
    return std::nullopt;
}

void Core::refocus() {
    annotate::DrawingFocus next = kitFocus_;
    bool drawn = false;
    if (next.markFocus == 0 && ownerFocus_) {
        if (const std::optional<u32> mark = drawnMarkOf(ownerFocus_->item)) {
            next = {.markFocus = *mark + 1,
                    .meshContext = ownerFocus_->meshContext,
                    .quietMeshes = ownerFocus_->quietMeshes};
            drawn = true;
        }
    }
    if (next != drawingFocus_ || drawn != focusDrawn_) {
        drawingFocus_ = next;
        focusDrawn_ = drawn;
        ++presentation_; // the meshes show by it too
        requestFrame();
    }
    std::optional<u32> hovered;
    if (ownerHover_) {
        hovered = drawnMarkOf(*ownerHover_);
    }
    const u32 hover = hovered ? *hovered + 1 : 0;
    if (hover != ownerHoverMark_) {
        ownerHoverMark_ = hover;
        requestFrame(); // its label shows
    }
}

const annotate::DetailView* Core::shownView() const {
    if (extraView_) {
        return &*extraView_;
    }
    return ownerViews_.empty() ? nullptr : &ownerViews_.back().view;
}

GEO_FOR_SIZE void Core::present(std::string owner, std::string_view method, std::string_view text) {
    json::Value params;
    std::string error;
    if (!json::parse(text.empty() ? std::string_view("{}") : text, params, error,
                     {.bytes = 1 << 16, .depth = 8}) ||
        !params.isObject()) {
        return; // the hub checked; nothing else sends
    }
    const auto ownViews = [&](std::string_view id) {
        return [&owner, id](const OwnerView& v) {
            return v.owner == owner && (id.empty() || v.id == id);
        };
    };
    if (method == "views.set") {
        const json::Value& id = params["id"];
        const json::Value& at = params["at"];
        const json::Value& size = params["size"];
        const json::Value& letter = params["letter"];
        if (!id.isString() || id.asString().empty() || at.size() != 3 || !size.isNumber()) {
            return;
        }
        annotate::DetailView view;
        for (usize i = 0; i < 3; ++i) {
            if (!at[i].isNumber() || !std::isfinite(at[i].asNumber())) {
                return;
            }
        }
        view.at = {at[usize(0)].asNumber(), at[usize(1)].asNumber(), at[usize(2)].asNumber()};
        view.size = size.asNumber();
        if (!(view.size > 0.0) || !std::isfinite(view.size)) {
            return;
        }
        if (letter.isString()) {
            if (!letterOk(letter.asString())) {
                return;
            }
            view.letter = letter.asString();
        }
        // Set again, it goes last: the last set shows.
        std::erase_if(ownerViews_, ownViews(id.asString()));
        if (usize(std::count_if(ownerViews_.begin(), ownerViews_.end(), ownViews(""))) >=
            kMostViews) {
            return;
        }
        ownerViews_.push_back({owner, id.asString(), std::move(view)});
    } else if (method == "views.clear") {
        const json::Value& id = params["id"];
        std::erase_if(ownerViews_, ownViews(id.isString() ? id.asString() : std::string()));
    } else if (method == "draw.focus" || method == "draw.hover") {
        const bool focus = method == "draw.focus";
        DrawnRef ref{.owner = owner, .drawing = {}, .item = 0};
        const bool given = readItem(params, ref.drawing, ref.item);
        if (!given) {
            // Left: the session's own, if it holds the focus or hover; another's stays.
            if (focus && ownerFocus_ && ownerFocus_->item.owner == owner) {
                ownerFocus_.reset();
            }
            if (!focus && ownerHover_ && ownerHover_->owner == owner) {
                ownerHover_.reset();
            }
        } else if (focus) {
            const std::string meshes =
                params["meshes"].isString() ? params["meshes"].asString() : std::string();
            ownerFocus_ = OwnerFocus{
                .item = std::move(ref),
                .meshContext = u8(meshes == "glass"    ? kStateGhost
                                  : meshes == "hidden" ? kStateHidden
                                                       : 0),
                .quietMeshes = meshes == "quiet",
            };
        } else {
            ownerHover_ = std::move(ref);
        }
        refocus();
    } else if (method == "section") {
        // Up to six planes, each {point, normal}, in place of yours; none, yours again. As a
        // section of yours does, it replaces the focused item's.
        const json::Value& planes = params["planes"];
        if (!planes.isArray() || planes.size() > 6) {
            return;
        }
        render::Section section;
        for (usize p = 0; p < planes.size(); ++p) {
            const json::Value& point = planes[p]["point"];
            const json::Value& normal = planes[p]["normal"];
            if (point.size() != 3 || normal.size() != 3) {
                return;
            }
            double values[6];
            for (usize i = 0; i < 6; ++i) {
                const json::Value& v = i < 3 ? point[i] : normal[i - 3];
                if (!v.isNumber() || !std::isfinite(v.asNumber())) {
                    return;
                }
                values[i] = v.asNumber();
            }
            section.addPlane(simd_make_double3(values[0], values[1], values[2]),
                             simd_make_double3(values[3], values[4], values[5]));
        }
        if (planes.size() > 0) {
            ownerSection_ = OwnerSection{owner, section};
            focusSection_ = {};
        } else if (ownerSection_ && ownerSection_->owner == owner) {
            ownerSection_.reset();
        }
    } else if (method == "clear") {
        std::erase_if(ownerViews_, ownViews(""));
        if (ownerSection_ && ownerSection_->owner == owner) {
            ownerSection_.reset();
        }
        if (ownerFocus_ && ownerFocus_->item.owner == owner) {
            ownerFocus_.reset();
        }
        if (ownerHover_ && ownerHover_->owner == owner) {
            ownerHover_.reset();
        }
        refocus();
    } else {
        return;
    }
    requestFrame();
}

} // namespace geo::engine
