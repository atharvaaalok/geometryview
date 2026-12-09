// What programs that drive the viewer declare for the person to use (ADR 0020, decision 12):
// commands, each with a title and a key it asks for, and panels of rows. The launcher hands the
// core every connected program's declarations at once; the core reads them within limits, grants
// keys, lays them out as the gallery's display list for the Mac's and the browser's painters to
// draw alike, and says which program to tell when the person uses one. No code of a program's runs
// here.
#pragma once

#include "base/types.h"
#include "gallery/display.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace geo::annotate {

/// What the declarations may hold (Docs/api/protocol-1.md, "Commands and panels").
inline constexpr usize kProgramsBytes = 1024 * 1024; // every program's, 16 of 32 KiB each
inline constexpr u32 kMostPrograms = 16;
inline constexpr u32 kMostCommands = 32; // a program's
inline constexpr u32 kMostPanels = 4;    // a program's
inline constexpr u32 kMostRows = 64;     // a panel's
inline constexpr u32 kMostChoices = 8;   // a choice's options
inline constexpr u32 kMostListed = 16;   // a list's lines
inline constexpr usize kMostLabel = 120; // a title, label, key or value, in characters
inline constexpr usize kMostText = 1024; // a text row, in bytes
inline constexpr usize kMostId = 64;
inline constexpr u32 kMostToolbar = 8; // toolbar buttons, every program's

/// The icons a command's toolbar button may show: the chrome's own (Web/viewer/icons.js), less
/// those that mean the chrome's navigation. As the capability report lists them
/// (Launcher/src/clients.mjs).
inline constexpr std::string_view kToolbarIcons[] = {
    "alert",   "assembly", "atlas",      "camera", "catalogue", "check",     "cube",
    "eye",     "eyeSlash", "file",       "fit",    "folder",    "ghost",     "layer",
    "palette", "parts",    "plates",     "plus",   "poster",    "redo",      "scissors",
    "scope",   "search",   "seeThrough", "sheet",  "ladders",   "triangles", "undo",
};

enum class RowKind : u8 { Heading, Text, Value, List, Toggle, Button, Choice };

struct Row {
    RowKind kind = RowKind::Text;
    std::string id;                 // a toggle's, button's or choice's, which the event names
    std::string label;              // a heading's or text's words, a value's key, a control's label
    std::string value;              // a value's value
    std::vector<std::string> lines; // a list's lines, or a choice's options
    bool on = false;                // a toggle's
    u32 chosen = 0;                 // a choice's option
};

struct Panel {
    std::string id, title;
    std::vector<Row> rows;
};

struct Command {
    std::string id, title;
    std::string asked;   // the key asked for, as written
    std::string key;     // the key granted, or empty
    std::string refused; // why the key asked for was not granted
    std::string toolbar; // the icon of its button in the toolbar, or empty for none
};

struct Program {
    u32 client = 0;
    std::string name, version;
    std::vector<Command> commands;
    std::vector<Panel> panels;
    // Its hook points (api/2), as the launcher says: those it answers, each with the program asked
    // before it in the person's order, if any; and those taken from it for answering late.
    std::vector<std::string> hooks;
    std::vector<std::string> after; // one a hook, empty where it is asked first
    std::vector<std::string> off;
    std::vector<std::string> problems; // what was left out, and why
};

/// Reads `[{client, name, version, commands, panels}]`, in the order the programs declared theirs.
/// Past a count's limit, the first are kept; a command, panel or row that can't be read is left
/// out. Either is listed among the program's problems. False, with `error`, for a document that
/// can't be read at all, or is over kProgramsBytes.
bool readPrograms(std::string_view json, std::vector<Program>& out, std::string& error);

/// A key as programs and hosts write it, in the form keys are compared in: a letter or a digit, or
/// `shift+` and a letter, lower case ("shift+m"). Nothing for any other key.
std::optional<std::string> normalKey(std::string_view key);

/// Grants each command the key it asked for, in order: refused where the host has the key, or an
/// earlier command does. `taken` is the host's own keys, normalised.
void grantKeys(std::span<Program> programs, std::span<const std::string> taken);

/// What each program's declarations came to: `{"programs": [{client, commands: [{id, key} or {id,
/// refused}], problems}]}`.
std::string programsReport(std::span<const Program> programs);

/// The width the Programs view is laid out in.
inline constexpr float kProgramsWidth = 258.0f;

/// Lays every program's commands and panels out from the top down, `width` points wide, onto
/// `out`, each control a target (GeoTargetProgram) to hand back to `usePrograms`. Returns the
/// height. `first` is added to each program's place in its targets: a card a program answers is
/// laid out apart, as kCardPrograms. A card has `fold`, whether it is folded: the fold control
/// stands at its first line's end (gallery::Panel::fold), and folded, the head is all there is:
/// the first program's name and its first panel's title.
float layoutPrograms(std::span<const Program> programs, float width, gallery::Display& out,
                     u32 first = 0, std::optional<bool> fold = std::nullopt);

/// What "Ask first", beside a program asked after another for its hook points, tells: no
/// program's command could be it, as ids begin with a letter or digit.
inline constexpr std::string_view kAskFirst = "#first";

/// Where a card's targets begin (layoutPrograms' `first`): their top bit tells them from the
/// Programs view's.
inline constexpr u32 kCardPrograms = 0x80;

/// The person used the control `target` names: a toggle flips, a choice takes the option. Returns
/// what to tell its program, `{"client", "command", "panel", "value"}`, or nothing if the target
/// names nothing. A program's "Ask first" is told as kAskFirst, for the launcher to act on.
std::optional<std::string> usePrograms(std::span<Program> programs, u32 target);

/// The command a key was granted to, as `usePrograms` tells it, or nothing.
std::optional<std::string> programKey(std::span<const Program> programs, std::string_view key);

} // namespace geo::annotate
