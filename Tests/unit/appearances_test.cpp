// Extensions' appearances (ADR 0023, decision 2, "Appearance"; annotate/appearances.h):
// appearance.set's params read, what can't be shown skipped and said, limits refusing the whole,
// and every extension's composed over the scene, a later setting winning field by field wherever
// the nodes they name nest, then written into a copy of the person's state.
#include "annotate/appearances.h"
#include "base/fmt.h"
#include "row_fixture.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using namespace geo;
using namespace geo::annotate;

namespace {

Appearance read(const std::string& text) {
    Appearance appearance;
    std::string error;
    REQUIRE_MESSAGE(readAppearance(text, appearance, error), error);
    return appearance;
}

std::string refusal(const std::string& text, const AppearanceLimits& limits = {}) {
    Appearance appearance;
    std::string error;
    CHECK_FALSE(readAppearance(text, appearance, error, limits));
    return error;
}

void set(Appearances& appearances, const std::string& owner, const std::string& text,
         const scene::Scene& scene, std::string* report = nullptr) {
    std::string said = appearances.set(owner, read(text), scene);
    if (report != nullptr) {
        *report = std::move(said);
    }
}

constexpr u32 kRed = Applied::kPaintColor | 0x0000FFu;
constexpr u32 kBlue = Applied::kPaintColor | 0xFF0000u;

} // namespace

TEST_CASE("an appearance's items name targets and give each field, or are skipped and said") {
    const Appearance appearance = read(R"({"id": "heat", "items": [
        {"target": {"occurrence": ["#1"]}, "colour": "#ff000080"},
        {"targets": [{"part": "#5"}, {"names": ["row", "plate"]}], "tone": "critical", "lit": true,
         "colour": "#0000ff", "opacity": 0.25, "hidden": false},
        {"target": {"part": "#5", "faces": ["#7"]}, "tone": "note", "hidden": true},
        {"colour": "#ff0000"},
        {"target": {"part": "#5"}},
        {"target": {"part": "#5", "faces": ["#7"]}, "colour": "#ff0000"},
        {"target": {"part": "#5"}, "colour": "red"},
        {"target": {"part": "#5"}, "opacity": 2},
        {"target": {"part": "#5"}, "lit": "yes"},
        {"targets": [], "lit": true},
        {"target": {"occurrence": []}, "lit": true},
        {"target": {"part": "#5"}, "quiet": true},
        {"target": {"part": "#5"}, "quiet": "yes"},
        {"target": {"part": "#5", "faces": ["#7"]}, "quiet": true}]})");
    CHECK(appearance.id == "heat");
    REQUIRE(appearance.items.size() == 14);
    CHECK(appearance.items[11].quiet == true);
    // A colour's alpha is its opacity, unless one is given.
    CHECK(appearance.items[0].color == 0xFF0000FFu);
    CHECK(appearance.items[0].opacity == doctest::Approx(128.0 / 255.0));
    const AppearanceItem& second = appearance.items[1];
    CHECK(second.targets.size() == 2);
    CHECK(second.tone == Tone::Critical);
    CHECK(second.color == 0xFFFF0000u);
    CHECK(second.opacity == doctest::Approx(0.25));
    CHECK(second.hidden == false);
    CHECK(second.lit == true);
    CHECK(appearance.items[2].targets[0].target.faces.size() == 1);
    // Skipped in their places, each said.
    REQUIRE(appearance.skipped.size() == 10);
    CHECK(appearance.skipped[0] == "Item 3: it names nothing.");
    CHECK(appearance.skipped[1] ==
          "Item 4: it gives nothing: a colour, tone, opacity, quiet, hidden or lit.");
    CHECK(appearance.skipped[2] == "Item 5: a face takes a tone, hidden or lit; a colour, an "
                                   "opacity and quiet are a part's.");
    CHECK(appearance.skipped[3] == "Item 6: its colour is not \"#rrggbb\" or \"#rrggbbaa\".");
    CHECK(appearance.skipped[4] == "Item 7: its opacity is not from 0 to 1.");
    CHECK(appearance.skipped[5] == "Item 8: its lit is not true, false or \"#rrggbb\".");
    CHECK(appearance.skipped[6] == "Item 9: it names nothing.");
    CHECK(appearance.skipped[7] == "Item 10: its occurrence is not 1 to 256 ids like \"#12\".");
    CHECK(appearance.skipped[8] == "Item 12: its quiet is not true or false.");
    CHECK(appearance.skipped[9] == "Item 13: a face takes a tone, hidden or lit; a colour, an "
                                   "opacity and quiet are a part's.");
    CHECK(appearance.items[3].targets.empty());
}

TEST_CASE("an appearance without an id or items, or past a limit, is refused whole") {
    CHECK(refusal(R"({"items": []})") == "The appearance has no id.");
    CHECK(refusal(R"({"id": "a"})") == "The appearance has no items.");
    CHECK(refusal(R"({"id": "a b", "items": []})") ==
          "The appearance's id is not 1 to 64 letters, digits and . _ : -.");
    CHECK(refusal(R"({"id": "a", "items": {}})") == "The appearance's items are not a list.");
    CHECK(refusal(R"([])") == "An appearance is a JSON object.");
    AppearanceLimits limits;
    limits.items = 1;
    CHECK(refusal(R"({"id": "a", "items": [{"target": {"part": "#5"}, "lit": true},
                                          {"target": {"part": "#5"}, "lit": true}]})",
                  limits) == "The appearance has more than 1 items.");
    limits = {};
    limits.targets = 2;
    CHECK(refusal(R"({"id": "a", "items": [{"targets": [{"part": "#5"}, {"part": "#6"}],
                                            "lit": true},
                                           {"target": {"part": "#5"}, "lit": true}]})",
                  limits) == "The appearance's items name more than 2 targets.");
    limits = {};
    limits.bytes = 8;
    CHECK(refusal(R"({"id": "a", "items": []})", limits) == "An appearance is at most 8 bytes.");

    // A list of them, as a picture takes a session's, shares the limits.
    std::vector<Appearance> list;
    std::string error;
    limits = {};
    limits.targets = 2;
    CHECK(readAppearances(R"([{"id": "a", "items": [{"target": {"part": "#5"}, "lit": true}]},
                              {"id": "b", "items": [{"target": {"part": "#5"}, "lit": true}]}])",
                          list, error, limits));
    CHECK(list.size() == 2);
    CHECK_FALSE(readAppearances(R"([{"id": "a", "items": [{"target": {"part": "#5"}, "lit": true},
                                    {"target": {"part": "#5"}, "lit": true}]},
                                    {"id": "b", "items": [{"target": {"part": "#5"}, "lit": true}]}])",
                                list, error, limits));
    CHECK(error == "Appearance 1: The appearance's items name more than 0 targets.");
}

TEST_CASE("appearances compose: a later setting wins, field by field, wherever the nodes nest") {
    // Three bolts (occurrences 0 to 2, product #5) and a plate (3) under the row (#1).
    test::Row row;
    const scene::Scene& scene = row.scene;
    Appearances appearances;
    CHECK(appearances.compose(scene).empty());

    std::string report;
    set(appearances, "a", R"({"id": "heat", "items": [
        {"target": {"occurrence": ["#1"]}, "colour": "#ff0000", "opacity": 0.5},
        {"target": {"occurrence": ["#1", "#12"]}, "tone": "critical", "hidden": true},
        {"target": {"occurrence": ["#99"]}, "lit": true}]})",
        scene, &report);
    CHECK(report == R"({"appearance": "heat", "items": 3, "applied": 2, "problems": [)"
                    R"({"item": 2, "target": 0, "status": "missing", "step": 0}]})");
    Applied applied = appearances.compose(scene);
    const u32 critical = Applied::kPaintTone | toneCode(Tone::Critical);
    CHECK(applied.paint == std::vector<u32>{kRed, critical, kRed, kRed});
    CHECK(applied.alpha == std::vector<u8>{128, 128, 128, 128});
    CHECK(applied.flags == std::vector<u8>{0, Applied::kHidden, 0, 0});
    CHECK(applied.faces.empty());

    // Another's, set after: it wins where it gives the same field, and only there.
    set(appearances, "b", R"({"id": "x", "items": [
        {"target": {"part": "#5"}, "colour": "#0000ff", "opacity": 1, "lit": true}]})",
        scene);
    applied = appearances.compose(scene);
    CHECK(applied.paint == std::vector<u32>{kBlue, kBlue, kBlue, kRed});
    CHECK(applied.alpha == std::vector<u8>{255, 255, 255, 128});
    CHECK(applied.flags ==
          std::vector<u8>{Applied::kLit, Applied::kHidden | Applied::kLit, Applied::kLit, 0});

    // Set again, the first goes last, and wins in its turn.
    set(appearances, "a", R"({"id": "heat", "items": [
        {"target": {"occurrence": ["#1"]}, "opacity": 0.5}]})",
        scene);
    applied = appearances.compose(scene);
    CHECK(applied.paint == std::vector<u32>{kBlue, kBlue, kBlue, 0});
    CHECK(applied.alpha == std::vector<u8>{128, 128, 128, 128});

    // An inner node given later wins over the outer; an outer given later wins over the inner.
    set(appearances, "a", R"({"id": "show", "items": [
        {"target": {"occurrence": ["#1"]}, "hidden": true},
        {"target": {"occurrence": ["#1", "#12"]}, "hidden": false},
        {"target": {"occurrence": ["#1", "#13"]}, "tone": "note"},
        {"target": {"occurrence": ["#1"]}, "tone": "caution"}]})",
        scene);
    applied = appearances.compose(scene);
    const u32 caution = Applied::kPaintTone | toneCode(Tone::Caution);
    CHECK(applied.paint == std::vector<u32>{caution, caution, caution, caution});
    CHECK(applied.flags == std::vector<u8>{Applied::kHidden | Applied::kLit, Applied::kLit,
                                           Applied::kHidden | Applied::kLit, Applied::kHidden});

    // Quiet: the style's quiet look, the kit's context's, a tone with no tone's code; a colour or
    // tone in the same item wins; not quiet, its own look again, over what came before.
    set(appearances, "a", R"({"id": "q", "items": [
        {"target": {"occurrence": ["#1"]}, "quiet": true},
        {"target": {"occurrence": ["#1", "#12"]}, "quiet": true, "tone": "note"},
        {"target": {"occurrence": ["#1", "#13"]}, "quiet": false}]})",
        scene);
    applied = appearances.compose(scene);
    const u32 note = Applied::kPaintTone | toneCode(Tone::Note);
    CHECK(applied.paint == std::vector<u32>{Applied::kPaintTone, note, 0, Applied::kPaintTone});
    CHECK(appearances.clear("a", "q"));

    // Each owner clears its own: by id, then all.
    CHECK_FALSE(appearances.clear("b", "heat"));
    CHECK(appearances.clear("a", "show"));
    CHECK(appearances.clear("b", ""));
    applied = appearances.compose(scene);
    CHECK(applied.paint.empty());
    CHECK(applied.flags.empty());
    CHECK(applied.alpha == std::vector<u8>{128, 128, 128, 128});
    CHECK(appearances.clear("a", ""));
    CHECK(appearances.empty());
    CHECK(appearances.compose(scene).empty());

    // Faces need the file's ids for them, which this row doesn't have: said, and nothing applied.
    set(appearances, "a", R"({"id": "f", "items": [
        {"target": {"part": "#5", "faces": ["#7"]}, "lit": true}]})",
        scene, &report);
    CHECK(report == R"({"appearance": "f", "items": 1, "applied": 0, "problems": [)"
                    R"({"item": 0, "target": 0, "status": "unsupported"}]})");
    CHECK(appearances.compose(scene).empty());
}

TEST_CASE("a part lit in a colour of its own: up to seven colours at once, then the style's") {
    test::Row row;
    const scene::Scene& scene = row.scene;
    Appearances appearances;
    // A lit colour's alpha is no opacity; false unlights.
    const Appearance read1 = read(R"({"id": "l", "items": [
        {"target": {"part": "#5"}, "lit": "#2060d0"},
        {"target": {"part": "#5"}, "lit": "#2060d080"},
        {"target": {"part": "#5"}, "lit": "blue"}]})");
    CHECK(read1.items[0].lit == true);
    CHECK(read1.items[0].litColor == 0xD06020u);
    CHECK(read1.items[1].litColor == 0xD06020u);
    CHECK_FALSE(read1.items[1].opacity.has_value());
    REQUIRE(read1.skipped.size() == 1);
    CHECK(read1.skipped[0] == "Item 2: its lit is not true, false or \"#rrggbb\".");

    // The bolts lit blue, the plate in the style's colour; the third bolt's later colour wins.
    set(appearances, "a", R"({"id": "lit", "items": [
        {"target": {"part": "#5"}, "lit": "#2060d0"},
        {"target": {"occurrence": ["#1", "#13"]}, "lit": "#d03030"},
        {"target": {"occurrence": ["#1", "#14"]}, "lit": true}]})",
        scene);
    Applied applied = appearances.compose(scene);
    CHECK(applied.flags ==
          std::vector<u8>{Applied::kLit, Applied::kLit, Applied::kLit, Applied::kLit});
    REQUIRE(applied.litColors.size() == 2);
    const u8 first = applied.litColor[0];
    CHECK(applied.litColors[first - 1] == 0xD06020u);
    CHECK(applied.litColor[1] == first);
    CHECK(applied.litColors[applied.litColor[2] - 1] == 0x3030D0u); // #13, the third bolt
    CHECK(applied.litColor[3] == 0);                                // the style's

    // Written into the state: lit, with the colour's place.
    model::FaceState state;
    state.resize(std::vector<u32>{4, 4, 4, 2});
    apply(state, applied);
    const auto colorOf = [&](u32 o) {
        return (state.occurrenceWords()[o].flags & kStateLitColorMask) >> kStateLitColorShift;
    };
    CHECK(colorOf(0) == first);
    CHECK(colorOf(3) == 0);
    CHECK((state.occurrenceWords()[3].flags & kStateLit) != 0);
}

TEST_CASE("what appearances give is written into a copy of the person's state") {
    model::FaceState state;
    const std::vector<u32> faceCounts{4, 4, 4, 2};
    state.resize(faceCounts);
    state.set({1, model::Target::kWholeOccurrence}, kStateSelected, true);
    Applied applied;
    applied.alpha = {255, 128, 0, 255};
    applied.flags = {Applied::kLit, 0, 0, Applied::kHidden};
    applied.faces = {{0, 2, toneCode(Tone::Caution), Applied::kHidden}, {1, 3, 0, Applied::kLit}};
    apply(state, applied);
    const auto word = [&](u32 o) { return state.occurrenceWords()[o].flags; };
    CHECK((word(0) & kStateLit) != 0);
    // Faded, which is no ghost: it is still picked, and what the person ghosts is theirs.
    CHECK((word(1) & kStateFaded) != 0);
    CHECK((word(1) & kStateGhost) == 0);
    CHECK((word(0) & kStateFaded) == 0);
    CHECK((word(1) & kStateSelected) != 0); // the person's own kept
    CHECK((word(2) & kStateHidden) != 0);   // no opacity is hidden
    CHECK((word(3) & kStateHidden) != 0);
    const auto face = [&](u32 o, u32 f) {
        return state.faceBytes()[state.occurrenceWords()[o].facePage + f];
    };
    CHECK((face(0, 2) & kStateHidden) != 0);
    CHECK(((face(0, 2) >> kFaceToneShift) & kFaceToneCodes) == toneCode(Tone::Caution));
    CHECK((face(1, 3) & kFaceLit) != 0);
    CHECK((face(1, 2) & kFaceLit) == 0);
    // A tone given after keeps the face lit.
    state.setFaceTone(1, 3, toneCode(Tone::Note));
    CHECK((face(1, 3) & kFaceLit) != 0);
}
