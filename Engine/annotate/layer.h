// An annotation layer: what a document of geometryview.annotations/1 asks to show on a model
// (Docs/api/annotations-1.md), read within the limits there. A document is untrusted: it is read
// once, without building a tree of it, and anything wrong in an item is skipped and listed rather
// than guessed at. A document over a limit is refused whole.
#pragma once

#include "annotate/address.h"
#include "base/types.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace geo::annotate {

/// Emphasis levels, strongest first: where two tone one target, the smaller value wins.
enum class Tone : u8 { Critical, Caution, Accent, Note, Partner, Reference };
inline constexpr u32 kToneCount = 6;
const char* toneName(Tone tone);

using Point = std::array<double, 3>;

struct Box {
    Point min{}, max{};
};

/// A cut: removes the side `normal` points to.
struct Plane {
    Point point{}, normal{};
};

struct Emphasis {
    Target target;
    Tone tone = Tone::Note;
    u32 index = 0; // its place in its list in the document, from 0
    u32 place = 0; // 0 for the item's own; k for the item's place k - 1's, toned only there
};

/// The line pattern a drawing would use for a shape (Docs/api/annotations-1.md, "Shapes").
enum class Role : u8 { Feature, Limit, Measure, Result };
inline constexpr u32 kRoleCount = 4;
const char* roleName(Role role);

/// A shape to draw. Its points are millimetres in the file's frame, or in the frame of what `in`
/// names, which places it at every placement of that.
struct Shape {
    enum class Kind : u8 { Point, Polyline, Circle, Axis, Box, Mesh, Dimension };
    Kind kind = Kind::Point;
    Role role = Role::Feature;
    std::optional<Tone> tone; // the item's if absent
    std::optional<Target> in;
    /// point: at; polyline: its points; circle: center, then normal; axis and dimension: from,
    /// then to; box: min, then max; mesh: its positions.
    std::vector<Point> points;
    bool closed = false;        // polyline
    double radius = 0.0;        // circle
    std::string text;           // dimension
    std::vector<u32> triangles; // mesh: three indices into `points` a triangle
    u32 index = 0;              // its place in the item's list in the document, from 0
};

/// (0.10) A close view beside the main one while an item, or one of its places, is focused: the
/// square `size` across centred at `at`, in the model's units, seen as the view looks, larger.
struct DetailView {
    Point at{};
    double size = 0.0;        // above 0
    std::string letter = "A"; // 1 to 3 letters or digits, marking the spot and the view
    bool operator==(const DetailView&) const = default;
};

/// How to see an item when it is focused.
struct ItemView {
    std::optional<Box> frame;
    std::optional<Point> from; // from the item toward the eye, not zero
    std::vector<Plane> section;
    std::optional<DetailView> detail; // a place's in place of its item's
};

/// A place an item gives, for `}` and `{` to step through in the order given, instead of the
/// parts it names.
struct Place {
    std::string title;
    u32 index = 0;            // its place in the item's list in the document, from 0
    ItemView view;            // its frame; its own direction and section, else the item's
    bool ownSection = false;  // it gives a section, perhaps none, in place of the item's
    bool ownEmphasis = false; // it gives tones of its own, in the item's emphasis with its number
};

/// The most places an item may give.
inline constexpr u32 kMaxPlaces = 256;

/// A fact an item states (0.10), a row of its detail card: its key, 1 to 60 characters, and its
/// value, a string of 120 at most or a number, written as JSON would write it.
struct Fact {
    std::string key, value;
    bool operator==(const Fact&) const = default;
};
/// The most facts an item may state.
inline constexpr u32 kMaxFacts = 32;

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

struct Item {
    std::string id, title, label, body;
    std::optional<Tone> tone;
    std::optional<Point> anchor;
    /// Its own emphasis first, as the document lists it, then each place's, in the places' order.
    std::vector<Emphasis> emphasis;
    ItemView view;
    bool reveal = true;
    std::vector<Shape> shapes;
    std::vector<Place> places;
    Show show;         // its own where it gives them, else its layer's
    u8 showGiven = 0;  // which of `show` it gives: 1 its overview, 2 its aside
    std::string group; // the heading the list shows it under (0.10); empty for none
    std::vector<Fact> facts;

    /// The tone of its pin and its mark: its own, else its emphasis's strongest, else note.
    Tone markTone() const;
};

/// The file a layer was made for.
struct ModelRef {
    std::string name;
    std::optional<u64> bytes;
    std::optional<std::array<u8, 16>> hash; // XXH3-128, as the cache keeps it
};

/// The file shown, to compare with a layer's ModelRef: what is known of it.
struct FileFacts {
    std::string name; // no folders; empty if not known
    std::optional<u64> bytes;
    std::optional<std::array<u8, 16>> hash;
};

struct Layer {
    std::string id, title;
    std::optional<ModelRef> model;
    Show show; // for its items that don't give their own
    std::vector<Item> items;
    /// Its items in the order the list shows them, and `]` steps through them: those of no group
    /// first, then each group's, the groups in the order they first come; each in the document's.
    std::vector<u32> order;

    /// The item `k`th in the list's order: the document's, for a layer not read by readLayer.
    u32 listed(usize k) const { return order.size() == items.size() ? order[k] : u32(k); }
    /// Where item `i` stands in the list's order, from 0.
    usize placeInList(u32 i) const {
        if (order.size() != items.size()) {
            return i;
        }
        return usize(std::find(order.begin(), order.end(), i) - order.begin());
    }
    /// What was skipped, and why, one line each: items and targets that break the rules, and forms
    /// this viewer does not know.
    std::vector<std::string> skipped;
};

struct LayerLimits {
    usize bytes = 16u << 20;
    int depth = 32;
    u32 items = 100'000;
    u32 labels = 10'000;
    u32 shapeVertices = 1'000'000;
};

/// Reads a document into `layer`. Returns false, with the reason, for a document that is not a
/// layer or breaks a limit; anything less is skipped and listed in `layer.skipped`.
bool readLayer(std::string_view text, Layer& layer, std::string& error,
               const LayerLimits& limits = {});

/// Whether a layer was made for another version of the file: its name, size or hash differs, of
/// those both know.
bool madeForAnother(const Layer& layer, const FileFacts& file);

/// One emphasis's target, resolved.
struct Outcome {
    u32 item = 0;     // in the layer's items
    u32 emphasis = 0; // in that item's emphasis
    Resolution resolution;
};

/// The target a shape's coordinates are in, resolved.
struct ShapeOutcome {
    u32 item = 0;  // in the layer's items
    u32 shape = 0; // in that item's shapes
    Resolution resolution;
};

/// A layer resolved against the file shown.
struct Report {
    bool stale = false;            // made for another version of the file
    std::vector<Outcome> outcomes; // every emphasis of every item, in order
    // Every shape with an `in`, and every mesh where meshes can't be drawn, in order.
    std::vector<ShapeOutcome> shapes;
    // Outcomes, by index, whose targets tone a part or face that an earlier target already tones,
    // in this layer or one shown before it.
    std::vector<u32> overlaps;

    /// Targets of emphasis and of shapes' `in` with that status.
    u32 count(Status status) const;
};

/// Resolves every target of `layer`. `faceRecords` gives the face records targets with faces need.
/// Where `meshes` is false, the viewer can't pack meshes, and each is reported `unsupported`.
Report resolveLayer(const Layer& layer, const Addresses& addresses, bool stale,
                    const FaceRecords& faceRecords = {}, bool meshes = true);

} // namespace geo::annotate
