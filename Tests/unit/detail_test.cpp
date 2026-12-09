// The detail card's content (kit/detail.h) and the panel it is laid out with
// (gallery/panel.h): text wrapped by the single advance, cut where it must be, every line inside
// the card, and the same bytes natively and in WebAssembly.
#include "gallery/panel.h"
#include "kit/detail.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

using namespace geo;
using namespace geo::gallery;

namespace {

std::string textOf(const Display& out, const GeoGalleryItem& item) {
    return out.textBuffer().substr(item.text, item.text_length);
}

std::vector<std::string> texts(const Display& out) {
    std::vector<std::string> all;
    for (const GeoGalleryItem& item : out.items()) {
        if (item.kind == GeoItemText) {
            all.push_back(textOf(out, item));
        }
    }
    return all;
}

kit::Detail sample() {
    return {
        .tone = annotate::Tone::Caution,
        .layer = "Review",
        .index = 2,
        .count = 13,
        .title = "End cover: draft missing on the inner wall",
        .body = "The cover's inner wall has no draft, so it won't release from the mould.\n\n"
                "Add 1\xC2\xB0 at least.",
        .facts = {},
        .placement = 0,
        .placements = 0,
        .given = false,
        .placeTitle = {},
        .names = {{annotate::Tone::Caution, "cover \xC3\x97 2 \xC2\xB7 face #41", false},
                  {annotate::Tone::Note, "#21 \xE2\x80\xBA #45: not found", true}},
        .moreNames = 0,
    };
}

} // namespace

TEST_CASE("text wraps between words, keeps its line breaks, and breaks a word longer than a line") {
    // 10 characters a line: 11.5-point text is 6.9 points a character.
    const float width = 69.0f;
    CHECK(wrapText("short", kPanelText, width) == std::vector<std::string>{"short"});
    CHECK(wrapText("one two three four", kPanelText, width) ==
          std::vector<std::string>{"one two", "three four"});
    CHECK(wrapText("abcdefghijklmnopqrstuvwxy", kPanelText, width) ==
          std::vector<std::string>{"abcdefghij", "klmnopqrst", "uvwxy"});
    CHECK(wrapText("a\n\nb\n\n", kPanelText, width) == std::vector<std::string>{"a", "", "b"});
    CHECK(wrapText("a\tb\r\nc\x01", kPanelText, width) == std::vector<std::string>{"a b", "c"});
    // Spaces are kept where the line doesn't break: a body's columns stay aligned.
    CHECK(wrapText("x  = 1", kPanelText, width) == std::vector<std::string>{"x  = 1"});
    // A character is a code point, however many bytes it takes.
    CHECK(wrapText("\xE2\x8C\x80"
                   "8 h6 \xC2\xB1"
                   "0.1 mm",
                   kPanelText, width) == std::vector<std::string>{"\xE2\x8C\x80"
                                                                  "8 h6 \xC2\xB1"
                                                                  "0.1",
                                                                  "mm"});
    for (const std::string& line :
         wrapText("The cover's inner wall has no draft at all, so it won't come out", kPanelText,
                  width)) {
        CHECK(textWidth(line, kPanelText) <= width + 0.01f);
    }
}

TEST_CASE("an item's facts are rows of a key and its value, with Copy, and copy tab-separated") {
    const std::vector<kit::Fact> facts = {
        {"Max stress", "212 MPa"},
        {"Safety factor", "1.25"},
        {"A key long enough to be cut short in half the card", "a value long enough to be cut too"},
        {"Tab\there", "line\nbreak"}};
    kit::Detail detail = sample();
    detail.facts = facts;
    Display out;
    const float with =
        kit::layoutDetail(detail, render::StyleName::Illustration, kit::kDetailWidth, out);
    Display plain;
    const float without =
        kit::layoutDetail(sample(), render::StyleName::Illustration, kit::kDetailWidth, plain);
    CHECK(with > without);
    const std::vector<std::string> all = texts(out);
    const auto at = [&](std::string_view text) {
        return std::find(all.begin(), all.end(), text) - all.begin();
    };
    // After the body, before what it tones; each key, then its value.
    CHECK(at("Add 1\xC2\xB0 at least.") < at("FACTS"));
    CHECK(at("FACTS") < at("Copy"));
    CHECK(at("Copy") < at("Max stress"));
    CHECK(at("Max stress") + 1 == at("212 MPa"));
    CHECK(at("Safety factor") + 1 == at("1.25"));
    CHECK(at("1.25") < at("TONES"));
    const auto item = [&](std::string_view text) -> const GeoGalleryItem& {
        return *std::find_if(out.items().begin(), out.items().end(), [&](const GeoGalleryItem& i) {
            return i.kind == GeoItemText && textOf(out, i) == text;
        });
    };
    // A key on the left, muted; its value on the right, in ink, on the same line.
    CHECK(item("Max stress").x == 0.0f);
    CHECK(item("Max stress").fill == chrome::kMuted);
    CHECK(item("212 MPa").fill == chrome::kInk);
    CHECK(item("212 MPa").baseline == item("Max stress").baseline);
    CHECK(item("212 MPa").x + item("212 MPa").width == doctest::Approx(kit::kDetailWidth));
    // Long ones are cut short, inside the card.
    const auto cut = std::find_if(all.begin(), all.end(), [](const std::string& text) {
        return text.starts_with("A key long") && text.ends_with("\xE2\x80\xA6");
    });
    CHECK(cut != all.end());
    // Copy is a pill of kind GeoTargetDetail, 0, its text in it; the other control is the fold's.
    usize targets = 0;
    for (const GeoGalleryItem& i : out.items()) {
        if (i.target_kind != GeoTargetNone) {
            CHECK(i.target_kind == GeoTargetDetail);
            CHECK(i.x + i.width <= kit::kDetailWidth + 0.01f);
            targets += i.target == 0 ? 1 : 0;
            CHECK((i.target == 0 || i.target == kPanelFoldTarget));
        }
    }
    CHECK(targets == 2);
    CHECK(item("Copy").target_kind == GeoTargetDetail);
    CHECK(item("Copy").target == 0);
    // Without facts, no Copy: the fold control alone.
    CHECK(std::none_of(plain.items().begin(), plain.items().end(), [](const GeoGalleryItem& i) {
        return i.target_kind != GeoTargetNone &&
               !(i.target_kind == GeoTargetDetail && i.target == kPanelFoldTarget);
    }));

    CHECK(kit::factsText(facts) ==
          "Max stress\t212 MPa\nSafety factor\t1.25\n"
          "A key long enough to be cut short in half the card\ta value long enough to be cut too\n"
          "Tab here\tline break\n");
    CHECK(kit::factsText({}).empty());
}

TEST_CASE("a detail card sets its tone, place, title, body and what it tones, inside its width") {
    Display out;
    const float height =
        kit::layoutDetail(sample(), render::StyleName::Illustration, kit::kDetailWidth, out);
    const std::vector<std::string> all = texts(out);
    REQUIRE(all.size() >= 7);
    CHECK(all[0] == "2 OF 13");
    CHECK(all[1] == "CAUTION \xC2\xB7 REVIEW");
    // 31 characters a line at 13.5 points.
    CHECK(all[2] == "End cover: draft missing on the");
    CHECK(all[3] == "inner wall");
    CHECK(std::find(all.begin(), all.end(), "") == all.end());
    CHECK(std::find(all.begin(), all.end(), "Add 1\xC2\xB0 at least.") != all.end());
    CHECK(std::find(all.begin(), all.end(), "TONES") != all.end());
    CHECK(all.back() == "#21 \xE2\x80\xBA #45: not found");

    float bottom = 0.0f;
    usize dots = 0, rules = 0, fold = 0;
    for (const GeoGalleryItem& item : out.items()) {
        CHECK(item.x >= 0.0f);
        CHECK(item.x + item.width <= kit::kDetailWidth + 0.01f);
        if (item.target_kind == GeoTargetDetail && item.target == kPanelFoldTarget) {
            ++fold; // the head, the pill and its bar
            continue;
        }
        if (item.kind == GeoItemText) {
            CHECK(item.x + textWidth(textOf(out, item),
                                     {item.font_size, 400, item.tracking / item.font_size}) <=
                  kit::kDetailWidth + 0.01f);
        }
        if (item.kind == GeoItemRect && item.radius > 0.0f) {
            ++dots; // the item's tone, then each name's
            CHECK(item.stroke == chrome::kInk);
        }
        rules += item.kind == GeoItemRect && item.radius == 0.0f ? 1 : 0;
        bottom = std::max(bottom, item.y + item.height);
    }
    CHECK(dots == 3);
    CHECK(rules == 2);
    CHECK(fold == 3);
    CHECK(height == doctest::Approx(bottom));
    // The aside stands at the right edge, short of the fold control; the kind after the tone's dot.
    CHECK(out.items()[1].align == 2);
    CHECK(out.items()[1].x + out.items()[1].width ==
          doctest::Approx(kit::kDetailWidth - kPanelFoldRoom));
    CHECK(out.items()[2].x == doctest::Approx(kPanelDotRoom));
    // A problem is set in the muted ink, a name in ink.
    const auto colourOf = [&](std::string_view text) {
        for (const GeoGalleryItem& item : out.items()) {
            if (item.kind == GeoItemText && textOf(out, item) == text) {
                return item.fill;
            }
        }
        return 0u;
    };
    CHECK(colourOf("#21 \xE2\x80\xBA #45: not found") == chrome::kMuted);
    CHECK(colourOf("cover \xC3\x97 2 \xC2\xB7 face #41") == chrome::kInk);
}

TEST_CASE("a detail card folds to its head, and its fold control and head open it again") {
    const std::vector<kit::Fact> facts = {{"Gap", "5.00 mm"}};
    kit::Detail d = sample();
    d.facts = facts;
    d.placement = 1;
    d.placements = 2;
    Display open;
    const float whole = kit::layoutDetail(d, render::StyleName::Illustration, kit::kDetailWidth,
                                          open);
    d.folded = true;
    Display folded;
    const float head = kit::layoutDetail(d, render::StyleName::Illustration, kit::kDetailWidth,
                                         folded);

    // Its head alone: place, tone and layer, title and placement; nothing below, and no Copy.
    const std::vector<std::string> shown = texts(folded);
    CHECK(shown == std::vector<std::string>{"2 OF 13", "CAUTION \xC2\xB7 REVIEW",
                                            "End cover: draft missing on the", "inner wall",
                                            "Placement 1 of 2"});
    CHECK(head < 0.5f * whole);
    const std::vector<std::string> all = texts(open);
    REQUIRE(all.size() > shown.size());
    CHECK(std::equal(shown.begin(), shown.end(), all.begin())); // as the open card begins

    // Open, the head and the pill fold it, the pill with a bar; folded, they open it, with a
    // cross. The head reaches from the top through the placement; the pill stands at the first
    // line's end, inside the card.
    const auto controls = [](const Display& out) {
        std::vector<GeoGalleryItem> found;
        for (const GeoGalleryItem& item : out.items()) {
            if (item.target_kind == GeoTargetDetail && item.target == kPanelFoldTarget) {
                found.push_back(item);
            }
        }
        return found;
    };
    const std::vector<GeoGalleryItem> opened = controls(open), shut = controls(folded);
    REQUIRE(opened.size() == 3);
    REQUIRE(shut.size() == 4);
    for (const std::vector<GeoGalleryItem>* set : {&opened, &shut}) {
        const GeoGalleryItem& area = (*set)[0];
        CHECK(area.kind == GeoItemRect);
        CHECK(area.fill == 0);
        CHECK(area.x == 0.0f);
        CHECK(area.y == 0.0f);
        CHECK(area.width == doctest::Approx(kit::kDetailWidth));
        const GeoGalleryItem& pill = (*set)[1];
        CHECK(pill.width == doctest::Approx(kPanelFold));
        CHECK(pill.x + pill.width == doctest::Approx(kit::kDetailWidth));
        CHECK(pill.y >= -0.01f);
        CHECK(pill.y + pill.height <= area.height + 0.01f);
    }
    CHECK(shut[0].height == doctest::Approx(head));
    CHECK(opened[0].height == doctest::Approx(head));
    CHECK(opened[2].width > opened[2].height); // a bar
    CHECK(shut[3].height > shut[3].width);     // and across it, a cross
    // Copy is the facts' alone, and folded, there are none to copy.
    const auto copies = [](const Display& out) {
        return std::count_if(out.items().begin(), out.items().end(), [](const GeoGalleryItem& i) {
            return i.target_kind == GeoTargetDetail && i.target == 0;
        });
    };
    CHECK(copies(open) > 0);
    CHECK(copies(folded) == 0);
}

TEST_CASE("a detail card cuts a long title at three lines, and counts names past eight") {
    kit::Detail d = sample();
    const std::string title(400, 'w');
    d.title = title;
    d.body = {};
    d.names.clear();
    d.placement = 2;
    d.placements = 4;
    Display out;
    kit::layoutDetail(d, render::StyleName::Blueprint, kit::kDetailWidth, out);
    std::vector<std::string> all = texts(out);
    REQUIRE(all.size() == 6);
    CHECK(all[2] == std::string(31, 'w'));
    CHECK(all[4] == std::string(30, 'w') + "\xE2\x80\xA6");
    CHECK(all[5] == "Placement 2 of 4");
    // No body and nothing toned: no rules, the fold control's clear head aside.
    CHECK(std::none_of(out.items().begin(), out.items().end(), [](const GeoGalleryItem& item) {
        return item.kind == GeoItemRect && item.radius == 0.0f && item.target_kind == GeoTargetNone;
    }));

    // Places the item gives are places, with their titles, cut at two lines.
    d.title = "Pairs";
    d.given = true;
    for (const auto& [placeTitle, said] : std::vector<std::pair<std::string, std::string>>{
             {"", "Place 2 of 4"}, {"Left pair", "Place 2 of 4 \xC2\xB7 Left pair"}}) {
        d.placeTitle = placeTitle;
        Display placed;
        kit::layoutDetail(d, render::StyleName::Blueprint, kit::kDetailWidth, placed);
        CHECK(texts(placed).back() == said);
    }
    const std::string longTitle(200, 'p');
    d.placeTitle = longTitle;
    Display wrapped;
    kit::layoutDetail(d, render::StyleName::Blueprint, kit::kDetailWidth, wrapped);
    all = texts(wrapped);
    REQUIRE(all.size() >= 2);
    CHECK(all[all.size() - 2].starts_with("Place 2 of 4 \xC2\xB7"));
    CHECK(all.back().starts_with("ppp"));
    CHECK(all.back().ends_with("\xE2\x80\xA6"));
}

TEST_CASE("a detail card comes out the same, byte for byte, natively and in WebAssembly") {
    kit::Detail d = sample();
    d.moreNames = 3;
    d.placement = 1;
    d.placements = 2;
    Display out;
    const float height = kit::layoutDetail(d, render::StyleName::Technical, kit::kDetailWidth, out);
    Display again;
    kit::layoutDetail(d, render::StyleName::Technical, kit::kDetailWidth, again);
    REQUIRE(out.items().size() == again.items().size());
    CHECK(std::equal(reinterpret_cast<const u8*>(out.items().data()),
                     reinterpret_cast<const u8*>(out.items().data() + out.items().size()),
                     reinterpret_cast<const u8*>(again.items().data())));
    u64 hash = 0xCBF29CE484222325ull;
    const auto mix = [&](const u8* bytes, usize n) {
        for (usize i = 0; i < n; ++i) {
            hash = (hash ^ bytes[i]) * 0x100000001B3ull;
        }
    };
    mix(reinterpret_cast<const u8*>(out.items().data()),
        out.items().size() * sizeof(GeoGalleryItem));
    mix(reinterpret_cast<const u8*>(out.textBuffer().data()), out.textBuffer().size());
    CAPTURE(height);
    CHECK(hash == 0x2B9FDC4CC773D985ull);
}
