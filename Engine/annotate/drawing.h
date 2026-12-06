// What drawing on the model is made of, whoever asks for it: the tones a style colours, the roles
// whose line patterns it draws, how much of an item shows, and the close views beside the main one.
// The kit (Engine/kit) draws with these, as extensions will through api/2 (ADR 0023, decision 1).
#pragma once

#include "base/types.h"

#include <array>
#include <string>

namespace geo::annotate {

/// Emphasis levels, strongest first: where two tone one target, the smaller value wins.
enum class Tone : u8 { Critical, Caution, Accent, Note, Partner, Reference };
inline constexpr u32 kToneCount = 6;
const char* toneName(Tone tone);

using Point = std::array<double, 3>;

/// A tone as the GPU tables keep it: 0 for none, else the tone plus one.
inline u8 toneCode(Tone tone) {
    return u8(u8(tone) + 1);
}

/// The line pattern a drawing would use for a shape (Docs/api/annotations-1.md, "Shapes").
enum class Role : u8 { Feature, Limit, Measure, Result };
inline constexpr u32 kRoleCount = 4;
const char* roleName(Role role);

/// How much an item shows while nothing is focused: everything, today's look; its pin and label;
/// or its pin alone. Tones, marks, meshes and values show only with everything.
enum class Overview : u8 { Everything, Label, Pin };
/// How much an item shows while another is focused: all of it at a third of its ink; its pin
/// alone, faded; or nothing.
enum class Aside : u8 { Faded, Pin, Nothing };
/// An item's disclosure (Docs/api/annotations-1.md, "Disclosure"): its own, else its layer's.
struct Show {
    Overview overview = Overview::Everything;
    Aside aside = Aside::Faded;
    bool operator==(const Show&) const = default;
};

/// (0.10) A close view beside the main one while an item, or one of its places, is focused: the
/// square `size` across centred at `at`, in the model's units, seen as the view looks, larger.
struct DetailView {
    Point at{};
    double size = 0.0;        // above 0
    std::string letter = "A"; // 1 to 3 letters or digits, marking the spot and the view
    bool operator==(const DetailView&) const = default;
};

} // namespace geo::annotate
