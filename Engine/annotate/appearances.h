// How extensions show the model's own parts and faces (ADR 0023, decision 2, "Appearance";
// Docs/api/protocol-2.md): a colour or a tone, an opacity, hidden, lit as hover lights a part. Read
// from an `appearance.set` document, kept by owner and id, and applied over the person's state and
// the kit's tones, never written into them. A later setting wins, field by field.
#pragma once

#include "annotate/address.h"
#include "annotate/drawing.h"
#include "base/types.h"
#include "model/face_state.h"
#include "scene/scene.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace geo::annotate {

/// One item of an appearance: what it names, and what it gives them. Whatever isn't given is left
/// as it was.
struct AppearanceItem {
    struct Named {
        Target target;
        u32 document = 0;
    };
    std::vector<Named> targets;
    std::optional<u32> color;     // RGBA8, red in the low byte, opaque; a part's only
    std::optional<Tone> tone;     // the style's colour for a tone
    std::optional<float> opacity; // 0 to 1, a part's only; from the colour's alpha if not given
    std::optional<bool> hidden;
    std::optional<bool> lit;
    /// A part's: the style's quiet look, as the rest beside a focus; false, its own look again.
    /// Its colour or tone, if it gives one, wins.
    std::optional<bool> quiet;
    std::optional<u32> litColor; // lit in this colour, RGB, not the style's hover colour
};

struct Appearance {
    std::string id;
    std::vector<AppearanceItem> items;
    /// Items left out, and why, in the report's words.
    std::vector<std::string> skipped;
};

struct AppearanceLimits {
    usize bytes = 16u << 20;
    u32 items = 100000;
    u32 targets = 200000; // of every item
};

/// Reads appearance.set's params: {id, items}. False, with why, for a document refused whole; an
/// item that can't be shown is skipped, and said in `skipped`.
bool readAppearance(std::string_view text, Appearance& out, std::string& error,
                    const AppearanceLimits& limits = {});

/// Reads a list of appearance.set params, as a picture takes a session's: each as readAppearance
/// reads it, the limits shared by all. False, with why, if any is refused.
bool readAppearances(std::string_view text, std::vector<Appearance>& out, std::string& error,
                     const AppearanceLimits& limits = {});

/// What every extension's appearance gives, over the person's state, in the scene's global order.
struct Applied {
    // An occurrence's paint: none, a colour (its low 24 bits, RGB) or a tone code (its low 3 bits;
    // 0, the quiet look).
    static constexpr u32 kPaintColor = 1u << 31;
    static constexpr u32 kPaintTone = 1u << 30;
    // An occurrence's or a face's flags.
    static constexpr u8 kHidden = 1u << 0;
    static constexpr u8 kLit = 1u << 1;

    // The colours parts are lit in, at most this many at once; past them, the style's.
    static constexpr usize kLitColors = 7;

    struct Face {
        u32 occurrence;
        u32 face;
        u8 tone;  // a tone code, 0 for none given
        u8 flags; // kHidden, kLit
        u8 litColor = 0; // lit in litColors[litColor - 1], or the style's for 0
        bool operator==(const Face&) const = default;
    };

    /// Per occurrence; each empty while nothing gives it.
    std::vector<u32> paint;
    std::vector<u8> alpha; // 255 for opaque
    std::vector<u8> flags;
    std::vector<u8> litColor; // as a face's
    /// The colours lit in, RGB, in the order first given.
    std::vector<u32> litColors;
    /// By occurrence then face, one entry each.
    std::vector<Face> faces;

    bool empty() const { return paint.empty() && alpha.empty() && flags.empty() && faces.empty(); }
    /// Whether the renderer's state needs a copy: something hidden, faded or lit, or a face given.
    bool changesState() const { return !alpha.empty() || !flags.empty() || !faces.empty(); }
    bool operator==(const Applied&) const = default;
};

/// Writes what `applied` hides, fades and lights into `state`, a copy of the person's own, after
/// the kit's presentation: hidden, a part fainter than opaque ghosted (its look gives how faint),
/// lit, and the faces' tones and flags.
void apply(model::FaceState& state, const Applied& applied);

/// Every extension's appearances, by owner and id, in the order they were last set: a later one
/// wins where two give the same thing.
class Appearances {
public:
    /// Shows `appearance` for `owner`, in place of its own of the same id, after every other.
    /// Returns its report, as JSON: its id, its items, those applied, and the targets that didn't
    /// resolve against `scene`.
    std::string set(std::string owner, Appearance appearance, const scene::Scene& scene);
    /// Takes away `owner`'s appearance `id`, or all of its own for an empty id. Whether any went.
    bool clear(std::string_view owner, std::string_view id);
    void clearAll() {
        shown_.clear();
        addresses_.clear();
    }
    bool empty() const { return shown_.empty(); }
    /// The scene changed: targets resolve again, against the new one.
    void sceneChanged() { addresses_.clear(); }

    /// What they give together, against `scene`. Faces are found where their geometry is in
    /// memory.
    Applied compose(const scene::Scene& scene) const;

private:
    struct Entry {
        std::string owner;
        Appearance appearance;
    };
    Resolution resolve(const AppearanceItem::Named& named, const scene::Scene& scene) const;

    std::vector<Entry> shown_;
    // Each document's addresses, kept while the scene is.
    mutable std::vector<std::unique_ptr<Addresses>> addresses_;
};

} // namespace geo::annotate
