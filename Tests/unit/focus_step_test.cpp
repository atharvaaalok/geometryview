// Stepping the focus through annotation items, `]` and `[`, run through the cases the web viewer
// and the Mac app share (Tests/data/focus-step.json).
#include "kit/focus.h"

#include "base/json.h"

#include <doctest/doctest.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace geo;

TEST_CASE("the focus steps as the web viewer and the Mac app step it") {
    std::ifstream file(GEO_TEST_DATA_DIR "/focus-step.json");
    std::stringstream text;
    text << file.rdbuf();
    json::Value shared;
    std::string error;
    REQUIRE_MESSAGE(json::parse(text.str(), shared, error), error);
    REQUIRE(shared["cases"].size() > 0);
    for (const json::Value& test : shared["cases"].items()) {
        CAPTURE(test["name"].asString());
        const json::Value& layers = test["layers"];
        const json::Value& within = test["within"];
        const json::Value& focus = test["focus"];
        std::vector<kit::Stepped> stepped;
        std::optional<std::pair<usize, usize>> at;
        for (usize l = 0; l < layers.size(); ++l) {
            const json::Value& layer = layers[l];
            bool named = within.isNull();
            if (!named) {
                for (const json::Value& id : within.items()) {
                    named = named || id.asString() == layer["id"].asString();
                }
            }
            stepped.push_back(
                {.steps = layer["shown"].asBool() && layer["resolved"].asBool() && named,
                 .items = layer["items"].size()});
            for (usize i = 0; i < layer["items"].size(); ++i) {
                if (!focus.isNull() && focus["layer"].asString() == layer["id"].asString() &&
                    focus["item"].asString() == layer["items"][i].asString()) {
                    at = std::pair{l, i};
                }
            }
        }
        const std::optional<std::pair<usize, usize>> next =
            kit::stepFocus(stepped, at, i32(test["step"].asNumber()));
        const json::Value& is = test["is"];
        if (is.isNull()) {
            CHECK_FALSE(next.has_value());
            continue;
        }
        REQUIRE(next.has_value());
        CHECK(layers[next->first]["id"].asString() == is["layer"].asString());
        CHECK(layers[next->first]["items"][next->second].asString() == is["item"].asString());
    }
}
