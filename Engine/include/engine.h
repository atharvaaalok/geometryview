// The GeometryView engine's public interface. This is the only header the Swift app sees.
//
// Every function here is safe to call from the main thread and never blocks: calls enqueue work for
// the engine thread, which is the single writer of all view state.
#ifndef GEOMETRYVIEW_ENGINE_H
#define GEOMETRYVIEW_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gallery.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GeoEngine GeoEngine;

typedef enum GeoPointerKind {
    GeoPointerMove = 0,
    GeoPointerDown = 1,
    GeoPointerUp = 2,
    GeoPointerScroll = 3,
    GeoPointerMagnify = 4,
    GeoPointerLeave = 5,  // the pointer left the view: nothing is hovered until it returns
    GeoPointerCancel = 6, // a press ended where the view could not see it: no click results
} GeoPointerKind;

typedef enum GeoPointerButton {
    GeoButtonNone = 0,
    GeoButtonLeft = 1,
    GeoButtonRight = 2,
    GeoButtonMiddle = 3,
} GeoPointerButton;

/// Modifier bits in pointer events and mouse bindings.
enum {
    GeoModifierShift = 1 << 0,
    GeoModifierControl = 1 << 1,
    GeoModifierOption = 1 << 2,
    GeoModifierCommand = 1 << 3,
    GeoModifierSpace = 1 << 4, // the space bar held
};

/// What a drag with a mouse button does.
typedef enum GeoGesture {
    GeoGestureNone = 0,
    GeoGestureRotate = 1,
    GeoGesturePan = 2,
    GeoGestureDolly = 3,
} GeoGesture;

/// One row of the mouse mapping. The most specific row that matches a press wins.
typedef struct GeoMouseBinding {
    uint32_t button; // a GeoPointerButton
    uint32_t modifiers;
    GeoGesture gesture;
} GeoMouseBinding;

#define GEO_MAX_MOUSE_BINDINGS 16

typedef struct GeoMouseSettings {
    GeoMouseBinding bindings[GEO_MAX_MOUSE_BINDINGS];
    uint32_t binding_count;
    bool zoom_toward_pointer; // otherwise toward the centre of the view
    bool invert_wheel;
    float zoom_speed; // 1 is the default
} GeoMouseSettings;

/// Pointer input in drawable pixels, with the origin at the top left of the viewport.
typedef struct GeoPointerEvent {
    GeoPointerKind kind;
    GeoPointerButton button;
    float x;
    float y;
    float delta; // zoom amount for scroll and magnify; positive zooms in
    uint32_t modifiers;
    double timestamp;
} GeoPointerEvent;

/// Render styles, after step_viewer's.
typedef enum GeoStyle {
    GeoStyleIllustration = 0, // flat light, ink and paper
    GeoStyleMetal = 1,        // studio light on machined parts
    GeoStyleClay = 2,         // one matte material, soft light
    GeoStyleBlueprint = 3,    // white lines on a blue sheet
    GeoStyleTechnical = 4,    // black linework on white
    GeoStyleStudio = 5,       // polished metal under studio lights, on a dark backdrop
} GeoStyle;

/// What decides each body's colour.
typedef enum GeoColorMode {
    GeoColorMaterial = 0, // by what each part is made of, read from its name
    GeoColorParts = 1,    // one colour per part
    GeoColorMono = 2,     // one material throughout
    GeoColorFile = 3,     // colours stored in the file
} GeoColorMode;

/// How ghosts are drawn.
typedef enum GeoGhostStyle {
    GeoGhostShell = 1, // a faint skin, outline kept
    GeoGhostLines = 2, // dashed edges only; a face ghosted alone keeps a faint skin
    GeoGhostBoth = 3,  // skin and dashed edges
} GeoGhostStyle;

/// Everything that decides how the model is drawn.
typedef struct GeoLook {
    GeoStyle style;
    GeoColorMode color_mode;
    GeoGhostStyle ghost_style;
    bool cast_shadow;
    float grain;  // paper grain, 0 to 1, in styles that have it
    float wobble; // hand-drawn wobble in points, 0 to 7, in styles that have it
} GeoLook;

/// The look a new engine starts with, and every app's until the person chooses another:
/// Illustration, a colour per part, shell ghosts, a shadow.
GeoLook geo_default_look(void);

/// A style from an extension (Docs/api/style-1.schema.json), drawn in place of the look's own
/// style, or none with NULL or empty text; the look's style should be its base. A style that can't
/// be read leaves the one before: geo_style_read says why first.
void geo_engine_set_style_data(GeoEngine* engine, const char* json, size_t length);

/// Whether a style casts a shadow unless asked not to. Blueprint and Technical do not.
bool geo_style_casts_shadow(GeoStyle style);

/// Whether a style draws on a dark sheet, where the interface over it reads in light ink.
bool geo_style_on_dark(GeoStyle style);

/// A style's sheet, for drawing it outside the engine, as the gallery does behind pictures drawn on
/// a clear sheet. Colours are sRGB, 0 to 1. The engine draws it as a vertical wash from top to
/// bottom; darkened by `1 - vignette * smoothstep(0.3, 1, r)`, r the distance from the middle in
/// view heights; a drafting grid of `grid_pitch` points with heavier lines every five; and, where
/// the style has grain, paper tooth toward `grain_tint`.
typedef struct GeoSheet {
    float top[3];
    float bottom[3];
    float vignette;
    float grid[3];
    float grid_alpha;
    float grid_pitch; // points, or 0 for no grid
    float grain_tint[3];
    bool grain;
    float ink[3]; // the style's lines
    bool on_dark;
} GeoSheet;

/// What the interface needs of a style from an extension, read without an engine: its base, and
/// as geo_style_on_dark, geo_style_casts_shadow and geo_style_sheet say of a built-in one.
typedef struct GeoStyleFacts {
    GeoStyle base;
    bool on_dark;
    bool casts_shadow;
    bool color_modes; // whether colour modes change anything
    bool grain;       // whether paper grain changes anything
    bool wobble;      // whether the hand-drawn setting does
    GeoSheet sheet;
} GeoStyleFacts;

/// Reads a style from an extension. Returns false, with why in `error` (up to `error_length`
/// bytes, ended with a zero), if it isn't one.
bool geo_style_read(const char* json, size_t length, GeoStyleFacts* facts, char* error,
                    size_t error_length);

GeoSheet geo_style_sheet(GeoStyle style);

/// Actions the app can invoke. Keys reach these through a table the settings UI can edit.
typedef enum GeoAction {
    GeoActionFit = 0,
    GeoActionClearSelection = 1,
    GeoActionToggleProjection = 2,
    GeoActionShowAll = 3,
    GeoActionUnghostAll = 4,
    GeoActionIsolate = 5,
    GeoActionHideSelection = 6,
    GeoActionGhostSelection = 7,
    GeoActionUndo = 8,
    GeoActionRedo = 9,
    GeoActionViewFront = 10,
    GeoActionViewBack = 11,
    GeoActionViewLeft = 12,
    GeoActionViewRight = 13,
    GeoActionViewTop = 14,
    GeoActionViewBottom = 15,
    GeoActionViewIso = 16,
    GeoActionFitSelection = 17,
    GeoActionToggleSeeThrough = 18, // fade the outer shell to see the mechanism inside
    GeoActionLeaveFocus = 19,       // leave a focused annotation item, as geo_engine_focus does
    GeoActionNextItem = 20,         // focus the next annotation item, as geo_engine_focus_step
    GeoActionPreviousItem = 21,
    GeoActionNextPlacement = 22, // frame the focused item's next place: one it gives, else a part's
                                 // placement
    GeoActionPreviousPlacement = 23,
} GeoAction;

/// What a click picks: one face, a whole body, or everything in its part.
typedef enum GeoSelectionMode {
    GeoSelectFaces = 0,
    GeoSelectBodies = 1,
    GeoSelectParts = 2,
    // Single triangles of a mesh file (ADR 0021): offered only while one is open.
    GeoSelectTriangles = 3,
} GeoSelectionMode;

/// What a click does, while a key is held: select, hide, or ghost (clicking a ghost restores it).
typedef enum GeoTool {
    GeoToolSelect = 0,
    GeoToolHide = 1,
    GeoToolGhost = 2,
} GeoTool;

typedef enum GeoEventKind {
    GeoEventLoading = 0,          // message: the file's name
    GeoEventSceneReady = 1,       // every document has finished importing
    GeoEventFailed = 2,           // message: why, in a sentence a person can read
    GeoEventProgress = 3,         // done and total, in units only the ratio of which matters
    GeoEventModelReady = 4,       // a document's tree can be read with geo_engine_copy_model
    GeoEventSelectionChanged = 5, // node: the tree row to reveal, or GEO_NO_NODE
    GeoEventHoverChanged = 6, // node: the part under the pointer, or GEO_NO_NODE; done: the face
    GeoEventLooksChanged = 7, // swatch colours changed: read them again with geo_engine_swatch
    // What is hidden or ghosted changed: read rows again with geo_engine_node_state. done: bodies
    // with anything hidden; total: bodies with anything ghosted.
    GeoEventVisibilityChanged = 8,
    // message: an annotation layer's report, as JSON (Docs/api/annotations-1.md, "The report")
    GeoEventAnnotations = 9,
    // message: the annotation item focused, as JSON {"layer": id, "item": id}, or empty once the
    // focus is left; once its placements are stepped through, with "placement" (from 1) and
    // "placements", their count
    GeoEventFocusChanged = 10,
    // message: the annotation layers shown and their items, as JSON {"layers": [{"id", "title",
    // "shown", "resolved", "items": [{"id", "title", "tone", "problem"}]}]}, for a list of them;
    // after any layer is set, cleared, shown or hidden, or resolves
    GeoEventAnnotationLayers = 11,
    // The detail card's content changed, or there is none once nothing is focused: read it with
    // geo_engine_detail. Only once geo_engine_set_detail has given the card a width.
    GeoEventDetailChanged = 12,
    // The answer to geo_engine_ask: done, the ask's number; total, the GeoQuestion; message, JSON.
    GeoEventAnswer = 13,
    // With GeoReportCamera: the camera moved, at most once a frame; message, as GeoAskCamera's
    // answer.
    GeoEventCameraMoved = 14,
    // With GeoReportPicks: the person clicked in the view; message, as GeoAskPick's answer.
    GeoEventPicked = 15,
    // Programs' commands and panels were read: message, the report (annotate/programs.h).
    GeoEventPrograms = 16,
    // The Programs view changed, or is empty: read it with geo_engine_programs. Only once
    // geo_engine_set_programs_width has given it a width.
    GeoEventProgramsChanged = 17,
    // The person used a program's command or control: message, what to tell the program,
    // {client, command, panel, value}.
    GeoEventProgramCommand = 18,
    // In triangle mode, the triangle under the pointer or those selected changed: read them with
    // geo_engine_triangle. done: how many are selected; total: 1 while one is under the pointer.
    GeoEventTrianglesChanged = 19,
    // message: a drawing's or an appearance's report, as JSON (Docs/api/protocol-2.md); done: the
    // request number geo_engine_set_drawing or geo_engine_set_appearance was given. With done 0,
    // {"cleared": true}: every drawing and appearance went, as everything closed.
    GeoEventDrawing = 20,
    // A hook point programs answer (geo_engine_set_hooks) asks what to do: done, the ask's
    // number, answered with geo_engine_answer_hook; total, the GeoHook; message, what is under the
    // pointer as JSON, as GeoAskPick answers it, a click's with "shift": true where extended,
    // and, with scopes given (geo_engine_set_hook_scopes), "for": the owners to ask, in order.
    GeoEventHookAsk = 21,
    // With GeoReportPointer: the person pressed, moved or released the pointer in the view, a move
    // at most once a frame; message, JSON {"kind": "down", "move" or "up", "x", "y" (points),
    // "button" (down and up), "buttons" held, "modifiers", "under": what hover found there, as
    // GeoEventHookAsk's, a drawing's item with its "owner"} (Docs/api/protocol-2.md, "Events").
    GeoEventPointer = 22,
    // With GeoReportKeys: a key nothing took, neither the host nor a program's command
    // (geo_engine_program_key); message, JSON {"key", "modifiers"}.
    GeoEventKey = 23,
} GeoEventKind;

#define GEO_NO_NODE UINT32_MAX

typedef struct GeoEvent {
    GeoEventKind kind;
    uint32_t document;
    uint32_t node;
    uint32_t done;
    uint32_t total;
    const char* message; // valid only during the callback
} GeoEvent;

/// Called on the engine thread.
typedef void (*GeoEventCallback)(void* context, const GeoEvent* event);

typedef struct GeoEngineDescriptor {
    const char* shader_library_path;
    // The importer's path, or `xpc:<service>/<name>` for one an XPC service starts.
    const char* import_helper_path;
    const char* cache_directory;
    GeoEventCallback event_callback;
    void* event_context;
} GeoEngineDescriptor;

/// What is selected, for the selection card.
typedef struct GeoSelectionSummary {
    uint32_t occurrences; // bodies with anything selected
    uint32_t faces;       // faces selected, counting every face of a whole body
    uint32_t document;    // the tree row the selection belongs to, if node is not GEO_NO_NODE
    uint32_t node;
    uint32_t mode; // a GeoSelectionMode
    uint32_t triangles; // in triangle mode, triangles selected
    bool meshes;        // a mesh file is open, so triangle mode is offered
} GeoSelectionSummary;

GeoSelectionSummary geo_engine_selection(GeoEngine* engine);

/// A triangle's number in its file when the cache does not say it.
#define GEO_NO_TRIANGLE 0xFFFFFFFFu
/// geo_engine_triangle's index for the triangle under the pointer.
#define GEO_HOVERED_TRIANGLE 0xFFFFFFFFu

/// A triangle of a mesh file, in triangle mode (ADR 0021).
typedef struct GeoTriangleInfo {
    uint32_t document;
    uint32_t node;        // the body's tree row
    uint32_t number;      // its facet's number in the file, from 0, or GEO_NO_TRIANGLE
    bool exact;           // the corners are the file's own numbers, not as drawn
    double corners[3][3]; // in the model's units, placed as shown, in the file's order
    double normal[3];     // unit, from the corners' order: a file's own normals are not trusted
    double area;
} GeoTriangleInfo;

/// The selected triangle at `index`, in the order clicked, or with GEO_HOVERED_TRIANGLE the one
/// under the pointer. Returns false if there is none.
bool geo_engine_triangle(GeoEngine* engine, uint32_t index, GeoTriangleInfo* out);

/// Counters for the debug overlay and for tests.
typedef struct GeoEngineStats {
    uint64_t frames_rendered;
    double last_frame_seconds;
    uint64_t last_frame_allocations; // counted only when GEOMETRYVIEW_ALLOCS is set
    uint64_t last_frame_own_allocations; // of those, our code's, not Metal's or Core Animation's
    uint32_t hovered_id;             // 0 when nothing is under the pointer
    uint32_t selected_count;         // occurrences with anything selected
    uint32_t hidden_count;           // occurrences with anything hidden
    double gpu_frame_seconds;        // mean GPU time per frame, measured only when tracing
    double gpu_frame_p99_seconds;    // the 99th percentile of the latest frames, likewise
} GeoEngineStats;

/// Returns the engine version as a static string.
const char* geo_engine_version(void);

typedef enum GeoCitationFormat {
    GeoCitationText = 0,   // a line of text, in APA's style
    GeoCitationBibTeX = 1, // a BibTeX entry with this version
} GeoCitationFormat;

/// How to cite GeometryView, as a static string: the same as the repository's CITATION.cff.
const char* geo_citation(GeoCitationFormat format);

/// A PNG's bytes, made by the engine.
typedef struct GeoPng {
    uint8_t* bytes;
    size_t size;
} GeoPng;

/// A picture to save or share, tagged with what made it: PNG text naming GeometryView and this
/// version (Software), and where it is and how to cite it (Comment). False, leaving `out` empty,
/// if `png` is not a PNG. Free `out` with geo_png_free.
bool geo_tag_picture(const uint8_t* png, size_t size, GeoPng* out);

void geo_png_free(GeoPng* png);

/// Creates the engine and starts its thread. Returns null if the GPU is unsupported or the shader
/// library cannot be loaded.
GeoEngine* geo_engine_create(const GeoEngineDescriptor* descriptor);
void geo_engine_destroy(GeoEngine* engine);

/// Hands the engine a CAMetalLayer. The caller configures its size; the engine retains it.
void geo_engine_attach_layer(GeoEngine* engine, void* metal_layer);

/// Notifies the engine that the viewport changed size, in drawable pixels.
void geo_engine_resize(GeoEngine* engine, uint32_t width, uint32_t height, float scale);

/// Posts pointer input. Never blocks; input is dropped only if the queue is full.
void geo_engine_post_pointer(GeoEngine* engine, const GeoPointerEvent* event);

/// Opens a file, replacing what is shown. Progress arrives through the event callback.
void geo_engine_open_file(GeoEngine* engine, const char* path);

/// Opens a file alongside what is shown, as another document.
void geo_engine_add_file(GeoEngine* engine, const char* path);

/// Closes everything shown, stopping its imports, and draws the empty view.
void geo_engine_close(GeoEngine* engine);

/// Shows an annotation layer: `length` bytes of a geometryview.annotations/1 document
/// (Docs/api/annotations-1.md). It goes on the open file its model names, else the first, and
/// replaces a layer with the same id. Its report arrives as GeoEventAnnotations: at once if the
/// document is refused, else once the file has finished opening. Layers last until the files they
/// are on close.
void geo_engine_set_annotations(GeoEngine* engine, const char* text, size_t length);

/// Takes away the annotation layer `id`, or every layer if `id` is NULL or empty.
void geo_engine_clear_annotations(GeoEngine* engine, const char* id);

/// Shows an extension's drawing (ADR 0023; Docs/api/protocol-2.md, "Drawing"): `length` bytes of
/// draw.set's params, {id, look, items}, at `text`. It is `owner`'s, and replaces its drawing with
/// the same id. Lines, points and text, each with its own look or the style's, drawn after the
/// annotation layers', with none of their focus. Its report arrives as GeoEventDrawing, with
/// `request` as its done, so several in flight can be told apart. Drawings last until cleared:
/// those with a frame follow the files open, and draw nothing while it names nothing.
void geo_engine_set_drawing(GeoEngine* engine, const char* owner, uint32_t request,
                            const char* text, size_t length);

/// Takes away `owner`'s drawing `id`, or every drawing of `owner`'s if `id` is NULL or empty.
void geo_engine_clear_drawings(GeoEngine* engine, const char* owner, const char* id);

/// Shows an extension's appearance (ADR 0023; Docs/api/protocol-2.md, "Appearance"): `length`
/// bytes of appearance.set's params, {id, items}, at `text`, each item giving the parts or faces it
/// names a colour or a tone, an opacity, hidden or lit. It is `owner`'s, replaces its own with the
/// same id, and wins where an earlier one gives the same thing. Over the person's state and the
/// annotation layers' tones, never written into them. Its report arrives as GeoEventDrawing, with
/// `request` as its done. Appearances last until cleared, or everything closes.
void geo_engine_set_appearance(GeoEngine* engine, const char* owner, uint32_t request,
                               const char* text, size_t length);

/// Takes away `owner`'s appearance `id`, or every one of `owner`'s if `id` is NULL or empty.
void geo_engine_clear_appearances(GeoEngine* engine, const char* owner, const char* id);

/// How a focused annotation item shows the parts it doesn't name.
typedef enum GeoFocusContext {
    GeoFocusQuiet = 0, // in the style's quiet look
    GeoFocusGlass = 1, // as ghosts
    GeoFocusHidden = 2,
} GeoFocusContext;

/// Focuses item `item` of the annotation layer `layer`: frames it, from its direction if it has
/// one, cuts its section if it has one, and shows what it names in its tones and the rest in the
/// context. Parts it names that were hidden show, unless the item says otherwise. `item` NULL or
/// empty leaves the focus, which brings back the camera and section there were before it.
/// Announced by GeoEventFocusChanged; your hide, ghost, selection and undo are never changed.
void geo_engine_focus(GeoEngine* engine, const char* layer, const char* item);

/// The item whose row in the Annotations list is under the pointer, as the pointer over its pin,
/// label, marks or meshes in the view says it (0.10). While nothing is focused, the item hovered
/// shows as its focus would, without the view moving. `item` NULL or empty: none. Announced by
/// GeoEventHoverChanged, its message {layer, item} as JSON.
void geo_engine_hover_item(GeoEngine* engine, const char* layer, const char* item);

/// Focuses the next item (`step` 1) or the one before (-1), through the shown layers in order,
/// from the first or the last when none is focused.
void geo_engine_focus_step(GeoEngine* engine, int32_t step);

/// Frames the focused item's place `place`, from 1: each place it gives, in order, else each
/// placement of a part it names, in tree order, as GeoActionNextPlacement steps through them. 0
/// frames the item as a whole. Announced by GeoEventFocusChanged with `place`, `places`, and the
/// place's `title` if it gives one, even where it has no such place.
void geo_engine_focus_place(GeoEngine* engine, uint32_t place);

/// How a focused item shows what it doesn't name. Quiet unless set.
void geo_engine_set_focus_context(GeoEngine* engine, GeoFocusContext context);

/// The detail card's content width in points, and what the card covers while an item is focused,
/// in points from each edge: the focused item is framed and labelled clear of it. With a width the
/// focused item's card is laid out whenever it changes, announced by GeoEventDetailChanged; 0, as
/// at first, lays nothing out.
void geo_engine_set_detail(GeoEngine* engine, float width, float left, float top, float right,
                           float bottom);

/// Folds the detail card to its head, or opens it whole (0.17): its tone, layer, place among the
/// items and title, with its fold control (GeoTargetDetail 1) at its first line's end, which the
/// app answers by calling this. Kept as the focus moves from item to item, a program's card
/// included; open at first. Give what the folded card covers with geo_engine_set_detail.
void geo_engine_set_detail_folded(GeoEngine* engine, bool folded);

/// A panel's content as display-list items (gallery.h), in points from the panel's top left.
typedef struct GeoPanel {
    const GeoGalleryItem* items;
    uint32_t count;
    const char* text; // the items' text, UTF-8, each at its item's `text`, `text_length`
    uint32_t text_length;
    float height;
} GeoPanel;

/// The focused item's detail card, as last laid out: its tone, layer and place among the items,
/// title, body, and what it tones. False while nothing is focused. What it points to stays until
/// the next call.
bool geo_engine_detail(GeoEngine* engine, GeoPanel* panel);

/// The focused item's facts as the detail card's Copy (GeoTargetDetail 0) puts them on the
/// clipboard (0.10): a line each, its key, a tab and its value. Empty without any. What it points
/// to stays until the next call.
const char* geo_engine_detail_facts(GeoEngine* engine);

/// Shows or hides the annotation layer `id`. Hidden, it tones nothing and its items can't be
/// focused; it keeps its place and its report. Announced by GeoEventAnnotationLayers.
void geo_engine_show_annotations(GeoEngine* engine, const char* id, bool shown);

/// The colour a style marks an annotation tone with in the interface, as its parts are toned:
/// RGBA8 with red in the low byte. Tones are numbered strongest first: critical, caution, accent,
/// note, partner, reference.
uint32_t geo_tone_swatch(GeoStyle style, uint32_t tone);

// ---- For programs that drive the viewer (Docs/api/protocol-1.md) ----

/// What geo_engine_ask can be asked. Each answer is JSON, in millimetres in the files' frame and
/// in points from the view's top left:
/// - GeoAskCamera: {"eye", "target", "up": [x, y, z], "projection": "orthographic" or
///   "perspective", "height" (the view's height at the target), "fov" (degrees), "viewport":
///   {"width", "height"}, "clear": {"left", "top", "right", "bottom"}}, the clear area being what
///   the cards leave.
/// - GeoAskPick, at (x, y): {} for nothing; for a part, {"document", "node" (the body), "part",
///   "face" (its index in the body), "point": [x, y, z]}; for an annotation's mark, pin, label or
///   mesh, {"layer", "item"}.
/// - GeoAskSelection, the first x entries: {"count", "selected": [{"document", "node" (the body),
///   "face" (only where a face is selected on its own)}]}.
/// - GeoAskFiles: {"files": [{"document", "name", "path", "bytes", "hash" (32 hex digits, the
///   cache's XXH3-128 of the file's contents)}]}, each that has finished opening.
/// - GeoAskScene: {"faces", "triangles", "min": [x, y, z], "max": [x, y, z]}, of everything open;
///   the box is all zeros while nothing is.
/// - GeoAskQuery is never asked here: it is the question geo_engine_query's answers give.
typedef enum GeoQuestion {
    GeoAskCamera = 0,
    GeoAskPick = 1,
    GeoAskSelection = 2,
    GeoAskFiles = 3,
    GeoAskScene = 4,
    GeoAskQuery = 5,
} GeoQuestion;

/// Asks a question, answered by GeoEventAnswer with `ask` as its done. A pick waits for the frame
/// that shows what is at its point, if it must.
void geo_engine_ask(GeoEngine* engine, uint32_t ask, GeoQuestion question, double x, double y);

/// A geometry query (ADR 0023, X10; Docs/api/protocol-2.md, "Scene"): `method` is scene.box,
/// scene.faces, scene.mesh, scene.distance or scene.at, and `params` its params, JSON of `length`
/// bytes. Answered by GeoEventAnswer with `ask` as its done and GeoAskQuery as its total: the
/// result, or {"error": {"code", "message"}} with the protocol's code. What it needs of a cache
/// file that is not in memory is read first, through the host; a pick, at the frame that shows it.
void geo_engine_query(GeoEngine* engine, uint32_t ask, const char* method, const char* params,
                      size_t length);

/// Reports made as things happen, which cost nothing until asked for.
typedef enum GeoReport {
    GeoReportCamera = 1,  // GeoEventCameraMoved
    GeoReportPicks = 2,   // GeoEventPicked
    GeoReportPointer = 4, // GeoEventPointer
    GeoReportKeys = 8,    // GeoEventKey
} GeoReport;

/// Which reports are made, as GeoReport bits; none, as at first, makes none.
void geo_engine_set_reports(GeoEngine* engine, uint32_t reports);

// ---- Hooks: programs that replace what hover and a click do (ADR 0023, decision 3) -------------

/// The hook points a program answers in place of the viewer's own default.
typedef enum GeoHook {
    GeoHookHover = 1, // what the pointer lights; asked as what is under it changes
    GeoHookClick = 2, // what a click selects
    GeoHookCard = 4,  // the detail card: asked as the selection or the focus changes
} GeoHook;

/// Which hook points programs answer, as GeoHook bits; none, as at first, answers none. Each is
/// asked with GeoEventHookAsk. Hover waits 50 ms for its answer and a click or the card 200 ms,
/// then does what it does without one; a hover or card answer that comes late still shows, if
/// what it was asked about is still so.
void geo_engine_set_hooks(GeoEngine* engine, uint32_t hooks);

/// `owner`'s answer to the hook ask `ask`, `length` bytes of JSON at `text` (Docs/api/
/// protocol-2.md, "Hooks"): {"show": [appearance items]} for hover, {"select": [targets]} for a
/// click, {"rows": [panel rows], "title", "program"} for the card, {"default": true} for what the
/// viewer does without the hook, {} for nothing.
void geo_engine_answer_hook(GeoEngine* engine, const char* owner, uint32_t ask, const char* text,
                            size_t length);

/// Whom each hook point is asked of, by what is under the pointer: `length` bytes of JSON, a list
/// of {owner, points, scope: "all" or "own", faces, targets} (Docs/api/protocol-2.md, "Hooks").
/// Hover and a click are asked only over what some scope takes in, a session's own drawings'
/// items and layers' items and its targets' parts for "own", and the ask's message says whose
/// ("for"). Until this is given, every point is asked of everything.
void geo_engine_set_hook_scopes(GeoEngine* engine, const char* json, size_t length);

// ---- What programs declare for the person to use (ADR 0020, decision 12) -----------------------

/// Every connected program's commands and panels, as the launcher sends them: JSON,
/// `[{client, name, version, commands, panels}]` (Docs/api/protocol-1.md). Answered by
/// GeoEventPrograms, with which keys were granted. Draws no frame.
void geo_engine_set_programs(GeoEngine* engine, const char* json, size_t length);
/// The app's own keys, space-separated ("f shift+f h"), which no program's command may take.
void geo_engine_set_taken_keys(GeoEngine* engine, const char* keys);
/// The Programs view's content width in points; 0, as at first, lays nothing out.
void geo_engine_set_programs_width(GeoEngine* engine, float width);
/// The Programs view as last laid out: every program's commands and panels, its controls targets
/// of kind GeoTargetProgram. False while no program declares anything. What it points to stays
/// until the next call.
bool geo_engine_programs(GeoEngine* engine, GeoPanel* panel);
/// The person used the control an item of the Programs view targets: GeoEventProgramCommand.
void geo_engine_use_program(GeoEngine* engine, uint32_t target);
/// A key the app's own shortcuts didn't take, as "m" or "shift+m": the command granted it, if any,
/// is used (GeoEventProgramCommand).
void geo_engine_program_key(GeoEngine* engine, const char* key);

/// A camera, in millimetres in the files' frame. Setting it, `fields` says which are given
/// (GeoCameraField bits); the rest stay as they are.
typedef struct GeoCamera {
    double eye[3];
    double target[3];
    double up[3];
    double height;      // orthographic: the view's height at the target
    double fov_degrees; // perspective: the vertical field of view
    uint32_t perspective;
    uint32_t fields;
} GeoCamera;

typedef enum GeoCameraField {
    GeoCameraEye = 1,
    GeoCameraTarget = 2,
    GeoCameraUp = 4,
    GeoCameraHeight = 8,
    GeoCameraFov = 16,
    GeoCameraProjection = 32,
} GeoCameraField;

/// Moves the camera, flying there if `fly`, as the view cube does.
void geo_engine_set_camera(GeoEngine* engine, const GeoCamera* camera, bool fly);

/// Frames a box, in millimetres, in the clear area: looking from `from` (a direction from the box
/// toward the eye) if it is not NULL, else as the camera looks now. With `turn`, the view turns
/// about the box from then on, and the first such framing keeps the view it left for
/// geo_engine_camera_back.
void geo_engine_frame_box(GeoEngine* engine, const double min[3], const double max[3],
                          const double* from, bool fly, bool turn);

/// Goes back to the view the first framing with `turn` left, if one is kept, flying there if
/// `fly`, and turns about everything shown again (protocol-2.md, camera.back).
void geo_engine_camera_back(GeoEngine* engine, bool fly);

/// A session's say in what the view shows (Docs/api/protocol-2.md, "Views" and "Focus and
/// hover"): `method` is "views.set", "views.clear", "draw.focus" or "draw.hover", with `length`
/// bytes of its params as JSON, or "clear" to take away all of `owner`'s. The kit's own focus and
/// detail view come first. Checked by the hub; anything else is ignored.
void geo_engine_present(GeoEngine* engine, const char* owner, const char* method, const char* json,
                        size_t length);

void geo_engine_perform(GeoEngine* engine, GeoAction action);

void geo_engine_set_selection_mode(GeoEngine* engine, GeoSelectionMode mode);

/// Sets the tool clicks use, while its key is held. Release it with GeoToolSelect.
void geo_engine_set_tool(GeoEngine* engine, GeoTool tool);

/// Changes how the model is drawn.
void geo_engine_set_look(GeoEngine* engine, const GeoLook* look);

/// Inks each triangle's sides, or stops, to show how the surfaces are tessellated: a mesh file's
/// own triangles, or those a STEP file's faces were drawn with. Off in a new engine.
void geo_engine_set_triangles(GeoEngine* engine, bool shown);

/// The mouse mapping a new engine starts with: left rotates, middle pans, right dollies, and Shift
/// or Space with left pans; the wheel zooms toward the pointer.
GeoMouseSettings geo_default_mouse_settings(void);

void geo_engine_set_mouse(GeoEngine* engine, const GeoMouseSettings* settings);

/// Section cuts along the model's axes. Each cut removes everything past a plane across one axis.
typedef struct GeoSection {
    bool enabled[3];   // cuts across x, y and z
    float position[3]; // where, from 0 to 1 across the model's bounds
    bool flip[3];      // remove the low side rather than the high side
} GeoSection;

void geo_engine_set_section(GeoEngine* engine, const GeoSection* section);

/// A cut through the model, in millimetres in the files' frame: removes the side `normal` points
/// to.
typedef struct GeoPlane {
    double point[3];
    double normal[3];
} GeoPlane;

/// Cuts the model with up to six planes at any angle, in place of the section's axis cuts, until
/// geo_engine_set_section sets those again. Planes past six, or with a zero normal, are left out;
/// none removes the section.
void geo_engine_set_section_planes(GeoEngine* engine, const GeoPlane* planes, uint32_t count);

/// Selects everything under a tree node. With `extend` the node toggles instead.
void geo_engine_select_node(GeoEngine* engine, uint32_t document, uint32_t node, bool extend);

/// Lights up everything under a tree node, as hover does. GEO_NO_NODE clears it.
void geo_engine_hover_node(GeoEngine* engine, uint32_t document, uint32_t node);

/// What a tree row's buttons do to everything under it. Each is one step to undo.
typedef enum GeoNodeAction {
    GeoNodeHide = 0,
    GeoNodeShow = 1, // faces hidden one by one included
    GeoNodeGhost = 2,
    GeoNodeUnghost = 3,
    GeoNodeIsolate = 4, // show only this, framed, as Isolate does for the selection
} GeoNodeAction;

void geo_engine_node_action(GeoEngine* engine, uint32_t document, uint32_t node,
                            GeoNodeAction action);

/// What lies under a tree node.
typedef enum GeoNodeState {
    GeoNodeShown = 0,
    GeoNodeHidden = 1,  // every body wholly hidden
    GeoNodeGhosted = 2, // every body wholly ghosted
    GeoNodeMixed = 3,   // some of it hidden or ghosted
} GeoNodeState;

/// Callable from any thread. GeoEventVisibilityChanged says when states change.
GeoNodeState geo_engine_node_state(GeoEngine* engine, uint32_t document, uint32_t node);

// A document's assembly tree, readable from any thread. It holds the file's mapping, so it stays
// valid after the document closes, until released.

typedef struct GeoModel GeoModel;

typedef enum GeoNodeKind {
    GeoNodeAssembly = 0,
    GeoNodePart = 1,
    GeoNodeBody = 2,
} GeoNodeKind;

/// One tree row. Rows are depth-first, so a node's subtree is [index, subtree_end).
typedef struct GeoNode {
    uint32_t parent; // GEO_NO_NODE for a root
    uint32_t subtree_end;
    uint32_t first_occurrence;
    uint32_t occurrence_end;
    uint32_t name_offset;
    uint32_t name_length;
    uint32_t kind; // a GeoNodeKind
    /// The file's id for what placed this node, or 0 if the file has none: in STEP, a root's
    /// product definition, a component's assembly usage, or a body's solid or mapped item. The
    /// ids from a root to a node are its address (Docs/api/annotations-1.md).
    uint32_t source_id;
} GeoNode;

/// Returns null if the document has no model yet.
GeoModel* geo_engine_copy_model(GeoEngine* engine, uint32_t document);
void geo_model_release(GeoModel* model);

uint32_t geo_model_node_count(const GeoModel* model);
const GeoNode* geo_model_nodes(const GeoModel* model);
/// Names are UTF-8, addressed by each node's name_offset and name_length.
const char* geo_model_names(const GeoModel* model);

/// Finds nodes whose names contain `query`, ignoring ASCII case, in tree order. Writes up to
/// `capacity` indices to `results` and returns how many matched in all.
uint32_t geo_model_search(GeoModel* model, const char* query, uint32_t* results, uint32_t capacity);

/// The colour standing for an occurrence under the current look, for swatches: RGBA8 with red in
/// the low byte, or 0 before its look is known. `occurrence` counts within the document, as a
/// node's first_occurrence does. Callable from any thread.
uint32_t geo_engine_swatch(GeoEngine* engine, uint32_t document, uint32_t occurrence);

/// Requests a redraw, for changes that do not arrive as input.
void geo_engine_request_frame(GeoEngine* engine);

/// Something covers the whole view, as the gallery does: no frames are drawn until it is
/// uncovered, when one is, with whatever changed meanwhile.
void geo_engine_set_covered(GeoEngine* engine, bool covered);

GeoEngineStats geo_engine_stats(const GeoEngine* engine);

/// Tells the engine which edges of the view the interface covers, in points, so framing keeps the
/// model in the part left clear.
void geo_engine_set_view_insets(GeoEngine* engine, float left, float top, float right,
                                float bottom);

/// Whether the view cube and scale bar are drawn; they are unless this turns them off, as the app's
/// `--plain` does for pictures.
void geo_engine_set_overlay_shown(GeoEngine* engine, bool shown);

/// Writes the current view, as drawn, to a PNG at `path`, on the engine thread. The file appears
/// once it is complete.
void geo_engine_write_snapshot(GeoEngine* engine, const char* path);

/// Writes the current view as a picture to share: as drawn, but without the view cube and scale
/// bar. A PNG at `path`, written on the engine thread, which appears once it is complete.
void geo_engine_write_picture(GeoEngine* engine, const char* path);

/// Prints input-to-present latency to stderr when GEOMETRYVIEW_LATENCY is set.
void geo_engine_report_latency(GeoEngine* engine);

/// Prints current and peak memory footprint to stderr when GEOMETRYVIEW_TRACE is set.
void geo_trace_memory(const char* label);

/// What a picture measures of its labels (`gcli annotate-check`, Docs/EXTENDING.md).
typedef enum GeoLayoutCheck {
    GeoLayoutCheckNone = 0,
    GeoLayoutCheckLayout = 1, // the picture's own layout
    // And the labels laid out as the live view lays them out while it turns round its target, a
    // degree a frame: how often each moves, and whether any goes back and forth.
    GeoLayoutCheckSteadiness = 2,
} GeoLayoutCheck;

/// How to render a cache file headlessly. Start from geo_default_render_options, since fields are
/// added over time.
typedef struct GeoRenderOptions {
    uint32_t width, height; // pixels
    double azimuth_degrees; // the view direction
    double elevation_degrees;
    bool perspective;
    bool overlay; // the view cube and scale bar
    GeoLook look;
    GeoSection section;
    // Comma-separated part names: only parts whose names contain one of them, ignoring ASCII case,
    // are drawn, and the view frames them. Null draws everything.
    const char* isolate;
    float pixels_per_point; // the display scale lines, grain and the overlay are drawn for: 2
    float line_scale;       // the weight of lines against it: 1, less for small pictures
    // Where a file's colours start in the cycle of part colours (0 mustard, 1 mint, 2 tomato,
    // 3 blush, ...), or -1 to start at the first.
    int32_t first_color;
    // Leaves the background clear: the part, its lines and its shadow, with premultiplied alpha.
    bool transparent;
    // A fixed scale for an orthographic view, in model units per pixel, so pictures of different
    // files compare; 0 frames the file to fit.
    double world_per_pixel;
    // Draws at this many times the size and pixels a point, then averages each square of pixels:
    // the same picture, its outlines and shadow edges smooth (the thumbnailer only; 1 or 0 for
    // none, at most 4).
    uint32_t supersample;
    // Inks each triangle's sides, to show how the surfaces are tessellated.
    bool triangles;
    // An annotation layer to show over the look: `annotations_length` bytes of a
    // geometryview.annotations/1 document (Docs/api/annotations-1.md), or null for none.
    const char* annotations;
    size_t annotations_length;
    // An item of that layer to focus, by its id, or null for none. The picture is framed as a focus
    // frames the view: the item's frame, else what it names, from the item's direction if it gives
    // one, else from the azimuth and elevation above. It is cut by the item's section, unless
    // `section` or `section_planes` set one, and shows the rest in `focus_context`.
    const char* focus;
    GeoFocusContext focus_context;
    // The focused item's place to frame, from 1, as geo_engine_focus_place takes it: one it gives,
    // with its frame, direction, section and tones, else a placement of a part it names, from the
    // azimuth and elevation. 0 frames the item whole.
    uint32_t focus_place;
    // Up to six planes that cut the model, as geo_engine_set_section_planes takes them. They
    // replace `section`'s cuts. Null, or a count of 0, for none.
    const GeoPlane* section_planes;
    uint32_t section_plane_count;
    // Packs the annotation layer's meshes, as an import packs a file: given `size` bytes of a mesh
    // request (Import/format/mesh_request.h), returns a descriptor the engine reads the packed
    // cache file from and closes, or -1. Null leaves meshes undrawn, and the report gives each
    // `unsupported`.
    int (*pack_meshes)(const uint8_t* request, size_t size, void* context);
    void* pack_meshes_context;
    // Measures the labels in the picture, the annotation layer's and the drawings'
    // (GeoThumbnail.layout_report): what overlaps, leaves the clear area or crosses, the focus's
    // place, and, asked for, how steadily the labels hold while the view turns round once.
    GeoLayoutCheck check_layout;
    // Drawings to show over the look and the layer (ADR 0023; Docs/api/protocol-2.md, "Drawing"):
    // `drawings_length` bytes of a JSON list of draw.set params, or null for none.
    const char* drawings;
    size_t drawings_length;
    // `appearances_length` bytes of a JSON list of appearance.set params, or null for none.
    const char* appearances;
    size_t appearances_length;
    // A style from an extension (Docs/api/style-1.schema.json), drawn in place of the look's own
    // style as geo_engine_set_style_data draws it, the look's style its base: `style_data_length`
    // bytes, or null for none. One that can't be read fails the picture, saying why.
    const char* style_data;
    size_t style_data_length;
} GeoRenderOptions;

/// The options gcli render starts from: 1600 by 1000 pixels at 2 per point, from the front right
/// and above, framed to fit, with the overlay and the default look on an opaque sheet.
GeoRenderOptions geo_default_render_options(void);

/// Renders a cache file to a PNG, framed to fit, for tests and `gcli render`. Returns false and
/// prints why on failure, including when nothing matches `isolate`.
bool geo_render_blob_to_png(const char* shader_library_path, const char* blob_path,
                            const char* png_path, const GeoRenderOptions* options);

/// Renders cache files to pictures with one renderer kept for all of them, for the gallery: far
/// cheaper per picture than geo_render_blob_to_png, which sets a renderer up for each. Holds at
/// most the last file it drew. Use from one thread at a time.
typedef struct GeoThumbnailer GeoThumbnailer;

/// A rendered picture.
typedef struct GeoThumbnail {
    uint8_t* bgra; // BGRA pixels, premultiplied when drawn on a clear sheet
    uint32_t width, height;
    bool premultiplied;
    double world_per_pixel; // the scale drawn at, model units per pixel
    // The pixels holding the part itself, as x, y, width and height: without its cast shadow or
    // the outer half of its outline, so pictures stand on a baseline by it. Zero if none.
    uint32_t part_rect[4];
    // Every pixel drawn, the shadow included; the whole frame on an opaque sheet.
    uint32_t ink_rect[4];
    // The report on the annotation layer shown, as JSON (Docs/api/annotations-1.md), or null if
    // none was asked for.
    char* annotation_report;
    // What GeoRenderOptions.check_layout measured, as JSON (Docs/EXTENDING.md), or null.
    char* layout_report;
    // The drawings' reports, as a JSON list of what draw.set answers for each (protocol-2.md, "The
    // report"), or null if none were given.
    char* drawing_report;
} GeoThumbnail;

/// Returns null if the device cannot run the renderer, printing why.
GeoThumbnailer* geo_thumbnailer_create(const char* shader_library_path);

/// Renders a finished cache file as `options` say. On failure returns false with the reason in
/// `error`, and `out` is left empty.
bool geo_thumbnailer_render(GeoThumbnailer* thumbnailer, const char* blob_path,
                            const GeoRenderOptions* options, GeoThumbnail* out, char* error,
                            uint32_t error_capacity);

/// Lets go of the last file drawn, so an idle thumbnailer holds no geometry.
void geo_thumbnailer_trim(GeoThumbnailer* thumbnailer);

void geo_thumbnailer_destroy(GeoThumbnailer* thumbnailer);

/// Writes a picture to a PNG, with its alpha if it has one.
bool geo_thumbnail_write_png(const GeoThumbnail* thumbnail, const char* path);

/// Frees a picture's pixels and empties it.
void geo_thumbnail_free(GeoThumbnail* thumbnail);

#ifdef __cplusplus
}
#endif

#endif // GEOMETRYVIEW_ENGINE_H
