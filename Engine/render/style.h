// Render styles, as data. A style decides how surfaces are lit, the sheet behind the model, the
// ink, the shadow and what each kind of material looks like. After the step_viewer styles and the
// Colorfigures palette.
#pragma once

#include "base/types.h"
#include "shaders/shared/gpu_types.h"

#include <array>
#include <optional>
#include <string_view>

namespace geo::render {

enum class StyleName : u32 { Illustration, Metal, Clay, Blueprint, Technical, Studio };
inline constexpr usize kStyleCount = 6;

/// What decides a body's colour.
enum class ColorMode : u32 {
    Material, // by what each part is most likely made of, read from its name
    Parts,    // one colour per part
    Mono,     // one material throughout
    File,     // colours stored in the file
};

/// What a part is most likely made of. Each style draws a class its own way.
enum class MaterialClass : u8 {
    Copper,
    Magnet,
    Pcb,
    Epoxy,
    Insulation,
    LaminationWarm,
    LaminationCool,
    Brass,
    Rubber,
    Glass,
    DarkSteel,
    Steel,
    Aluminium,
};

/// How a body should look, before a style decides its colours.
struct Look {
    enum class Kind : u8 { Material, Cycle, Color, Neutral };
    Kind kind = Kind::Neutral;
    MaterialClass material = MaterialClass::Aluminium;
    bool byGroup = false; // a cycle by sub-assembly, rather than by part
    u32 index = 0;        // position in a cycle
    u32 color = 0;        // RGBA8, for a file colour

    bool operator==(const Look&) const = default;
};

/// The material a name suggests, if any. Keywords are matched without case, first match winning.
std::optional<MaterialClass> materialFromName(std::string_view name);

using Rgb = simd_float3; // encoded sRGB, 0 to 1, because colours composite in encoded space

/// The light around a physically lit model, fixed to the camera, in linear radiance.
struct Studio {
    Rgb sky, floor;
    Rgb key;             // a large box light above and to the right
    Rgb band;            // a bright horizon strip, which is what makes metal read as metal
    Rgb fill;            // a weaker box to the left
    float sharpness = 0; // 0 soft-edged boxes, 1 crisp ones
    std::array<float, 2> strips{}; // tall strip lights right and left
    float exposure = 1;
    float contrast = 0;        // 0 a gentle shoulder, 1 a filmic curve
    float metalDiffuse = 0.4f; // the share of diffuse light a metal keeps; polish lowers it
};

struct Style {
    StyleName name;
    std::string_view label;
    std::string_view note;
    bool physical;   // studio light with metal and roughness, rather than three flat bands
    bool colorModes; // whether colour modes change anything
    bool dark;       // a dark sheet, which the overlay and the chrome draw on in light ink
    struct {
        Rgb top, bottom;
        float vignette;
        bool grain;
        Rgb gridColor;
        float gridAlpha;
        float gridPitch; // points, or 0 for no grid
    } sheet;
    bool wobble; // the hand-drawn setting applies
    struct {
        Rgb color;
        float alpha;
        float silhouette, part, crease, highlight; // widths in points
        float fold;  // strength of a body folding in front of itself, 0 to 1
        float ghost; // width of a ghost's dashed lines, points
    } ink;
    float ao;     // ambient occlusion strength
    float capInk; // 0 hatches section caps in the part's own dark tone, 1 in ink
    struct {
        Rgb color;
        float alpha;
        float soft; // blur radius in points
        bool on;    // cast by default
    } shadow;
    float ghostAlpha;
    float ghostLineAlpha;
    Rgb hover;
    float hoverAmount;
    Rgb hideTint;
    std::array<u32, 3> selection; // texels, as for a body
    Studio studio;
    /// A style from an extension may give the colours parts take in turn, in place of the figure
    /// palette: the first `cycleCount` of these (ADR 0023, decision 2; style_data.h).
    std::array<Rgb, 12> cycle{};
    u32 cycleCount = 0;
};

const Style& styleNamed(StyleName name);

/// A body's three palette texels, RGBA8: light, mid and dark bands for flat lighting, or base
/// colour, finish (metalness and roughness) and section cap colour for studio lighting.
std::array<u32, 3> bodyTexels(const Style& style, const Look& look);
/// The palette texels of a colour an extension gives a part, RGB in the low 24 bits: as a file's
/// colour is drawn, in every style, even those that draw every body alike (ADR 0023).
std::array<u32, 3> ownTexels(const Style& style, u32 rgb);

/// One colour that stands for a body under a style, for swatches in the interface: RGBA8, red in
/// the low byte.
u32 swatch(const Style& style, const Look& look);

/// The selection's texels in a colour, as the style draws a body: its bands, or a painted finish.
std::array<u32, 3> selectionTexels(const Style& style, Rgb color);

/// Annotation tones (ADR 0020), strongest first, as annotate::Tone numbers them.
inline constexpr usize kToneCount = 6;

/// How a style draws annotation tones: each tone's three palette texels, as a body's, and the quiet
/// look the rest of the model takes while tones show, so that tones never compete with a colour
/// mode's colours.
struct ToneTable {
    std::array<std::array<u32, 3>, kToneCount> tones;
    std::array<u32, 3> quiet;
    std::array<u32, kToneCount> swatches; // one colour a tone, for marks in the interface: RGBA8
};

const ToneTable& toneTable(StyleName name);

/// How much of a part's own colour its quiet look keeps (0.15): enough to tell the parts apart,
/// too little to compete with a tone.
inline constexpr float kQuietTrace = 0.25f;

/// A part's quiet look: the style's quiet texels, `quiet`, with a trace of the part's own, `own`,
/// in its colours only; a physical style keeps the quiet finish.
std::array<u32, 3> quietTexels(const Style& style, const std::array<u32, 3>& quiet,
                               const std::array<u32, 3>& own);

/// The user's choices that, with a style, decide what a frame looks like.
struct LookSettings {
    StyleName style = StyleName::Illustration;
    ColorMode colorMode = ColorMode::Material;
    u32 ghostStyle = kGhostShell; // a GhostStyle
    bool shadow = true;
    float grain = 1.0f;  // paper tooth and print texture, 0 to 1
    float wobble = 0.0f; // hand-drawn wobble in points, 0 to 7
};

/// How a frame is rasterised, apart from the look: the display's scale, and how heavy lines are
/// against it.
struct Raster {
    float pixelsPerPoint = 2.0f;
    /// Scales the ink's widths (outlines, creases, highlights, wobble) and soft shadows, but not
    /// paper grain or the drafting grid. Below 1 for small pictures, whose lines would otherwise
    /// swamp the part: the gallery uses clamp(cell / 320 pt, 0.5, 1).
    float lineScale = 1.0f;
    /// The sheet's opacity. At 0 the background is left clear and the frame comes out with
    /// premultiplied alpha: the part, its lines and its cast shadow, to stand on another sheet.
    float sheetAlpha = 1.0f;

    bool operator==(const Raster&) const = default;
};

/// The width of each triangle's sides while they are shown, in points at full weight: thinner than
/// every style's creases. Drawn in ink at a share of the style's own (surface.metal).
inline constexpr float kTriangleLinePoints = 0.6f;

/// A tangent edge, where two of a part's surfaces meet smoothly, as CAD drawings draw them: thinner
/// than the style's creases, at this share of their width (but never under a pixel where creases
/// are wider), and lighter, at this share of their ink. A style with no creases draws none.
inline constexpr float kTangentWidthShare = 0.6f;
inline constexpr float kTangentInk = 0.55f;

/// The style's uniforms for shaders, rasterised as `raster` says.
StyleUniforms makeStyleUniforms(const Style& style, const LookSettings& settings,
                                const Raster& raster);

/// The style's uniforms at a display scale, with lines at their full weight.
inline StyleUniforms makeStyleUniforms(const Style& style, const LookSettings& settings,
                                       float pixelsPerPoint) {
    return makeStyleUniforms(style, settings, Raster{.pixelsPerPoint = pixelsPerPoint});
}

/// Whether a style's composite looks for outlines: silhouettes, part lines or folds.
inline bool drawsOutlines(const StyleUniforms& style) {
    return style.silhouette > 0.0f || style.partLine > 0.0f || style.fold > 0.0f;
}

} // namespace geo::render
