#include "annotate/programs.h"

#include "base/fmt.h"
#include "base/json.h"
#include "gallery/panel.h"

#include <algorithm>
#include <cmath>

namespace geo::annotate {
namespace {

// Characters, as the schema counts them: code points.
usize characters(std::string_view text) {
    return usize(
        std::count_if(text.begin(), text.end(), [](char c) { return (u8(c) & 0xC0) != 0x80; }));
}

bool validId(std::string_view id) {
    const auto plain = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    return !id.empty() && id.size() <= kMostId && plain(id[0]) &&
           std::all_of(id.begin(), id.end(), [&](char c) {
               return plain(c) || c == '.' || c == '_' || c == ':' || c == '-';
           });
}

// A label: a string of 1 to kMostLabel characters, or, if `empty`, none.
bool label(const json::Value& value, std::string& out, bool empty = false) {
    if (value.isNull() && empty) {
        out.clear();
        return true;
    }
    if (!value.isString()) {
        return false;
    }
    const usize count = characters(value.asString());
    if ((count == 0 && !empty) || count > kMostLabel) {
        return false;
    }
    out = value.asString();
    return true;
}

// Why a text field was refused: missing, not a string at all, or not `length` long.
std::string refusal(const json::Value& value, std::string_view what, std::string_view length) {
    if (value.isNull()) {
        return fmt("{} is missing", what);
    }
    return value.isString() ? fmt("{} is not {}", what, length) : fmt("{} is not a string", what);
}

// A target names a program, a command or a panel's row, and a choice's option.
constexpr u32 kCommandBit = 1u << 23;
constexpr u32 kAskFirstCommand = 0x7F; // past kMostCommands: "Ask first"
constexpr u32 kMostHooks = 8;

constexpr u32 targetOf(u32 program, bool command, u32 index, u32 row, u32 option) {
    return (program << 24) | (command ? kCommandBit : 0u) | (index << 16) | (row << 8) | option;
}

std::optional<RowKind> rowKind(std::string_view name) {
    static constexpr std::pair<std::string_view, RowKind> kKinds[] = {
        {"heading", RowKind::Heading}, {"text", RowKind::Text},     {"value", RowKind::Value},
        {"list", RowKind::List},       {"toggle", RowKind::Toggle}, {"button", RowKind::Button},
        {"choice", RowKind::Choice},
    };
    for (const auto& [kind, row] : kKinds) {
        if (kind == name) {
            return row;
        }
    }
    return std::nullopt;
}

// A row, or why it can't be read.
std::optional<std::string> readRow(const json::Value& value, Row& row) {
    if (!value.isObject() || !value["kind"].isString()) {
        return "a row is an object with a kind";
    }
    const std::optional<RowKind> kind = rowKind(value["kind"].asString());
    if (!kind) {
        return fmt("a row's kind {} is not one this viewer knows", value["kind"].asString());
    }
    row.kind = *kind;
    switch (row.kind) {
    case RowKind::Heading:
        if (!label(value["text"], row.label)) {
            return refusal(value["text"], "a heading's text", "1 to 120 characters");
        }
        return std::nullopt;
    case RowKind::Text:
        if (!value["text"].isString() || value["text"].asString().size() > kMostText) {
            return refusal(value["text"], "a text row's text", "up to 1,024 bytes");
        }
        row.label = value["text"].asString();
        return std::nullopt;
    case RowKind::Value: {
        const json::Value& shown = value["value"];
        std::string text;
        if (shown.isNumber() && std::isfinite(shown.asNumber())) {
            text = fmt("{}", shown.asNumber());
        } else if (!label(shown, text, true)) {
            return "a value is a number, or text of up to 120 characters";
        }
        if (!label(value["key"], row.label)) {
            return refusal(value["key"], "a value's key", "1 to 120 characters");
        }
        row.value = std::move(text);
        return std::nullopt;
    }
    case RowKind::List:
        if (!value["items"].isArray() || value["items"].size() > kMostListed) {
            return "a list's items are up to 16";
        }
        for (const json::Value& item : value["items"].items()) {
            std::string line;
            if (!label(item, line)) {
                return refusal(item, "a list's item", "1 to 120 characters");
            }
            row.lines.push_back(std::move(line));
        }
        return std::nullopt;
    case RowKind::Toggle:
    case RowKind::Button:
    case RowKind::Choice:
        break;
    }
    if (!value["id"].isString() || !validId(value["id"].asString())) {
        return "a control's id is not 1 to 64 letters, digits, '.', '_', ':' or '-'";
    }
    row.id = value["id"].asString();
    if (!label(value["label"], row.label, row.kind == RowKind::Choice)) {
        return refusal(value["label"], fmt("{}'s label", row.id), "1 to 120 characters");
    }
    if (row.kind == RowKind::Toggle) {
        row.on = value["on"].asBool(false);
    } else if (row.kind == RowKind::Choice) {
        const json::Value& options = value["options"];
        if (!options.isArray() || options.size() < 2 || options.size() > kMostChoices) {
            return fmt("{} has not 2 to 8 options", row.id);
        }
        for (const json::Value& option : options.items()) {
            std::string text;
            if (!label(option, text)) {
                return refusal(option, fmt("an option of {}", row.id), "1 to 120 characters");
            }
            row.lines.push_back(std::move(text));
        }
        const std::string& chosen = value["value"].asString();
        const auto at = std::find(row.lines.begin(), row.lines.end(), chosen);
        row.chosen = at == row.lines.end() ? 0u : u32(at - row.lines.begin());
    }
    return std::nullopt;
}

void readProgram(const json::Value& value, Program& program) {
    program.client = u32(std::clamp(value["client"].asNumber(0.0), 0.0, 1e9));
    if (!label(value["name"], program.name)) {
        program.name = "client";
    }
    label(value["version"], program.version, true);
    const auto keep = [&](const json::Value& list, u32 most, std::string_view what) {
        if (list.size() > most) {
            program.problems.push_back(
                fmt("more than {} {}: the first {} are kept", most, what, most));
        }
        return std::min<usize>(list.size(), most);
    };

    const json::Value& commands = value["commands"];
    for (usize i = 0; i < keep(commands, kMostCommands, "commands"); ++i) {
        const json::Value& c = commands[i];
        Command command;
        if (!c["id"].isString() || !validId(c["id"].asString())) {
            program.problems.push_back("a command's id is not 1 to 64 letters, digits, '.', '_', "
                                       "':' or '-'");
            continue;
        }
        command.id = c["id"].asString();
        if (!label(c["title"], command.title)) {
            program.problems.push_back(
                refusal(c["title"], fmt("{}'s title", command.id), "1 to 120 characters"));
            continue;
        }
        if (std::any_of(program.commands.begin(), program.commands.end(),
                        [&](const Command& other) { return other.id == command.id; })) {
            program.problems.push_back(fmt("{} is declared twice: the first is kept", command.id));
            continue;
        }
        if (c["key"].isString()) {
            command.asked = c["key"].asString().substr(0, kMostLabel);
        }
        if (const json::Value& icon = c["toolbar"]; !icon.isNull()) {
            const bool known =
                icon.isString() && std::find(std::begin(kToolbarIcons), std::end(kToolbarIcons),
                                             icon.asString()) != std::end(kToolbarIcons);
            if (known) {
                command.toolbar = icon.asString();
            } else {
                program.problems.push_back(fmt(
                    "{}'s toolbar icon is not one of the viewer's: it has no button", command.id));
            }
        }
        program.commands.push_back(std::move(command));
    }

    // Its hook points, as the launcher tells them: short names, a few.
    const auto names = [&](const json::Value& list, std::vector<std::string>& out) {
        for (usize i = 0; i < std::min<usize>(list.size(), kMostHooks); ++i) {
            std::string name;
            if (label(list[i], name)) {
                out.push_back(std::move(name));
            }
        }
    };
    names(value["hooks"], program.hooks);
    names(value["off"], program.off);
    for (const std::string& hook : program.hooks) {
        std::string before;
        label(value["after"][hook], before, true);
        program.after.push_back(std::move(before));
    }

    const json::Value& panels = value["panels"];
    for (usize i = 0; i < keep(panels, kMostPanels, "panels"); ++i) {
        const json::Value& p = panels[i];
        Panel panel;
        if (!p["id"].isString() || !validId(p["id"].asString())) {
            program.problems.push_back("a panel's id is not 1 to 64 letters, digits, '.', '_', ':' "
                                       "or '-'");
            continue;
        }
        panel.id = p["id"].asString();
        if (!label(p["title"], panel.title, true)) {
            program.problems.push_back(
                refusal(p["title"], fmt("{}'s title", panel.id), "up to 120 characters"));
            continue;
        }
        if (std::any_of(program.panels.begin(), program.panels.end(),
                        [&](const Panel& other) { return other.id == panel.id; })) {
            program.problems.push_back(fmt("{} is declared twice: the first is kept", panel.id));
            continue;
        }
        const json::Value& rows = p["rows"];
        for (usize r = 0; r < keep(rows, kMostRows, "rows in a panel"); ++r) {
            Row row;
            if (std::optional<std::string> problem = readRow(rows[r], row)) {
                program.problems.push_back(fmt("{}, row {}: {}", panel.id, r + 1, *problem));
                continue;
            }
            const bool control = !row.id.empty();
            if (control && std::any_of(panel.rows.begin(), panel.rows.end(),
                                       [&](const Row& other) { return other.id == row.id; })) {
                program.problems.push_back(fmt("{}, row {}: {} is used twice: the first is kept",
                                               panel.id, r + 1, row.id));
                continue;
            }
            panel.rows.push_back(std::move(row));
        }
        program.panels.push_back(std::move(panel));
    }
}

// A key as the shortcut sheet shows it: ⇧ for shift, the letter in capitals.
std::string keyCap(std::string_view key) {
    std::string cap;
    if (key.starts_with("shift+")) {
        cap = "⇧";
        key.remove_prefix(6);
    }
    for (const char c : key) {
        cap += char(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
    }
    return cap;
}

std::string useJson(const Program& program, std::string_view command, const Panel* panel,
                    const std::string* text, std::optional<bool> on) {
    std::string out = fmt("{{\"client\": {}, \"command\": ", program.client);
    json::writeString(out, command);
    if (panel != nullptr) {
        out += ", \"panel\": ";
        json::writeString(out, panel->id);
    }
    if (text != nullptr) {
        out += ", \"value\": ";
        json::writeString(out, *text);
    } else if (on) {
        out += *on ? ", \"value\": true" : ", \"value\": false";
    }
    out += "}";
    return out;
}

} // namespace

bool readPrograms(std::string_view text, std::vector<Program>& out, std::string& error) {
    out.clear();
    json::Value value;
    json::Limits limits;
    limits.bytes = kProgramsBytes;
    limits.depth = 8;
    limits.values = 64 * 1024;
    limits.string = kMostText;
    if (!json::parse(text, value, error, limits)) {
        return false;
    }
    if (!value.isArray()) {
        error = "The programs' declarations are an array.";
        return false;
    }
    for (usize i = 0; i < std::min<usize>(value.size(), kMostPrograms); ++i) {
        if (value[i].isObject()) {
            readProgram(value[i], out.emplace_back());
        }
    }
    // The toolbar has room for so many buttons, the first declared.
    u32 buttons = 0;
    for (Program& program : out) {
        for (Command& command : program.commands) {
            if (!command.toolbar.empty() && ++buttons > kMostToolbar) {
                command.toolbar.clear();
                program.problems.push_back(
                    fmt("{} has no toolbar button: the toolbar has {} for every program's",
                        command.id, kMostToolbar));
            }
        }
    }
    return true;
}

std::optional<std::string> normalKey(std::string_view key) {
    std::string lower;
    for (const char c : key) {
        lower += char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    }
    std::string_view rest = lower;
    const bool shift = rest.starts_with("shift+");
    if (shift) {
        rest.remove_prefix(6);
    }
    // Shift with a digit types a sign, which keyboards differ on: no key a program could count on.
    const bool letter = rest.size() == 1 && rest[0] >= 'a' && rest[0] <= 'z';
    const bool digit = rest.size() == 1 && rest[0] >= '0' && rest[0] <= '9';
    if (!letter && !(digit && !shift)) {
        return std::nullopt;
    }
    return shift ? "shift+" + std::string(rest) : std::string(rest);
}

void grantKeys(std::span<Program> programs, std::span<const std::string> taken) {
    std::vector<std::string> granted(taken.begin(), taken.end());
    for (Program& program : programs) {
        for (Command& command : program.commands) {
            command.key.clear();
            command.refused.clear();
            if (command.asked.empty()) {
                continue;
            }
            const std::optional<std::string> key = normalKey(command.asked);
            if (!key) {
                command.refused = "a key is a letter or a digit, or shift+ and a letter";
            } else if (std::find(taken.begin(), taken.end(), *key) != taken.end()) {
                command.refused = "GeometryView uses this key";
            } else if (std::find(granted.begin(), granted.end(), *key) != granted.end()) {
                command.refused = "another command has this key";
            } else {
                command.key = *key;
                granted.push_back(*key);
            }
        }
    }
}

std::string programsReport(std::span<const Program> programs) {
    std::string out = "{\"programs\": [";
    for (usize p = 0; p < programs.size(); ++p) {
        const Program& program = programs[p];
        out += fmt("{}{{\"client\": {}, \"commands\": [", p > 0 ? ", " : "", program.client);
        for (usize c = 0; c < program.commands.size(); ++c) {
            const Command& command = program.commands[c];
            out += c > 0 ? ", {\"id\": " : "{\"id\": ";
            json::writeString(out, command.id);
            if (!command.key.empty()) {
                out += ", \"key\": ";
                json::writeString(out, command.key);
            } else if (!command.refused.empty()) {
                out += ", \"refused\": ";
                json::writeString(out, command.refused);
            }
            if (!command.toolbar.empty()) {
                out += ", \"toolbar\": ";
                json::writeString(out, command.toolbar);
            }
            out += "}";
        }
        out += "], \"problems\": [";
        for (usize i = 0; i < program.problems.size(); ++i) {
            out += i > 0 ? ", " : "";
            json::writeString(out, program.problems[i]);
        }
        out += "]}";
    }
    out += "]}";
    return out;
}

float layoutPrograms(std::span<const Program> programs, float width, gallery::Display& out,
                     u32 first, std::optional<bool> fold) {
    using namespace gallery;
    constexpr float kControl = 26.0f; // a button's height, as the chrome's pills
    constexpr float kChip = 22.0f;
    constexpr float kPad = 10.0f;
    constexpr float kTrack = 30.0f, kTrackHeight = 16.0f, kKnob = 12.0f;
    constexpr float kRowGap = 6.0f;
    gallery::Panel panel(out, width);
    const float textLine = lineHeightOf(kPanelText);

    // A pill across the panel with its label, and a key's cap on the right.
    const auto button = [&](std::string_view title, std::string_view cap, u32 target) {
        const float top = panel.height();
        out.target(GeoTargetProgram, target);
        out.rect(0.0f, top, width, kControl, chrome::kPaper, chrome::kInk, kPanelRule,
                 0.5f * kControl);
        const float baseline =
            top + 0.5f * (kControl - lineHeightOf(kPanelText)) + ascentOf(kPanelText);
        float room = width - 2.0f * kPad;
        if (!cap.empty()) {
            const float used = textWidth(cap, kPanelSmall);
            out.text(cap, kPanelSmall, chrome::kMuted, width - kPad - used, baseline, used, 2);
            room -= used + kPad;
        }
        out.text(setText(title, kPanelText, room), kPanelText, chrome::kInk, kPad, baseline, room);
        out.target(GeoTargetNone, 0);
        panel.space(kControl);
    };

    // "hover, click and card"
    const auto listed = [](std::span<const std::string> names) {
        std::string out;
        for (usize i = 0; i < names.size(); ++i) {
            out += i == 0 ? "" : i + 1 == names.size() ? " and " : ", ";
            out += names[i];
        }
        return out;
    };

    // A card's head: its first line, where the fold control stands, through its first panel's
    // title. Folded, it is all the card lays out.
    float headLine = -1.0f;
    bool headed = false;
    const auto headEnds = [&]() {
        const float head = std::max(panel.height(), headLine + kPanelFold);
        panel.fold(*fold, headLine, head);
        headLine = -1.0f;
        return head;
    };

    for (u32 p = 0; p < programs.size(); ++p) {
        const Program& program = programs[p];
        if (program.commands.empty() && program.panels.empty() && program.hooks.empty() &&
            program.off.empty()) {
            continue;
        }
        if (panel.height() > 0.0f) {
            panel.rule();
        }
        panel.block();
        const bool head = fold.has_value() && !headed;
        if (head) {
            headed = true;
            panel.space(gallery::Panel::foldSpace());
            headLine = panel.height();
        }
        panel.kind(program.name, program.version, 0.0f, head ? kPanelFoldRoom : 0.0f);
        if (head && *fold) {
            if (!program.panels.empty() && !program.panels[0].title.empty()) {
                panel.block();
                panel.text(program.panels[0].title, kPanelTitle, chrome::kInk, 2);
            }
            return headEnds();
        }
        // What it answers in the viewer's place, and where it stands in the person's order:
        // "Answers card, asked first; hover after sim".
        if (!program.hooks.empty()) {
            std::vector<std::string> said;
            std::vector<std::string> firsts;
            std::vector<std::string> befores;
            for (usize h = 0; h < program.hooks.size(); ++h) {
                if (program.after[h].empty()) {
                    firsts.push_back(program.hooks[h]);
                } else if (std::find(befores.begin(), befores.end(), program.after[h]) ==
                           befores.end()) {
                    befores.push_back(program.after[h]);
                }
            }
            if (!firsts.empty()) {
                said.push_back(listed(firsts) + (befores.empty() ? ", asked first" : " first"));
            }
            for (const std::string& before : befores) {
                std::vector<std::string> after;
                for (usize h = 0; h < program.hooks.size(); ++h) {
                    if (program.after[h] == before) {
                        after.push_back(program.hooks[h]);
                    }
                }
                said.push_back(listed(after) + " after " + before);
            }
            std::string says = "Answers ";
            for (usize s = 0; s < said.size(); ++s) {
                says += (s == 0 ? "" : "; ") + said[s];
            }
            panel.space(kRowGap);
            panel.text(says, kPanelSmall, chrome::kMuted, 3);
            if (!befores.empty()) {
                panel.space(kRowGap);
                button("Ask first", "", targetOf(p + first, true, kAskFirstCommand, 0, 0));
            }
        }
        if (!program.off.empty()) {
            panel.space(kRowGap);
            panel.text("Off for answering late: " + listed(program.off), kPanelSmall,
                       chrome::kMuted, 3);
        }
        for (u32 c = 0; c < program.commands.size(); ++c) {
            panel.space(kRowGap);
            const Command& command = program.commands[c];
            button(command.title, command.key.empty() ? "" : keyCap(command.key),
                   targetOf(p + first, true, c, 0, 0));
        }
        for (u32 i = 0; i < program.panels.size(); ++i) {
            const annotate::Panel& declared = program.panels[i];
            panel.block();
            if (!declared.title.empty()) {
                panel.text(declared.title, kPanelTitle, chrome::kInk, 2);
            }
            if (headLine >= 0.0f) {
                headEnds();
            }
            for (u32 r = 0; r < declared.rows.size(); ++r) {
                const Row& row = declared.rows[r];
                panel.space(kRowGap);
                const float top = panel.height();
                switch (row.kind) {
                case RowKind::Heading:
                    panel.space(kRowGap);
                    panel.kind(row.label);
                    break;
                case RowKind::Text:
                    panel.text(row.label, kPanelText, chrome::kInk);
                    break;
                case RowKind::Value:
                    panel.value(row.label, row.value); // the key muted, the value on the right
                    break;
                case RowKind::List:
                    for (usize line = 0; line < row.lines.size(); ++line) {
                        if (line > 0) {
                            panel.space(2.0f);
                        }
                        const float at = panel.height() + 0.5f * textLine - 2.0f;
                        out.rect(2.0f, at, 4.0f, 4.0f, chrome::kInk, 0, 0.0f, 2.0f);
                        panel.text(row.lines[line], kPanelText, chrome::kInk, 2, 14.0f);
                    }
                    break;
                case RowKind::Toggle: {
                    // The label, and a switch on the right: ink and to the right while on.
                    const float rowHeight = std::max(textLine, kTrackHeight + 4.0f);
                    out.target(GeoTargetProgram, targetOf(p + first, false, i, r, 0));
                    // The whole row takes a click.
                    out.rect(0.0f, top, width, rowHeight, 0, 0, 0.0f);
                    const float baseline =
                        top + 0.5f * (rowHeight - textLine) + ascentOf(kPanelText);
                    const float room = width - kTrack - kPad;
                    out.text(setText(row.label, kPanelText, room), kPanelText, chrome::kInk, 0.0f,
                             baseline, room);
                    const float trackTop = top + 0.5f * (rowHeight - kTrackHeight);
                    out.rect(width - kTrack, trackTop, kTrack, kTrackHeight,
                             row.on ? chrome::kInk : chrome::kRule, chrome::kInk, 1.25f,
                             0.5f * kTrackHeight);
                    const float inset = 0.5f * (kTrackHeight - kKnob);
                    const float knobX = row.on ? width - inset - kKnob : width - kTrack + inset;
                    out.rect(knobX, trackTop + inset, kKnob, kKnob, chrome::kPaper, chrome::kInk,
                             1.25f, 0.5f * kKnob);
                    out.target(GeoTargetNone, 0);
                    panel.space(rowHeight);
                    break;
                }
                case RowKind::Button:
                    button(row.label, "", targetOf(p + first, false, i, r, 0));
                    break;
                case RowKind::Choice: {
                    // Its label, then its options as chips, the one chosen in ink, wrapping.
                    if (!row.label.empty()) {
                        panel.text(row.label, kPanelSmall, chrome::kMuted, 1);
                        panel.space(4.0f);
                    }
                    float x = 0.0f, y = panel.height();
                    for (u32 o = 0; o < row.lines.size(); ++o) {
                        const std::string text =
                            setText(row.lines[o], kPanelText, width - 2.0f * kPad);
                        const float chip = textWidth(text, kPanelText) + 2.0f * kPad;
                        if (x > 0.0f && x + chip > width) {
                            x = 0.0f;
                            y += kChip + 4.0f;
                        }
                        const bool chosen = o == row.chosen;
                        out.target(GeoTargetProgram, targetOf(p + first, false, i, r, o));
                        out.rect(x, y, chip, kChip, chosen ? chrome::kInk : chrome::kPaper,
                                 chosen ? chrome::kInk : chrome::kRule, 1.25f, 0.5f * kChip);
                        const float baseline = y + 0.5f * (kChip - textLine) + ascentOf(kPanelText);
                        out.text(text, kPanelText, chosen ? chrome::kPaper : chrome::kInk, x + kPad,
                                 baseline, chip - 2.0f * kPad);
                        out.target(GeoTargetNone, 0);
                        x += chip + 4.0f;
                    }
                    panel.space(y + kChip - panel.height());
                    break;
                }
                }
            }
        }
        if (headLine >= 0.0f) {
            headEnds(); // no panel: the head is its first line
        }
    }
    return panel.height();
}

std::optional<std::string> usePrograms(std::span<Program> programs, u32 target) {
    const u32 p = target >> 24;
    const u32 index = (target >> 16) & 0x7F;
    if (p >= programs.size()) {
        return std::nullopt;
    }
    Program& program = programs[p];
    if ((target & kCommandBit) != 0 && index == kAskFirstCommand) {
        const bool after = std::any_of(program.after.begin(), program.after.end(),
                                       [](const std::string& before) { return !before.empty(); });
        return after ? std::optional(useJson(program, kAskFirst, nullptr, nullptr, std::nullopt))
                     : std::nullopt;
    }
    if ((target & kCommandBit) != 0) {
        return index < program.commands.size()
                   ? std::optional(useJson(program, program.commands[index].id, nullptr, nullptr,
                                           std::nullopt))
                   : std::nullopt;
    }
    const u32 r = (target >> 8) & 0xFF, option = target & 0xFF;
    if (index >= program.panels.size() || r >= program.panels[index].rows.size()) {
        return std::nullopt;
    }
    Panel& panel = program.panels[index];
    Row& row = panel.rows[r];
    switch (row.kind) {
    case RowKind::Toggle:
        row.on = !row.on;
        return useJson(program, row.id, &panel, nullptr, row.on);
    case RowKind::Button:
        return useJson(program, row.id, &panel, nullptr, std::nullopt);
    case RowKind::Choice:
        if (option >= row.lines.size()) {
            return std::nullopt;
        }
        row.chosen = option;
        return useJson(program, row.id, &panel, &row.lines[option], std::nullopt);
    default:
        return std::nullopt;
    }
}

std::optional<std::string> programKey(std::span<const Program> programs, std::string_view key) {
    const std::optional<std::string> normal = normalKey(key);
    if (!normal) {
        return std::nullopt;
    }
    for (const Program& program : programs) {
        for (const Command& command : program.commands) {
            if (command.key == *normal) {
                return useJson(program, command.id, nullptr, nullptr, std::nullopt);
            }
        }
    }
    return std::nullopt;
}

} // namespace geo::annotate
