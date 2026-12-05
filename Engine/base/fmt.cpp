#include "base/fmt.h"

#include "base/assert.h"

#include <algorithm>
#include <charconv>

namespace geo::fmt_detail {
namespace {

// What a place's `:...` asks for: zero padding and width, decimals, and a type letter.
struct Spec {
    bool zero = false;
    u32 width = 0;
    int precision = -1;
    char type = 0;
};

Spec parse(std::string_view spec) {
    Spec out;
    usize i = 0;
    if (i < spec.size() && spec[i] == ':') {
        ++i;
    }
    if (i < spec.size() && spec[i] == '0') {
        out.zero = true;
        ++i;
    }
    while (i < spec.size() && spec[i] >= '0' && spec[i] <= '9') {
        out.width = out.width * 10 + u32(spec[i++] - '0');
    }
    if (i < spec.size() && spec[i] == '.') {
        out.precision = 0;
        for (++i; i < spec.size() && spec[i] >= '0' && spec[i] <= '9'; ++i) {
            out.precision = out.precision * 10 + (spec[i] - '0');
        }
    }
    if (i < spec.size()) {
        out.type = spec[i];
    }
    return out;
}

// Adds `digits` padded to the spec's width: with zeros after any sign, or spaces before.
void padded(std::string& out, std::string_view digits, const Spec& spec) {
    const usize width = spec.width;
    if (digits.size() >= width) {
        out += digits;
    } else if (spec.zero) {
        const usize sign = !digits.empty() && (digits[0] == '-' || digits[0] == '+') ? 1 : 0;
        out += digits.substr(0, sign);
        out.append(width - digits.size(), '0');
        out += digits.substr(sign);
    } else {
        out.append(width - digits.size(), ' ');
        out += digits;
    }
}

void appendArg(std::string& out, const Arg& arg, std::string_view specText) {
    const Spec spec = parse(specText);
    char buffer[400]; // the longest a fixed double can be, at any sensible precision
    std::to_chars_result written{};
    switch (arg.kind) {
    case Arg::Kind::Text:
        out += arg.text;
        return;
    case Arg::Kind::Char:
        out += arg.character;
        return;
    case Arg::Kind::Bool:
        out += arg.boolean ? "true" : "false";
        return;
    case Arg::Kind::Signed:
        written =
            std::to_chars(buffer, buffer + sizeof buffer, arg.integer, spec.type == 'x' ? 16 : 10);
        break;
    case Arg::Kind::Unsigned:
        written =
            std::to_chars(buffer, buffer + sizeof buffer, arg.natural, spec.type == 'x' ? 16 : 10);
        break;
    case Arg::Kind::Number:
    case Arg::Kind::Single: {
        const bool single = arg.kind == Arg::Kind::Single;
        if (spec.precision >= 0 || spec.type == 'f') {
            const int decimals = spec.precision >= 0 ? std::min(spec.precision, 60) : 6;
            written = single ? std::to_chars(buffer, buffer + sizeof buffer, arg.single,
                                             std::chars_format::fixed, decimals)
                             : std::to_chars(buffer, buffer + sizeof buffer, arg.number,
                                             std::chars_format::fixed, decimals);
        } else {
            written = single ? std::to_chars(buffer, buffer + sizeof buffer, arg.single)
                             : std::to_chars(buffer, buffer + sizeof buffer, arg.number);
        }
        break;
    }
    }
    if (written.ec != std::errc{}) {
        return;
    }
    padded(out, std::string_view(buffer, usize(written.ptr - buffer)), spec);
}

} // namespace

void wrongCount() {}

void append(std::string& out, std::string_view pattern, std::span<const Arg> args) {
    usize next = 0;
    usize at = 0;
    while (at < pattern.size()) {
        const usize brace = pattern.find_first_of("{}", at);
        if (brace == std::string_view::npos) {
            out += pattern.substr(at);
            break;
        }
        out += pattern.substr(at, brace - at);
        const bool doubled = brace + 1 < pattern.size() && pattern[brace + 1] == pattern[brace];
        if (pattern[brace] == '}' || doubled) {
            out += pattern[brace]; // `}}` or `{{`, or a stray `}`
            at = brace + (doubled ? 2 : 1);
            continue;
        }
        const usize close = pattern.find('}', brace);
        GEO_ASSERT(close != std::string_view::npos && next < args.size());
        appendArg(out, args[next++], pattern.substr(brace + 1, close - brace - 1));
        at = close + 1;
    }
}

} // namespace geo::fmt_detail
