#include "gallery/panel.h"

#include <algorithm>
#include <cmath>

namespace geo::gallery {

namespace {

// The text's characters, each as its UTF-8 bytes, a paragraph each: tabs as spaces, other control
// characters left out, and blank lines at the end dropped.
std::vector<std::vector<std::string_view>> paragraphs(std::string_view utf8) {
    std::vector<std::vector<std::string_view>> out(1);
    for (usize i = 0; i < utf8.size();) {
        usize n = 1;
        const u8 lead = u8(utf8[i]);
        if (lead >= 0xF0) {
            n = 4;
        } else if (lead >= 0xE0) {
            n = 3;
        } else if (lead >= 0xC0) {
            n = 2;
        }
        n = std::min(n, utf8.size() - i);
        const std::string_view c = utf8.substr(i, n);
        i += n;
        if (c == "\n") {
            out.emplace_back();
        } else if (c == "\t") {
            out.back().push_back(" ");
        } else if (n == 1 && (lead < 0x20 || lead == 0x7F)) {
            continue; // \r among them
        } else if ((lead & 0xC0) == 0x80) {
            continue; // a stray continuation byte
        } else {
            out.back().push_back(c);
        }
    }
    while (out.size() > 1 && out.back().empty()) {
        out.pop_back();
    }
    return out;
}

std::string joined(const std::vector<std::string_view>& chars, usize from, usize to) {
    std::string s;
    for (usize i = from; i < to; ++i) {
        s += chars[i];
    }
    return s;
}

} // namespace

std::vector<std::string> wrapText(std::string_view utf8, const TextStyle& style, float width) {
    const float per = (kAdvance + style.tracking) * style.size;
    const usize most = usize(std::max(1.0f, std::floor((width + 0.01f) / per)));
    std::vector<std::string> lines;
    for (const std::vector<std::string_view>& chars : paragraphs(utf8)) {
        usize start = 0;
        while (chars.size() - start > most) {
            // The last space that leaves the line no longer than it may be: it breaks there, and
            // goes. A word longer than a line is broken where the line ends.
            usize at = start + most;
            while (at > start && chars[at] != " ") {
                --at;
            }
            if (at > start) {
                lines.push_back(joined(chars, start, at));
                start = at + 1;
            } else {
                lines.push_back(joined(chars, start, start + most));
                start += most;
            }
        }
        lines.push_back(joined(chars, start, chars.size()));
    }
    return lines;
}

void Panel::block() {
    if (started_) {
        y_ += kPanelGap;
    }
    started_ = true;
}

void Panel::rule() {
    block();
    out_.rect(0.0f, y_, width_, kPanelRule, chrome::kInk);
    y_ += kPanelRule;
}

void Panel::kind(std::string_view text, std::string_view aside, float indent, float end) {
    const float baseline = y_ + ascentOf(kPanelKind);
    const float right = std::max(indent, width_ - end);
    float room = right - indent;
    if (!aside.empty()) {
        // At most half the line, cut short with an ellipsis past it: an aside, such as a program's
        // version, never runs past the left edge, and leaves the text room.
        const float used = std::min(textWidth(aside, kPanelKind), 0.5f * room);
        out_.text(aside, kPanelKind, chrome::kMuted, right - used, baseline, used, 2);
        room = std::max(0.0f, room - used - 2.0f * kAdvance * kPanelKind.size);
    }
    out_.text(text, kPanelKind, chrome::kMuted, indent, baseline, room);
    y_ += lineHeightOf(kPanelKind);
}

float Panel::foldSpace() {
    return std::max(0.0f, 0.5f * (kPanelFold - lineHeightOf(kPanelKind)));
}

void Panel::fold(bool folded, float line, float head) {
    constexpr float kBar = 8.0f, kThick = 1.5f;
    const float middle = line + 0.5f * lineHeightOf(kPanelKind);
    out_.target(GeoTargetDetail, kPanelFoldTarget);
    out_.rect(0.0f, 0.0f, width_, head, 0, 0, 0.0f); // the head, clear: it takes the click
    const float left = width_ - kPanelFold;
    out_.rect(left, middle - 0.5f * kPanelFold, kPanelFold, kPanelFold, chrome::kPaper,
              chrome::kInk, kPanelRule, 0.5f * kPanelFold);
    const float centre = left + 0.5f * kPanelFold;
    out_.rect(centre - 0.5f * kBar, middle - 0.5f * kThick, kBar, kThick, chrome::kInk, 0, 0.0f,
              0.5f * kThick);
    if (folded) {
        out_.rect(centre - 0.5f * kThick, middle - 0.5f * kBar, kThick, kBar, chrome::kInk, 0,
                  0.0f, 0.5f * kThick);
    }
    out_.target(GeoTargetNone, 0);
}

usize Panel::text(std::string_view text, const TextStyle& style, u32 colour, usize lines,
                  float indent) {
    const float room = std::max(1.0f, width_ - indent);
    std::vector<std::string> set = wrapText(text, style, room);
    if (lines > 0 && set.size() > lines) {
        // The last line kept runs into the next, to be cut short with an ellipsis.
        set[lines - 1] = setText(set[lines - 1] + " " + set[lines], style, room);
        set.resize(lines);
    }
    for (const std::string& line : set) {
        if (!line.empty()) {
            out_.text(line, style, colour, indent, y_ + ascentOf(style), room);
        }
        y_ += lineHeightOf(style);
    }
    return set.size();
}

void Panel::value(std::string_view key, std::string_view value) {
    constexpr float kGap = 10.0f; // between the key and its value
    const float baseline = y_ + ascentOf(kPanelText);
    const float keyRoom = 0.5f * width_;
    const std::string keySet = setText(key, kPanelText, keyRoom);
    const float used = textWidth(keySet, kPanelText);
    out_.text(keySet, kPanelText, chrome::kMuted, 0.0f, baseline, keyRoom);
    const float room = std::max(1.0f, width_ - used - kGap);
    out_.text(setText(value, kPanelText, room), kPanelText, chrome::kInk, width_ - room, baseline,
              room, 2);
    y_ += lineHeightOf(kPanelText);
}

void Panel::dot(u32 fill, const TextStyle& line, float indent) {
    // As the Structure card's list marks an item: 10 points across, ringed in ink, on the middle
    // of the line.
    const float top = y_ + 0.5f * (lineHeightOf(line) - kPanelDot);
    out_.rect(indent, top, kPanelDot, kPanelDot, fill, chrome::kInk, 1.25f, 0.5f * kPanelDot);
}

} // namespace geo::gallery
