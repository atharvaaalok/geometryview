// What programs declare for the person to use (annotate/programs.h): read within limits, keys
// granted in order, laid out with a target for every control, and used.

#include "annotate/programs.h"
#include "gallery.h"
#include "gallery/panel.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>

using namespace geo;
using namespace geo::annotate;

namespace {

const char* const kDeclared = R"([
  {"client": 3, "name": "glint", "version": "0.4.0",
   "commands": [{"id": "next", "title": "Next finding", "key": "N"},
                {"id": "rerun", "title": "Run the checks again", "key": "shift+r"},
                {"id": "fit", "title": "Uses GeometryView's key", "key": "f"}],
   "panels": [{"id": "checks", "title": "Checks", "rows": [
     {"kind": "heading", "text": "Summary"},
     {"kind": "value", "key": "Findings", "value": 12},
     {"kind": "text", "text": "Thin walls under 1.5 mm are flagged."},
     {"kind": "list", "items": ["housing", "cover"]},
     {"kind": "toggle", "id": "thin", "label": "Thin walls", "on": true},
     {"kind": "choice", "id": "level", "label": "Show", "options": ["errors", "all"], "value": "all"},
     {"kind": "button", "id": "export", "label": "Export the report"},
     {"kind": "dial", "id": "x"},
     {"kind": "toggle", "id": "thin", "label": "Again"}
   ]}]},
  {"client": 5, "name": "measure",
   "commands": [{"id": "measure", "title": "Measure", "key": "n"},
                {"id": "clear", "title": "Clear", "key": "ctrl+x"}]}
])";

// The targets the layout gave its controls, in order.
std::vector<u32> targetsOf(const gallery::Display& display) {
    std::vector<u32> targets;
    for (const GeoGalleryItem& item : display.items()) {
        if (item.target_kind == GeoTargetProgram &&
            (targets.empty() || targets.back() != item.target)) {
            targets.push_back(item.target);
        }
    }
    return targets;
}

// FNV-1a over a layout's items and text: the same natively and in WebAssembly.
u64 hashOf(const gallery::Display& display) {
    u64 hash = 14695981039346656037ull;
    const auto mix = [&](const void* data, usize size) {
        for (usize i = 0; i < size; ++i) {
            hash = (hash ^ static_cast<const u8*>(data)[i]) * 1099511628211ull;
        }
    };
    mix(display.items().data(), display.items().size() * sizeof(GeoGalleryItem));
    mix(display.textBuffer().data(), display.textBuffer().size());
    return hash;
}

} // namespace

TEST_CASE("programs' declarations are read within limits, what can't be read listed") {
    std::vector<Program> programs;
    std::string error;
    REQUIRE(readPrograms(kDeclared, programs, error));
    REQUIRE(programs.size() == 2);
    const Program& glint = programs[0];
    CHECK(glint.client == 3);
    CHECK(glint.name == "glint");
    CHECK(glint.version == "0.4.0");
    CHECK(glint.commands.size() == 3);
    REQUIRE(glint.panels.size() == 1);
    CHECK(glint.panels[0].rows.size() == 7);
    CHECK(glint.panels[0].rows[1].value == "12");
    CHECK(glint.panels[0].rows[4].on);
    CHECK(glint.panels[0].rows[5].chosen == 1);
    REQUIRE(glint.problems.size() == 2);
    CHECK(glint.problems[0] == "checks, row 8: a row's kind dial is not one this viewer knows");
    CHECK(glint.problems[1] == "checks, row 9: thin is used twice: the first is kept");

    // Past a count's limit, the first are kept.
    std::string many = R"([{"client": 1, "name": "many", "commands": [)";
    for (u32 i = 0; i < kMostCommands + 3; ++i) {
        many += std::string(i > 0 ? ", " : "") + R"({"id": "c)" + std::to_string(i) +
                R"(", "title": "C"})";
    }
    many += "]}]";
    REQUIRE(readPrograms(many, programs, error));
    CHECK(programs[0].commands.size() == kMostCommands);
    CHECK(programs[0].problems.front() == "more than 32 commands: the first 32 are kept");

    // A document over its limit, or not an array, is refused whole.
    CHECK_FALSE(readPrograms(std::string(kProgramsBytes + 1, ' '), programs, error));
    CHECK_FALSE(readPrograms(R"({"client": 1})", programs, error));
    CHECK(error == "The programs' declarations are an array.");
}

TEST_CASE("text given as something else is said to be not a string, not to be the wrong length") {
    std::vector<Program> programs;
    std::string error;
    REQUIRE(readPrograms(R"([{"client": 1, "name": "p",
      "commands": [{"id": "a", "title": 4}, {"id": "b"}, {"id": "c", "title": ""}],
      "panels": [{"id": "q", "title": "Q", "rows": [
        {"kind": "heading", "text": 1},
        {"kind": "text", "text": false},
        {"kind": "value", "key": 3, "value": 1},
        {"kind": "list", "items": ["a", 2]},
        {"kind": "toggle", "id": "t", "label": ["x"]},
        {"kind": "choice", "id": "h", "label": "H", "options": ["a", 1]}]}]}])",
                         programs, error));
    const std::vector<std::string>& problems = programs.at(0).problems;
    const auto has = [&](std::string_view text) {
        return std::find(problems.begin(), problems.end(), text) != problems.end();
    };
    CHECK(has("a's title is not a string"));
    CHECK(has("b's title is missing"));
    CHECK(has("c's title is not 1 to 120 characters"));
    CHECK(has("q, row 1: a heading's text is not a string"));
    CHECK(has("q, row 2: a text row's text is not a string"));
    CHECK(has("q, row 3: a value's key is not a string"));
    CHECK(has("q, row 4: a list's item is not a string"));
    CHECK(has("q, row 5: t's label is not a string"));
    CHECK(has("q, row 6: an option of h is not a string"));
    CHECK(problems.size() == 9);
}

TEST_CASE("keys go to the first command that asks, never one of GeometryView's own") {
    CHECK(normalKey("M") == "m");
    CHECK(normalKey("Shift+M") == "shift+m");
    CHECK(normalKey("7") == "7");
    CHECK_FALSE(normalKey("shift+7").has_value()); // a sign, which keyboards differ on
    CHECK_FALSE(normalKey("ctrl+m").has_value());
    CHECK_FALSE(normalKey("mm").has_value());
    CHECK_FALSE(normalKey("").has_value());

    std::vector<Program> programs;
    std::string error;
    REQUIRE(readPrograms(kDeclared, programs, error));
    const std::vector<std::string> taken = {"f", "h", "shift+f"};
    grantKeys(programs, taken);
    CHECK(programs[0].commands[0].key == "n");
    CHECK(programs[0].commands[1].key == "shift+r");
    CHECK(programs[0].commands[2].refused == "GeometryView uses this key");
    CHECK(programs[1].commands[0].refused == "another command has this key");
    CHECK(programs[1].commands[1].refused ==
          "a key is a letter or a digit, or shift+ and a letter");
    CHECK(
        programsReport(programs) ==
        R"({"programs": [{"client": 3, "commands": [{"id": "next", "key": "n"}, {"id": "rerun", "key": "shift+r"}, {"id": "fit", "refused": "GeometryView uses this key"}], "problems": ["checks, row 8: a row's kind dial is not one this viewer knows", "checks, row 9: thin is used twice: the first is kept"]}, {"client": 5, "commands": [{"id": "measure", "refused": "another command has this key"}, {"id": "clear", "refused": "a key is a letter or a digit, or shift+ and a letter"}], "problems": []}]})");

    // The command a key was granted to; none for a key no command has.
    CHECK(programKey(programs, "N") == R"({"client": 3, "command": "next"})");
    CHECK_FALSE(programKey(programs, "q").has_value());
}

TEST_CASE("a program's card folds to its name and title, and keeps its rows while open") {
    // As the core declares a card a program answered: one program, one panel, its title and rows.
    std::vector<Program> card;
    std::string error;
    REQUIRE(readPrograms(R"([{"client": 3, "name": "glint", "panels": [{"id": "card",
        "title": "Floating part", "rows": [{"kind": "text", "text": "Touches nothing."},
                                            {"kind": "value", "key": "Gap", "value": "5 mm"},
                                            {"kind": "button", "id": "fix", "label": "Fix"}]}]}])",
                         card, error));
    const auto textsOf = [](const gallery::Display& display) {
        std::vector<std::string> all;
        for (const GeoGalleryItem& item : display.items()) {
            if (item.kind == GeoItemText) {
                all.push_back(display.textBuffer().substr(item.text, item.text_length));
            }
        }
        return all;
    };
    const auto folds = [](const gallery::Display& display) {
        return std::count_if(display.items().begin(), display.items().end(),
                             [](const GeoGalleryItem& item) {
                                 return item.target_kind == GeoTargetDetail &&
                                        item.target == gallery::kPanelFoldTarget;
                             });
    };
    gallery::Display open, folded, plain;
    const float whole = layoutPrograms(card, kProgramsWidth, open, kCardPrograms, false);
    const float head = layoutPrograms(card, kProgramsWidth, folded, kCardPrograms, true);
    layoutPrograms(card, kProgramsWidth, plain, kCardPrograms);

    CHECK(textsOf(folded) == std::vector<std::string>{"GLINT", "Floating part"});
    CHECK(head < whole);
    CHECK(targetsOf(folded).empty()); // its controls wait for it to open
    CHECK(folds(folded) == 4);        // the head, the pill and its cross

    const std::vector<std::string> all = textsOf(open);
    CHECK(all == textsOf(plain)); // open, all of it, as without a fold control
    CHECK(std::find(all.begin(), all.end(), "Touches nothing.") != all.end());
    CHECK(targetsOf(open).size() == 1); // its button
    CHECK(folds(open) == 3);            // the head, the pill and its bar
    for (const GeoGalleryItem& item : open.items()) {
        CHECK(item.x + item.width <= kProgramsWidth + 0.01f);
        if (item.kind == GeoItemText && item.y < gallery::kPanelFold) {
            CHECK(item.x + item.width <= kProgramsWidth - gallery::kPanelFoldRoom + 0.01f);
        }
    }
}

TEST_CASE("every control is laid out inside the width, as a target its use answers") {
    std::vector<Program> programs;
    std::string error;
    REQUIRE(readPrograms(kDeclared, programs, error));
    grantKeys(programs, {});
    gallery::Display display;
    const float height = layoutPrograms(programs, kProgramsWidth, display);
    CHECK(height > 0.0f);
    for (const GeoGalleryItem& item : display.items()) {
        CHECK(item.x >= -0.01f);
        CHECK(item.x + item.width <= kProgramsWidth + 0.01f);
    }
    // The first program's three commands, its toggle, two options and button; the second's two
    // commands.
    const std::vector<u32> targets = targetsOf(display);
    REQUIRE(targets.size() == 9);

    // The same declarations, the same layout; and the same natively and in WebAssembly, where this
    // test runs too.
    gallery::Display again;
    CHECK(layoutPrograms(programs, kProgramsWidth, again) == height);
    CHECK(hashOf(again) == hashOf(display));
    CHECK(hashOf(display) == 11126965196004421544ull);

    CHECK(usePrograms(programs, targets[0]) == R"({"client": 3, "command": "next"})");
    CHECK(usePrograms(programs, targets[7]) == R"({"client": 5, "command": "measure"})");
    CHECK(usePrograms(programs, targets[3]) ==
          R"({"client": 3, "command": "thin", "panel": "checks", "value": false})");
    CHECK_FALSE(programs[0].panels[0].rows[4].on);
    CHECK(usePrograms(programs, targets[4]) ==
          R"({"client": 3, "command": "level", "panel": "checks", "value": "errors"})");
    CHECK(programs[0].panels[0].rows[5].chosen == 0);
    CHECK(usePrograms(programs, targets[6]) ==
          R"({"client": 3, "command": "export", "panel": "checks"})");
    CHECK_FALSE(usePrograms(programs, 0xFF000000u).has_value());

    // A program that declares nothing takes no room.
    std::vector<Program> none(1);
    gallery::Display empty;
    CHECK(layoutPrograms(none, kProgramsWidth, empty) == 0.0f);
    CHECK(empty.items().empty());
}

TEST_CASE("a long version is cut short, inside the width, and leaves the name room") {
    // Found by fuzz_programs: a version wider than the view stood past its left edge.
    std::vector<Program> programs;
    std::string error;
    REQUIRE(readPrograms(R"([{"client": 1, "name": "glint", "version":
                               "1.0.0-beta.3+build.20261205.abcdef0123456789abcdef0123456789",
                               "commands": [{"id": "next", "title": "Next", "key": "n"}]}])",
                         programs, error));
    gallery::Display display;
    layoutPrograms(programs, kProgramsWidth, display);
    const std::string& text = display.textBuffer();
    bool name = false, version = false;
    for (const GeoGalleryItem& item : display.items()) {
        CHECK(item.x >= -0.01f);
        CHECK(item.x + item.width <= kProgramsWidth + 0.01f);
        if (item.kind != GeoItemText) {
            continue;
        }
        const std::string_view set(text.data() + item.text, item.text_length);
        name = name || set == "GLINT"; // a kind line is set in capitals
        if (set.starts_with("1.0.0-BETA")) {
            version = true;
            CHECK(set.ends_with("…"));
            CHECK(item.width <= 0.5f * kProgramsWidth + 0.01f);
        }
    }
    CHECK(name);
    CHECK(version);
}

TEST_CASE("a program's hook points are said, and Ask first is offered while another comes first") {
    std::vector<Program> programs;
    std::string error;
    REQUIRE(readPrograms(R"([
      {"client": 3, "name": "sim", "hooks": ["hover"]},
      {"client": 5, "name": "linter", "hooks": ["hover", "click", "card"], "after": {"hover": "sim"}},
      {"client": 8, "name": "third", "hooks": ["hover", "click"],
       "after": {"hover": "linter", "click": "linter"}},
      {"client": 6, "name": "slow", "off": ["hover"]},
      {"client": 7, "name": "nothing"}])",
                         programs, error));
    REQUIRE(programs.size() == 5);
    CHECK(programs[1].hooks == std::vector<std::string>{"hover", "click", "card"});
    CHECK(programs[1].after == std::vector<std::string>{"sim", "", ""});
    CHECK(programs[3].off == std::vector<std::string>{"hover"});
    gallery::Display display;
    const float height = layoutPrograms(programs, kProgramsWidth, display);
    CHECK(height > 0.0f);
    std::vector<std::string> texts;
    for (const GeoGalleryItem& item : display.items()) {
        if (item.kind == GeoItemText) {
            texts.push_back(display.textBuffer().substr(item.text, item.text_length));
        }
    }
    // As read: a line wrapped goes on in the next.
    std::string read;
    for (const std::string& text : texts) {
        read += text + "|";
    }
    const auto has = [&](std::string_view text) { return read.find(text) != std::string::npos; };
    CHECK(has("|Answers hover, asked first|"));
    CHECK(has("|Answers click and card first; hover|after sim|"));
    CHECK(has("|Answers hover and click after linter|"));
    CHECK(has("|Ask first|"));
    CHECK(has("|Off for answering late: hover|"));
    CHECK_FALSE(has("NOTHING")); // nothing to show: left out
    // Its one control, Ask first: the launcher is told, as a command of the program's.
    const std::vector<u32> targets = targetsOf(display);
    REQUIRE(targets.size() == 2); // the linter's and the third's
    CHECK(usePrograms(programs, targets[0]) == R"({"client": 5, "command": "#first"})");
}

TEST_CASE("a command's toolbar button shows one of the viewer's icons, eight in all") {
    std::string declared = R"([{"client": 3, "name": "linter", "commands": [
        {"id": "next", "title": "Next finding", "toolbar": "alert"},
        {"id": "odd", "title": "An icon of its own", "toolbar": "rocket"},
        {"id": "back", "title": "The chrome's navigation", "toolbar": "chevron"}]},
      {"client": 4, "name": "many", "commands": [)";
    for (int c = 0; c < 9; ++c) {
        declared += std::string(c > 0 ? ", " : "") + R"({"id": "c)" + std::to_string(c) +
                    R"(", "title": "C", "toolbar": "check"})";
    }
    declared += "]}]";
    std::vector<Program> programs;
    std::string error;
    REQUIRE(readPrograms(declared, programs, error));
    CHECK(programs[0].commands[0].toolbar == "alert");
    CHECK(programs[0].commands[1].toolbar.empty());
    CHECK(programs[0].commands[2].toolbar.empty());
    CHECK(programs[0].problems ==
          std::vector<std::string>{
              "odd's toolbar icon is not one of the viewer's: it has no button",
              "back's toolbar icon is not one of the viewer's: it has no button"});
    // The first eight have buttons: the linter's one, and seven of the other's.
    CHECK(programs[1].commands[6].toolbar == "check");
    CHECK(programs[1].commands[7].toolbar.empty());
    CHECK(programs[1].problems.size() == 2);
    CHECK(programs[1].problems[0] ==
          "c7 has no toolbar button: the toolbar has 8 for every program's");
    const std::string report = programsReport(programs);
    CHECK(report.find(R"({"id": "next", "toolbar": "alert"})") != std::string::npos);
    CHECK(report.find(R"({"id": "c7"})") != std::string::npos);
}
