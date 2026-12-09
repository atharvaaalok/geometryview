// A panel's content, laid out as the gallery's display list: lines of text in the interface's own
// type and colours, wrapped by IBM Plex Mono's single advance, so the Mac and the browser set the
// same words on the same lines. The front ends draw the card around it.
#pragma once

#include "base/types.h"
#include "gallery/display.h"
#include "gallery/text.h"

#include <string>
#include <string_view>
#include <vector>

namespace geo::gallery {

/// The interface's colours, the same in every drawing style (App/Sources/Design/Palette.swift,
/// Web/viewer/viewer.css).
namespace chrome {
inline constexpr u32 kInk = hex(0x231E16);
inline constexpr u32 kInkSoft = hex(0x3A342A);
inline constexpr u32 kMuted = hex(0x6F685C);
inline constexpr u32 kFaint = hex(0x9A9284);
inline constexpr u32 kRule = hex(0xDDD6C8);
inline constexpr u32 kPaper = hex(0xF2EFE7);
} // namespace chrome

/// The interface's type, as its cards set it.
inline constexpr TextStyle kPanelKind{10.5f, 500, 0.04f, true}; // a card's kind, in capitals
inline constexpr TextStyle kPanelTitle{13.5f, 600, 0.0f, false};
inline constexpr TextStyle kPanelText{11.5f, 400, 0.0f, false};
inline constexpr TextStyle kPanelSmall{10.5f, 400, 0.0f, false};

/// Space between a card's blocks, and between a block's lines of different kinds.
inline constexpr float kPanelGap = 12.0f;
inline constexpr float kPanelLineGap = 3.0f;
/// A rule's width, as the cards draw theirs.
inline constexpr float kPanelRule = 1.5f;
/// A tone's dot, and the room it takes before its line's text.
inline constexpr float kPanelDot = 10.0f;
inline constexpr float kPanelDotRoom = 17.0f;
/// A card's fold control (Panel::fold): its round pill, and the room it takes at the right of the
/// card's first line, with the gap before it.
inline constexpr float kPanelFold = 20.0f;
inline constexpr float kPanelFoldRoom = kPanelFold + 8.0f;
/// The fold control's target, of kind GeoTargetDetail; the detail card's Copy is 0.
inline constexpr u32 kPanelFoldTarget = 1;

/// Text broken into lines no wider than `width`: at its own line breaks, then between words, and
/// within a word longer than a line. Spaces are kept but where a line breaks; tabs are spaces, and
/// other control characters are left out.
std::vector<std::string> wrapText(std::string_view utf8, const TextStyle& style, float width);

/// Lays a panel out from the top down, `width` points wide, onto a display list.
class Panel {
public:
    Panel(Display& out, float width) : out_(out), width_(width) {}

    /// The next line starts a block: the gap between blocks comes before it.
    void block();
    /// A block's next line, after a little space.
    void space(float points = kPanelLineGap) { y_ += points; }
    /// A rule across the panel, a block of its own.
    void rule();

    /// The card's kind on the left, after `indent`, in capitals, and `aside` on the right, in the
    /// same type, short of `end`: room kept at the line's right end, as for the fold control.
    void kind(std::string_view text, std::string_view aside = {}, float indent = 0.0f,
              float end = 0.0f);
    /// Text wrapped to the width, after `indent`, `lines` lines at most, the last cut short with an
    /// ellipsis. Returns the lines it took.
    usize text(std::string_view text, const TextStyle& style, u32 colour, usize lines = 0,
               float indent = 0.0f);
    /// A dot of `fill` before the line that follows, at `indent`, centred on its first line.
    void dot(u32 fill, const TextStyle& line, float indent = 0.0f);
    /// A row of a key, muted, on the left, in half the width at most, and its value on the right,
    /// in the rest, each cut short with an ellipsis where it doesn't fit.
    void value(std::string_view key, std::string_view value);
    /// A card's fold control, at the right end of the line that starts at `line`: a round pill
    /// with a bar while the card is open, to fold it, and a cross while it is folded, to open it.
    /// The card's head, from its top to `head`, takes the click as well. All of it a target of
    /// kind GeoTargetDetail, kPanelFoldTarget. Leave the pill room above the line
    /// (foldSpace) and at its end (kPanelFoldRoom).
    void fold(bool folded, float line, float head);
    /// The space to leave above a card's first line for its fold control, which stands taller.
    static float foldSpace();

    float width() const { return width_; }
    /// How far down the panel's content reaches.
    float height() const { return y_; }

private:
    Display& out_;
    float width_;
    float y_ = 0.0f;
    bool started_ = false;
};

} // namespace geo::gallery
