// geo::fmt writes what std::format writes, for every pattern it knows.
#include "base/fmt.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <string>
#include <vector>

using namespace geo;

TEST_CASE("fmt writes text, integers and numbers as std::format does") {
    const std::string name = "gearbox";
    CHECK(fmt("Item {}: {}.", std::string_view("a"), name) == "Item a: gearbox.");
    CHECK(fmt("{} and {}", 'x', true) == std::format("{} and {}", 'x', true));
    CHECK(fmt("{{}} {{{}}} }}", 3) == std::format("{{}} {{{}}} }}", 3));
    CHECK(fmt("no places") == "no places");
    CHECK(fmt("") == "");

    for (const i64 n : {i64(0), i64(-1), i64(7), i64(-42), std::numeric_limits<i64>::min(),
                        std::numeric_limits<i64>::max()}) {
        CAPTURE(n);
        CHECK(fmt("{}", n) == std::format("{}", n));
        CHECK(fmt("{:02}", n) == std::format("{:02}", n));
        CHECK(fmt("{:04x}", n) == std::format("{:04x}", n));
    }
    for (const u64 n : {u64(0), u64(5), u64(255), u64(4096), std::numeric_limits<u64>::max()}) {
        CAPTURE(n);
        CHECK(fmt("{}", n) == std::format("{}", n));
        CHECK(fmt("{:02x}", n) == std::format("{:02x}", n));
        CHECK(fmt("{:04x}", n) == std::format("{:04x}", n));
        CHECK(fmt("{:02}", n) == std::format("{:02}", n));
    }
    CHECK(fmt("{}", u8(200)) == std::format("{}", u8(200)));
    CHECK(fmt("{}", u32(7)) == "7");
    CHECK(fmt("{}", usize(12)) == "12");
    CHECK(fmt("{}", int(-3)) == "-3");

    const std::vector<double> numbers = {0.0,  -0.0,    0.1,  1.0 / 3.0, 2.5,     1e21,
                                         1e-7, 123.456, 1e15, 1.5e300,   -7.25,   0.05,
                                         0.95, 9.995,   1e6,  999.95,    2.0e-310};
    for (const double x : numbers) {
        CAPTURE(x);
        CHECK(fmt("{}", x) == std::format("{}", x));
        CHECK(fmt("{:.1f}", x) == std::format("{:.1f}", x));
        CHECK(fmt("{:.0f}", x) == std::format("{:.0f}", x));
        CHECK(fmt("{}", float(x)) == std::format("{}", float(x)));
    }
    for (const double x : {std::numeric_limits<double>::infinity(),
                           -std::numeric_limits<double>::infinity(), std::nan("")}) {
        CHECK(fmt("{}", x) == std::format("{}", x));
        CHECK(fmt("{:.1f}", x) == std::format("{:.1f}", x));
    }
    std::string out = "a";
    fmtTo(out, "{}-{}", 1, "b");
    CHECK(out == "a1-b");
}
