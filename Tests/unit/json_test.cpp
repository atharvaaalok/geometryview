#include "base/json.h"

#include <bit>
#include <cstdint>
#include <cstdlib>
#include <doctest/doctest.h>
#include <string>

using geo::u32;
using geo::usize;
using geo::json::Reader;
using geo::json::Value;

TEST_CASE("json reads what it writes") {
    Value facts = Value::object();
    facts.set("name", "Drive \"A\"\n");
    facts.set("parts", 3);
    facts.set("estimated", false);
    Value size = Value::array();
    size.push(40.5);
    size.push(-2);
    size.push(1e-7);
    facts.set("size", std::move(size));
    facts.set("nothing", Value());

    const std::string text = facts.write();
    CHECK(text == R"({"name":"Drive \"A\"\n","parts":3,"estimated":false,"size":[40.5,-2,1e-07],)"
                  R"("nothing":null})");

    Value back;
    std::string error;
    REQUIRE(geo::json::parse(text, back, error));
    CHECK(back["name"].asString() == "Drive \"A\"\n");
    CHECK(back["parts"].asNumber() == 3);
    CHECK_FALSE(back["estimated"].asBool(true));
    CHECK(back["size"].size() == 3);
    CHECK(back["size"][0].asNumber() == 40.5);
    CHECK(back["size"][2].asNumber() == doctest::Approx(1e-7));
    CHECK(back["nothing"].isNull());
    CHECK(back["missing"].isNull());
    CHECK(back["size"][7].isNull());
    CHECK(back.write() == text);
}

TEST_CASE("json setting a member again replaces it, in place") {
    Value object = Value::object();
    object.set("a", 1);
    object.set("b", 2);
    object.set("a", "one");
    CHECK(object.write() == R"({"a":"one","b":2})");
    // A copy is its own.
    Value copy = object;
    copy.set("b", 3);
    CHECK(object["b"].asNumber() == 2);
}

TEST_CASE("json reads escapes, surrogate pairs and whitespace") {
    Value value;
    std::string error;
    REQUIRE(geo::json::parse(" [ \"\\u00e9\\ud83d\\ude00\\/\" , true , -0.5e1 ] ", value, error));
    CHECK(value[0].asString() == "\xC3\xA9\xF0\x9F\x98\x80/");
    CHECK(value[1].asBool());
    CHECK(value[2].asNumber() == -5.0);
}

TEST_CASE("json refuses what is not one value") {
    Value value;
    std::string error;
    for (const char* text : {"", "{", "[1,]", "{\"a\" 1}", "tru", "01x", "\"\\q\"", "1 2",
                             "\"unterminated", "{\"a\":1,}", "-", "1.", "\"a\nb\""}) {
        CAPTURE(text);
        CHECK_FALSE(geo::json::parse(text, value, error));
        CHECK_FALSE(error.empty());
    }
    // Deep nesting is refused, not recursed into.
    const std::string deep(200, '[');
    CHECK_FALSE(geo::json::parse(deep, value, error));
    CHECK(error.find("deeply") != std::string::npos);
}

TEST_CASE("numbers read as strtod reads them, the common ones without it") {
    // Each as strtod rounds it: the fast path's, and those past it.
    const char* numbers[] = {"0",
                             "-0",
                             "1",
                             "-1",
                             "0.1",
                             "0.3",
                             "-75.5",
                             "120",
                             "1e22",
                             "1e23",
                             "123456789012345678",
                             "12345678901234567890",
                             "9007199254740993",
                             "0.000001",
                             "1.7976931348623157e308",
                             "2.2250738585072014e-308",
                             "4.9e-324",
                             "1e-400",
                             "1e400",
                             "3.14159265358979323846264338",
                             "0.1234",
                             "-2.5e-5",
                             "6.02214076e23",
                             "1.0000000000000002",
                             "100000000000000000000000",
                             "0.00000000000000000000001",
                             "9007199254740992",
                             "9007199254740991.5",
                             "1E+2",
                             "123.456e-7"};
    for (const char* text : numbers) {
        CAPTURE(text);
        Reader r(text);
        double value = 0.0;
        REQUIRE(r.number(value));
        const double expected = std::strtod(text, nullptr);
        CHECK(std::bit_cast<std::uint64_t>(value) == std::bit_cast<std::uint64_t>(expected));
    } // And 300,000 more, of every length, point and power near the fast path's edges.
    std::uint64_t seed = 0x9E3779B97F4A7C15u;
    const auto next = [&seed](std::uint64_t below) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return seed % below;
    };
    usize wrong = 0;
    for (u32 k = 0; k < 300000; ++k) {
        std::string text = next(2) ? "-" : "";
        const std::uint64_t length = 1 + next(22);
        const std::uint64_t point = next(length + 1);
        for (std::uint64_t d = 0; d < length; ++d) {
            if (d == point && d > 0) {
                text += '.';
            }
            text += char('0' + (d == 0 && length > 1 && point != 1 ? 1 + next(9) : next(10)));
        }
        if (next(3) == 0) {
            text += "e" + std::to_string(int(next(61)) - 30);
        }
        Reader r(text);
        double value = 0.0;
        const double expected = std::strtod(text.c_str(), nullptr);
        if (!r.number(value) ||
            std::bit_cast<std::uint64_t>(value) != std::bit_cast<std::uint64_t>(expected)) {
            if (++wrong < 5) {
                MESSAGE(text);
            }
        }
    }
    CHECK(wrong == 0);
}
