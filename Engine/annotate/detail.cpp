#include "annotate/detail.h"

#include "base/fmt.h"
#include "gallery/panel.h"

namespace geo::annotate {

float layoutDetail(const Detail& detail, render::StyleName style, float width,
                   gallery::Display& out) {
    using namespace gallery;
    const render::ToneTable& tones = render::toneTable(style);
    const auto toneColour = [&](Tone tone) { return tones.swatches[u32(tone)]; };
    Panel panel(out, width);

    // Its tone and layer, and where it stands among the items; its title; the placement framed.
    panel.block();
    panel.dot(toneColour(detail.tone), kPanelKind);
    const std::string kind = fmt("{} · {}", toneName(detail.tone), detail.layer);
    const std::string place = detail.count > 0 ? fmt("{} of {}", detail.index, detail.count) : "";
    panel.kind(kind, place, kPanelDotRoom);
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

    // What it says: line breaks kept, nothing else read into it.
    if (!detail.body.empty()) {
        panel.rule();
        panel.block();
        panel.text(detail.body, kPanelText, chrome::kInk);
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

} // namespace geo::annotate
