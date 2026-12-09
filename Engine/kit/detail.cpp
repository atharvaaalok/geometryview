#include "kit/detail.h"

#include "base/fmt.h"
#include "gallery/panel.h"

#include <algorithm>

namespace geo::kit {

float layoutDetail(const Detail& detail, render::StyleName style, float width,
                   gallery::Display& out) {
    using namespace gallery;
    const render::ToneTable& tones = render::toneTable(style);
    const auto toneColour = [&](Tone tone) { return tones.swatches[u32(tone)]; };
    Panel panel(out, width);

    // Its head: its tone and layer, and where it stands among the items, with the fold control at
    // the line's end; its title; the placement framed.
    panel.block();
    panel.space(Panel::foldSpace());
    const float line = panel.height();
    panel.dot(toneColour(detail.tone), kPanelKind);
    const std::string kind = fmt("{} · {}", toneName(detail.tone), detail.layer);
    const std::string place = detail.count > 0 ? fmt("{} of {}", detail.index, detail.count) : "";
    panel.kind(kind, place, kPanelDotRoom, kPanelFoldRoom);
    panel.space();
    panel.text(detail.title, kPanelTitle, chrome::kInk, 3);
    if (detail.placements > 0) {
        panel.space();
        const std::string at =
            !detail.given ? fmt("Placement {} of {}", detail.placement, detail.placements)
            : detail.placeTitle.empty() ? fmt("Place {} of {}", detail.placement, detail.placements)
                                        : fmt("Place {} of {} · {}", detail.placement,
                                              detail.placements, detail.placeTitle);
        panel.text(at, kPanelSmall, chrome::kMuted, 2);
    }
    const float head = std::max(panel.height(), line + kPanelFold);
    panel.fold(detail.folded, line, head);
    if (detail.folded) {
        return head;
    }

    // What it says: line breaks kept, nothing else read into it.
    if (!detail.body.empty()) {
        panel.rule();
        panel.block();
        panel.text(detail.body, kPanelText, chrome::kInk);
    }

    // What it states: a row each, its key on the left and its value on the right, and Copy on the
    // heading's right, a small pill.
    if (!detail.facts.empty()) {
        panel.rule();
        panel.block();
        const float top = panel.height();
        panel.kind("Facts");
        constexpr float kPill = 20.0f, kPillPad = 8.0f;
        constexpr std::string_view kCopy = "Copy";
        const float pillWidth = textWidth(kCopy, kPanelSmall) + 2.0f * kPillPad;
        const float middle = top + 0.5f * lineHeightOf(kPanelKind);
        out.target(GeoTargetDetail, 0);
        out.rect(width - pillWidth, middle - 0.5f * kPill, pillWidth, kPill, chrome::kPaper,
                 chrome::kInk, kPanelRule, 0.5f * kPill);
        out.text(kCopy, kPanelSmall, chrome::kInk, width - pillWidth + kPillPad,
                 middle - 0.5f * lineHeightOf(kPanelSmall) + ascentOf(kPanelSmall),
                 pillWidth - 2.0f * kPillPad);
        out.target(GeoTargetNone, 0);
        panel.space(0.5f * (kPill - lineHeightOf(kPanelKind)));
        for (const Fact& fact : detail.facts) {
            panel.space(4.0f);
            panel.value(fact.key, fact.value);
        }
    }

    // What it tones: each emphasis's names, or what it asked for and why nothing answered.
    if (!detail.names.empty()) {
        panel.rule();
        panel.block();
        panel.kind("Tones");
        for (const DetailName& name : detail.names) {
            panel.space(4.0f);
            panel.dot(toneColour(name.tone), kPanelText);
            panel.text(name.text, kPanelText, name.problem ? chrome::kMuted : chrome::kInk, 2,
                       kPanelDotRoom);
        }
        if (detail.moreNames > 0) {
            panel.space(4.0f);
            panel.text(fmt("and {} more", detail.moreNames), kPanelText, chrome::kMuted, 1,
                       kPanelDotRoom);
        }
    }
    return panel.height();
}

std::string factsText(std::span<const Fact> facts) {
    std::string out;
    const auto add = [&](std::string_view text) {
        for (const char c : text) {
            out += c == '\t' || c == '\n' || c == '\r' ? ' ' : c;
        }
    };
    for (const Fact& fact : facts) {
        add(fact.key);
        out += '\t';
        add(fact.value);
        out += '\n';
    }
    return out;
}

} // namespace geo::kit
