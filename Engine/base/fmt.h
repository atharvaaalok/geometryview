// Text from a pattern, as std::format makes it, for code that also runs in the browser: in
// WebAssembly std::format brings in the whole C++ locale for its `L` option, which nothing here
// uses, and that was 84 KB of the page's engine.
//
// The patterns it knows: `{}` for text, characters, booleans, integers and numbers, a number
// written as std::format writes it, the shortest that reads back the same; `{:.Nf}` for N decimals;
// `{:0N}` and `{:0Nx}` for an integer padded with zeros to N digits, in decimal or hex; and `{{`
// and
// `}}` for braces. As with std::format, a pattern with more or fewer `{}`s than arguments does not
// compile.
#pragma once

#include "base/types.h"

#include <concepts>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace geo {

namespace fmt_detail {

/// One argument, whatever its type.
struct Arg {
    enum class Kind : u8 { Text, Char, Bool, Signed, Unsigned, Number, Single };
    Kind kind;
    union {
        std::string_view text;
        char character;
        bool boolean;
        i64 integer;
        u64 natural;
        double number;
        float single; // shortest as a float, as std::format writes one
    };

    Arg(std::string_view value) : kind(Kind::Text), text(value) {}
    Arg(const std::string& value) : kind(Kind::Text), text(value) {}
    Arg(const char* value) : kind(Kind::Text), text(value) {}
    Arg(char value) : kind(Kind::Char), character(value) {}
    Arg(bool value) : kind(Kind::Bool), boolean(value) {}
    template <std::signed_integral T>
        requires(!std::same_as<T, char>)
    Arg(T value) : kind(Kind::Signed), integer(value) {}
    template <std::unsigned_integral T>
        requires(!std::same_as<T, bool>)
    Arg(T value) : kind(Kind::Unsigned), natural(value) {}
    Arg(float value) : kind(Kind::Single), single(value) {}
    Arg(double value) : kind(Kind::Number), number(value) {}
};

void wrongCount(); // not constexpr: reaching it while checking a pattern stops the compile

/// A pattern checked as it is compiled to have `count` places for arguments.
template <usize count>
struct Pattern {
    std::string_view text;

    template <class Text>
        requires std::convertible_to<const Text&, std::string_view>
    consteval Pattern(const Text& pattern) : text(pattern) {
        usize places = 0;
        for (usize i = 0; i < text.size(); ++i) {
            if (text[i] == '{' && i + 1 < text.size() && text[i + 1] == '{') {
                ++i;
            } else if (text[i] == '{') {
                while (i < text.size() && text[i] != '}') {
                    ++i;
                }
                ++places;
            } else if (text[i] == '}' && i + 1 < text.size() && text[i + 1] == '}') {
                ++i;
            }
        }
        if (places != count) {
            wrongCount();
        }
    }
};

void append(std::string& out, std::string_view pattern, std::span<const Arg> args);

} // namespace fmt_detail

/// `pattern` with `args` in its places, as std::format would write it (see above).
template <class... Args>
std::string fmt(fmt_detail::Pattern<sizeof...(Args)> pattern, const Args&... args) {
    std::string out;
    if constexpr (sizeof...(Args) == 0) {
        fmt_detail::append(out, pattern.text, {});
    } else {
        const fmt_detail::Arg list[] = {fmt_detail::Arg(args)...};
        fmt_detail::append(out, pattern.text, list);
    }
    return out;
}

/// The same, added to the end of `out`.
template <class... Args>
void fmtTo(std::string& out, fmt_detail::Pattern<sizeof...(Args)> pattern, const Args&... args) {
    if constexpr (sizeof...(Args) == 0) {
        fmt_detail::append(out, pattern.text, {});
    } else {
        const fmt_detail::Arg list[] = {fmt_detail::Arg(args)...};
        fmt_detail::append(out, pattern.text, list);
    }
}

} // namespace geo
