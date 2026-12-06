// The kit on the capability layer alone (ADR 0023, decision 6): driven through a stand-in for the
// core that only records what it is asked, it shows a layer, draws and tones it, focuses an item,
// frames it clear of its card with its section and close view, previews an item under the pointer,
// and leaves the focus, as the core sees all of it.
#include "annotate/hooks.h"
#include "kit/kit.h"
#include "row_fixture.h"

#include <doctest/doctest.h>

#include <format>
#include <string>
#include <utility>
#include <vector>

using namespace geo;
using namespace geo::annotate;
using geo::test::Row;

namespace {

struct StandIn final : Capabilities {
    const scene::Scene& shown;
    std::vector<OpenFile> files;
    Marks drawn;
    Composed toned;
    Presentation presentation;
    DrawingFocus drawing;
    render::Section section;
    std::optional<DetailView> extra;
    bool card = false;
    std::optional<Aabb> framed;
    u32 flownBack = 0;
    u32 labelHover = 0;
    u32 cardChanges = 0;
    std::vector<std::pair<GeoEventKind, std::string>> events;

    StandIn(const scene::Scene& scene, std::vector<OpenFile> open)
        : shown(scene), files(std::move(open)) {}

    const scene::Scene& scene() const override { return shown; }
    std::vector<OpenFile> openFiles() const override { return files; }
    std::optional<u64> readFaces(u32, const std::vector<u32>&) override { return std::nullopt; }
    bool drawsMeshes() const override { return false; }
    render::StyleName style() const override { return render::StyleName::Illustration; }
    void setMarks(Marks marks) override { drawn = std::move(marks); }
    const Marks& marks() const override { return drawn; }
    void setLabelHover(u32 mark) override { labelHover = mark; }
    void setComposed(const Composed& composed) override { toned = composed; }
    void setPresentation(const Presentation& p, const DrawingFocus& d) override {
        presentation = p;
        drawing = d;
    }
    nav::Camera camera() const override { return {}; }
    void frame(const Aabb& box, const nav::Camera&, bool) override { framed = box; }
    void flyBack(const std::optional<nav::Camera>&) override { ++flownBack; }
    void setSection(const render::Section& s) override { section = s; }
    void setExtraView(const std::optional<DetailView>& view) override { extra = view; }
    void setCardShown(bool on) override { card = on; }
    void cardChanged() override { ++cardChanges; }
    void hoverChanged() override {}
    void emit(GeoEventKind kind, std::string_view message) override {
        events.emplace_back(kind, std::string(message));
    }
    void requestFrame() override {}
};

const std::string kLayer = R"({"schema": "geometryview.annotations/1", "id": "s", "title": "T",
  "items": [{"id": "a", "title": "Bolts",
             "emphasis": [{"target": {"part": "#5"}, "tone": "critical"}],
             "view": {"section": [{"point": [0, 0, 6], "normal": [0, 0, 1]}],
                      "detail": {"at": [20, 2, 6], "size": 4, "letter": "B"}},
             "shapes": [{"kind": "point", "at": [20, 2, 12]}]}]})";

} // namespace

TEST_CASE("the kit shows, focuses and leaves an item through the capabilities alone") {
    Row row;
    StandIn core(row.scene, row.files);
    kit::Kit kit(core);

    // Its report and the list come at once: the file it is for is open.
    kit.setAnnotations(kLayer);
    REQUIRE(core.events.size() >= 2);
    CHECK(core.events[0].first == GeoEventAnnotations);
    CHECK(core.events.back().first == GeoEventAnnotationLayers);

    // Drawn and toned when the core asks before a frame: the three bolts critical, the plate not.
    kit.syncAppearance();
    REQUIRE(core.drawn.items.size() == 1);
    REQUIRE(core.toned.tones.size() == 4);
    for (u32 b = 0; b < 3; ++b) {
        CHECK(core.toned.tones[b] == toneCode(Tone::Critical));
    }
    CHECK(core.toned.tones[3] == 0);
    CHECK_FALSE(core.presentation.focused);
    CHECK(core.drawing.markFocus == 0);

    // Focused: framed clear of its card, cut by its section, with its close view, the others'
    // marks stepping back, and said.
    kit.focus("s", "a");
    CHECK(core.card);
    CHECK(core.section.any());
    REQUIRE(core.framed);
    CHECK(core.framed->min.x <= 0.0);
    CHECK(core.framed->max.x >= 44.0);
    REQUIRE(core.extra);
    CHECK(core.extra->letter == "B");
    CHECK(core.presentation.focused);
    CHECK(core.drawing.markFocus == 1);
    CHECK(core.events.back().first == GeoEventFocusChanged);
    CHECK(core.events.back().second == R"({"layer": "s", "item": "a"})");
    float height = 0.0f;
    CHECK(kit.card(258.0f, height) != nullptr);
    CHECK(height > 0.0f);
    CHECK(kit.describe(0) == R"({"layer": "s", "item": "a"})");
    CHECK(kit.describe(1) == "{}");

    // A click on its marks leaves it: the card, the section and the close view go, the view flies
    // back, and that is said.
    const u32 changes = core.cardChanges;
    kit.click(0);
    CHECK_FALSE(kit.focused());
    CHECK_FALSE(core.card);
    CHECK_FALSE(core.section.any());
    CHECK_FALSE(core.extra);
    CHECK(core.flownBack == 1);
    CHECK(core.events.back().first == GeoEventFocusChanged);
    CHECK(core.events.back().second.empty());
    CHECK(core.cardChanges > changes);
    kit.syncAppearance();
    CHECK_FALSE(core.presentation.focused);
    CHECK(core.drawing.markFocus == 0);

    // Under the pointer, it shows as its focus would, and is said; and stops when the pointer goes.
    CHECK(kit.hover(1));
    CHECK(kit.hovered() == R"({"layer": "s", "item": "a"})");
    kit.syncAppearance();
    CHECK(core.presentation.focused);
    CHECK(core.drawing.markFocus == 1);
    CHECK(kit.hover(0));
    CHECK(kit.hovered().empty());
    kit.syncAppearance();
    CHECK_FALSE(core.presentation.focused);

    // Its row in the list shows its label as hovered.
    kit.hoverRow("s", "a");
    CHECK(core.labelHover == 1);
    kit.hoverRow("s", "");
    CHECK(core.labelHover == 0);
}
