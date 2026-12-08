// Drawings an extension makes on the model or the view (ADR 0023, decision 2, "Drawing";
// Docs/api/protocol-2.md): lines, points and text, each with its own look or the style's. Read from
// a `draw.set` document, kept by owner and id, and built into marks drawn after the kit's, with
// none of the kit's focus. The engine still draws: a look says how, within what it draws well.
#pragma once

#include "annotate/address.h"
#include "annotate/drawing.h"
#include "annotate/marks.h"
#include "annotate/mesh_edges.h"
#include "base/types.h"
#include "scene/scene.h"
#include "shaders/shared/gpu_types.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace geo::annotate {

/// How a drawn thing looks. Whatever isn't given is the style's.
struct DrawLook {
    std::optional<u32> color; // RGBA8, red in the low byte, from "#rrggbb" or "#rrggbbaa"
    std::optional<Tone> tone; // the style's colour for a tone; note when neither is given
    float opacity = 1.0f;     // times the colour's own alpha
    float width = 0.0f;       // a line's, in points; 0 for the style's
    /// A line's pattern: on, off, on, ... in points, 2 to 8 numbers; empty for solid.
    std::vector<float> dashes;
    MarkHidden hidden = kHiddenDashed; // how it shows where the model hides it
    bool onView = false; // anchored on the view, in points from its top left, over the model
    float lift = 0.0f;   // toward the eye, in points, so it stands off a face
    /// Drawn at each placement of this node, in its frame; in the files' frame without.
    std::optional<Target> frame;
    u32 frameDocument = 0;
};

/// A mesh's values, one a point, drawn through a colour map from `low` to `high`.
struct DrawField {
    std::vector<float> values;
    render::ColourMap map{};
    float low = 0.0f;
    float high = 1.0f;
};

struct DrawItem {
    enum class Kind : u8 { Line, Point, Text, Mesh, Legend, Dimension };
    enum class Shape : u8 { Disc, Square, Diamond, Cross }; // a point's
    enum class Align : u8 { Start, Middle, End };           // a text's, along its line
    enum class Arrows : u8 { None, Start, End, Both };      // a line's, at its ends
    Kind kind = Kind::Line;
    std::string id; // its own, if it has one: unique in its drawing
    // A mesh given by its id alone: its points and triangles are those it had in the drawing's
    // last version, found as the drawing replaces it.
    bool kept = false;
    // A line's, two or more; a point's or a text's, one; a dimension's, from and to; a mesh's.
    std::vector<Point> points;
    std::vector<u32> triangles; // a mesh's: three indices into its points a triangle
    bool closed = false;        // a line's: back to its first point
    Arrows arrows = Arrows::None;
    float size = 0.0f;          // a point's across, a text's height, in points; 0 for the style's
    Shape shape = Shape::Disc;
    std::string text;
    Align align = Align::Middle;
    std::array<float, 2> offset{};  // a text's, in points, right and down from its point
    // A line's or a dimension's: how far it stands off its points on screen, in points, toward
    // the side facing up the screen (negative, the other).
    float standOff = 0.0f;
    // A dimension's: a direction in the model, which it stands off toward on screen in place of up.
    std::optional<Point> side;
    bool service = false;           // a text laid out by the label service, else fixed where given
    std::optional<DrawField> field; // a mesh's; a legend's map and range, without values
    // A legend's: its bar's width and length in points, along which way, and its ticks, as a
    // count or as values.
    std::array<float, 2> bar{12.0f, 160.0f};
    bool across = false; // along the view's right, rather than up
    u32 tickCount = 5;
    std::vector<double> ticks;
    DrawLook look;
    // A mesh's: whether a section caps it where it cuts it, whether it is outlined, and its edges:
    // the style's, none, or its own strokes, in `edgeLook`, found as it is set.
    enum class Edges : u8 { Style, None, Own };
    bool cap = true;
    bool outline = true;
    Edges edges = Edges::Style;
    DrawLook edgeLook;
    std::shared_ptr<const MeshEdges> meshEdges;
};

struct Drawing {
    std::string id;
    std::vector<DrawItem> items;
    /// Items left out, and why, in the report's words.
    std::vector<std::string> skipped;
};

struct DrawingLimits {
    usize bytes = 16u << 20;
    u32 items = 100000;
    u32 points = 1000000; // of every item
    u32 texts = 10000;
    u32 triangles = 2000000; // of every mesh
    u32 legends = 16;        // each some 140 strokes and 12 texts
};

/// Reads draw.set's params: {id, look?, items}, `look` giving every item's look where its own
/// doesn't. False, with why, for a document refused whole; an item that can't be drawn is skipped,
/// and said in `skipped`.
bool readDrawing(std::string_view text, Drawing& out, std::string& error,
                 const DrawingLimits& limits = {});

/// Reads a list of draw.set params, as a picture takes a session's drawings: each as readDrawing
/// reads it, its items' limits shared by all. False, with why, if any is refused.
bool readDrawings(std::string_view text, std::vector<Drawing>& out, std::string& error,
                  const DrawingLimits& limits = {});

/// Where an item drawn came from: its drawing, by its place among those shown, and its place there.
struct DrawnItem {
    u32 drawing = 0;
    u32 item = 0;
};

/// Every extension's drawings, by owner and id, in the order they were first set.
class Drawings {
public:
    /// Shows `drawing` for `owner`, in place of its drawing with the same id: a mesh given by its
    /// id alone takes that one's points and triangles. Returns its report, as JSON: its id, its
    /// items, those drawn, the frames that didn't resolve against `scene`, and what was skipped.
    std::string set(std::string owner, Drawing drawing, const scene::Scene& scene);
    /// Takes away `owner`'s drawing `id`, or all of its drawings for an empty id. Whether any went.
    bool clear(std::string_view owner, std::string_view id);
    /// Takes away every owner's drawings, as everything closes.
    void clearAll() {
        shown_.clear();
        addresses_.clear();
    }
    bool empty() const { return shown_.empty(); }
    /// The scene changed: frames resolve again, against the new one.
    void sceneChanged() { addresses_.clear(); }

    /// Appends what the drawings draw to `marks`, after what it holds, and where each of the items
    /// it adds came from to `items`, in their order.
    void build(const scene::Scene& scene, Marks& marks, std::vector<DrawnItem>& items) const;

    const std::string& owner(u32 drawing) const { return shown_[drawing].owner; }
    const std::string& id(u32 drawing) const { return shown_[drawing].drawing.id; }

private:
    struct Entry {
        std::string owner;
        Drawing drawing;
    };
    /// Gives `drawing`'s kept meshes the points and triangles of `last`'s with their ids, moving
    /// them out of it; skips, and says, those it can't.
    static void keep(Drawing& drawing, Drawing* last);
    /// The placements of an item's frame, or none where it doesn't resolve, with how it fared.
    std::vector<std::array<float, 12>> placements(const DrawLook& look, const scene::Scene& scene,
                                                  Resolution* fared) const;

    std::vector<Entry> shown_;
    // Each document's addresses, kept while the scene is: a frame's path or names resolve once.
    mutable std::vector<std::unique_ptr<Addresses>> addresses_;
};

} // namespace geo::annotate
