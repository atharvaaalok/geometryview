// The engine's logic, the same on every platform: what is open, the camera, input, selection and
// visibility, the look, refinement, and what each frame draws. It runs on one thread, which owns
// all its state, and reaches the platform only through its Host and render Backend.
#pragma once

#include "annotate/appearances.h"
#include "annotate/drawings.h"
#include "annotate/hooks.h"
#include "annotate/layout.h"
#include "annotate/marks.h"
#include "annotate/programs.h"
#include "base/types.h"
#include "core/host.h"
#include "core/look_state.h"
#include "engine.h"
#include "gallery/display.h"
#include "kit/kit.h"
#include "math/geometry.h"
#include "model/interaction.h"
#include "model/triangles.h"
#include "nav/camera.h"
#include "nav/flight.h"
#include "nav/orbit_policy.h"
#include "nav/pointer_controller.h"
#include "render/backend.h"
#include "render/overlay.h"
#include "render/shell.h"
#include "render/view.h"
#include "scene/scene.h"

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace geo::engine {

/// What one frame draws, for the platform to hand its renderer with its drawable.
struct Frame {
    render::ViewState view;
    render::Overlay overlay;
    std::optional<render::DetailFrame> detail; // the focused item's detail view, if it has one
    double started = 0.0;   // when the core began preparing it
    double inputTime = 0.0; // when the earliest input it answers arrived, or 0
};

/// The core implements the capability layer (annotate/hooks.h) for the owner of its hook points:
/// the kit, which it holds (ADR 0023, decision 6).
class Core final : private annotate::Capabilities {
public:
    Core(render::Backend& renderer, Host& host);

    // ---- From the app
    // ----------------------------------------------------------------------------

    void resize(u32 width, u32 height, float pixelsPerPoint);
    void setInsets(const nav::Insets& points);
    /// The detail card's content width, in points, and what the card covers while an item is
    /// focused: added to the insets then, so the item is framed and labelled clear of it. With a
    /// width, the card is laid out and published whenever it changes (GeoEventDetailChanged); 0,
    /// as at first, lays nothing out.
    void setDetail(float width, const nav::Insets& points);
    /// Whether the detail card is folded to its head, as the person left it: kept as the focus
    /// moves from item to item, and published as setDetail's are. Pair it with what the folded
    /// card covers, by setDetail.
    void setDetailFolded(bool folded);
    /// Whether the view cube and scale bar are drawn. Left out, the cube takes no hover or click.
    void setOverlayShown(bool shown);
    void pointer(const GeoPointerEvent& event);
    /// After a batch of pointer events: what is under the pointer is checked once, not per event.
    void pointerSettled();
    /// Whether the pointer is pressed and, released now, would click: what is under it is picked.
    bool pointerClicking() const { return pointer_.clicking(); }
    void perform(GeoAction action);
    void setSelectionMode(GeoSelectionMode mode);
    void setTool(GeoTool tool);
    void selectNode(u32 document, u32 node, bool extend);
    void hoverNode(u32 document, u32 node);
    void nodeAction(u32 document, u32 node, GeoNodeAction action);
    void setLook(const GeoLook& look);
    /// A style from an extension (render/style_data.h) over the look's, or none with empty text.
    /// Returns what is wrong with it, or nothing; the style before stays if it can't be read.
    std::string setStyleData(std::string_view json);
    void setSection(const GeoSection& section);
    /// The section as up to six planes in millimetres, in place of the axis cuts.
    void setSectionPlanes(std::span<const GeoPlane> planes);
    /// Whether each triangle's sides are inked, to show how the surfaces are tessellated.
    void setTriangleLines(bool shown);
    void setMouse(const GeoMouseSettings& settings);
    /// Scenes larger than this draw without edges and the cast shadow while the view moves.
    void setDetailBudget(u64 triangles, u64 edgeSegments);
    /// The finest refinement level asked for, where memory is short; files say their own finest.
    void setRefinementLimit(u32 maxLevel) { refinementLimit_ = maxLevel; }
    /// Looks at what is shown from a direction, in degrees around Z and above the XY plane, framed.
    void setViewDirection(double azimuthDegrees, double elevationDegrees, bool perspective);
    /// The scene's bounds and how many faces it has, for describing it.
    std::optional<Aabb> sceneBounds() const { return scene_.bounds(); }
    u64 sceneFaces() const;
    u64 sceneTriangles() const;
    /// Opens a file, replacing what is open, or adding to it.
    void openFile(const std::string& path, bool add);
    /// Closes everything open, its imports included, and draws the empty view.
    void close();
    /// Shows an annotation layer (Docs/api/annotations-1.md) on the open file it names, else the
    /// first, replacing one with the same id. Its report comes as GeoEventAnnotations: at once if
    /// the document is refused, else once its file has finished opening. Layers go when
    /// everything closes.
    void setAnnotations(std::string_view text) { hooks_->setAnnotations(text); }
    /// Takes away the annotation layer `id`, or every layer if `id` is empty.
    void clearAnnotations(std::string_view id) { hooks_->clearAnnotations(id); }
    /// Shows `owner`'s drawing (geo_engine_set_drawing), its report as GeoEventDrawing with
    /// `request`.
    void setDrawing(std::string owner, u32 request, std::string_view text);
    /// Takes away `owner`'s drawing `id`, or all of the owner's for an empty id.
    void clearDrawings(std::string_view owner, std::string_view id);
    /// Shows `owner`'s appearance, `text` being appearance.set's params, over the person's state
    /// (ADR 0023). Its report is a GeoEventDrawing, as a drawing's is, with `request` as its done.
    void setAppearance(std::string owner, u32 request, std::string_view text);
    /// Takes away `owner`'s appearance `id`, or all of its own for an empty id.
    void clearAppearances(std::string_view owner, std::string_view id);
    /// How many annotation layers are shown or hidden.
    usize layerCount() const { return hooks_->layerCount(); }
    /// Focuses an item of a shown layer (geo_engine_focus); an empty `item` leaves the focus.
    void focus(std::string_view layer, std::string_view item) { hooks_->focus(layer, item); }
    /// The item whose row in the Annotations list is under the pointer (geo_engine_hover_item);
    /// an empty `item` for none. While nothing is focused it shows as its focus would.
    /// The Annotations list's row under the pointer, its layer's and item's ids; empty for none.
    /// While a program answers hover, asked of it as the pointer over the item would be.
    void hoverItem(std::string_view layer, std::string_view item);
    /// Focuses the next item, or the one before, through the shown layers in order.
    void focusStep(i32 step) { hooks_->focusStep(step); }
    /// Frames the focused item's next place, or the one before: each place it gives, in order, else
    /// each placement of a part it names, in tree order. Announced by GeoEventFocusChanged with the
    /// place and their count, even where there is nothing to step through.
    void focusPlacement(i32 step) { hooks_->focusPlacement(step); }
    /// Frames the focused item's place `number`, from 1, as stepping would reach it; 0 frames the
    /// item as a whole again. Announced as stepping is.
    void focusPlace(u32 number) { hooks_->focusPlace(number); }
    /// Shows or hides the annotation layer `id`; hidden, it tones nothing, and a focus on one of
    /// its items ends.
    void showAnnotations(std::string_view id, bool shown) { hooks_->showAnnotations(id, shown); }
    void setFocusContext(GeoFocusContext context) { hooks_->setFocusContext(context); }
    /// Lands a flight at once, so a picture taken now shows where the view was going.
    void settleCamera();
    /// Answers a question (geo_engine_ask) as GeoEventAnswer, `x` and `y` in points. A pick the
    /// renderer can't answer yet, its picture of the ids being on its way, is held and answered
    /// once it can be (pendingPick).
    void ask(u32 ask, GeoQuestion question, double x, double y);
    /// Where the oldest held pick is, in pixels: for a renderer that reads ids back only around
    /// the point last asked for, so it reads them there next.
    std::optional<std::pair<double, double>> pendingPick() const;
    /// Which reports are made (GeoReport bits); none, as at first, makes none.
    void setReports(u32 reports);
    /// A geometry query (geo_engine_query; ADR 0023, X10): `method` with its params as JSON,
    /// answered as GeoEventAnswer with GeoAskQuery as its total, with its result or {"error":
    /// {"code", "message"}}. What it needs of a cache file not in memory is read first.
    void query(u32 ask, std::string_view method, std::string_view params);

    // ---- Hooks programs answer (core_hooks.cpp)
    /// Which hook points programs answer (GeoHook bits), in place of the viewer's defaults.
    void setHooks(u32 hooks);
    /// `owner`'s answer to the hook ask `ask`, as JSON.
    void answerHook(std::string owner, u32 ask, std::string_view text);
    /// What each answering session is asked about (protocol-2.md, "Hooks"), as JSON: a list of
    /// {owner, points, scope, faces, targets}. Hover and a click are asked only over what some
    /// session's scope takes in, and say whose (`for`). None, as at first, asks of everything.
    void setHookScopes(std::string_view json);

    // ---- What programs declare for the person to use (annotate/programs.h, core_programs.cpp)
    /// Every connected program's commands and panels at once, as the launcher sends them;
    /// answered by GeoEventPrograms. Draws no frame.
    void setPrograms(std::string_view json);
    /// The host's own keys, space-separated, which no program's command may take.
    void setTakenKeys(std::string_view keys);
    /// The Programs view's width in points; 0, as at first, lays nothing out.
    void setProgramsWidth(float width);
    /// The person used a program's control: an item's GeoTargetProgram target.
    void useProgram(u32 target);
    /// A key none of the host's own took: true if a program's command has it. One none has is
    /// said as GeoEventKey, while it is reported.
    bool programKey(std::string_view key);
    /// Sets the camera's fields that `camera.fields` names; flies there if `fly`.
    void setCamera(const GeoCamera& camera, bool fly);
    /// Frames `box` in the clear area, looking from `from` (toward the eye) if given; the view then
    /// turns about `box` if `turn`, the camera before the first such framing kept for cameraBack.
    void frameBox(const Aabb& box, const std::optional<Vec3>& from, bool fly, bool turn = false);
    /// Goes back to the camera kept by the first framing that turned about its box, if one is
    /// kept, and turns about everything shown again (protocol-2.md, camera.back).
    void cameraBack(bool fly);
    /// A session's say in what the view shows (protocol-2.md, core_present.cpp): `method` is
    /// views.set, views.clear, draw.focus or draw.hover, with its params as JSON; "clear" takes
    /// away all of `owner`'s. Draws on the next frame; answers nothing, the hub having checked.
    void present(std::string owner, std::string_view method, std::string_view json);
    /// The layer and item focused, if any.
    std::optional<std::pair<std::string, std::string>> focused() const { return hooks_->focused(); }
    /// The focused item's detail card, `width` points wide: its display list, and its height in
    /// `height`. Null while nothing is focused; valid until the next call.
    /// While a program answers the card (GeoHookCard), its rows, once it has (core_hooks.cpp).
    const gallery::Display* detail(float width, float& height);
    /// Which occurrences see-through fades, one flag each in global order; empty until it has been
    /// asked for. For tests and tools.
    const std::vector<u8>& shells() const { return look_.shells(); }
    void requestFrame() override;

    // ---- From the platform
    // -----------------------------------------------------------------------

    void addSegment(u64 token, const std::shared_ptr<scene::Segment>& segment);
    void importProgress(u64 token, u32 done, u32 total);
    void importFinished(u64 token, const ImportResult& result);
    void refinementFinished(u64 token, bool ok, u32 definitions, u32 level, double started);
    /// The face records `Host::readFaces` was asked for as `read`: those found, and the hash of the
    /// file they came from, from its header. Nothing found leaves the faces unread.
    void facesRead(u64 read, const std::optional<std::array<u8, 16>>& sourceHash,
                   const annotate::ReadFaces& faces);
    /// The bytes `Host::readBytes` was asked for as `read`, or nothing if they couldn't be read.
    void bytesRead(u64 read, std::optional<std::span<const u8>> bytes);
    /// The view has been still long enough: draw in full again, and ask for finer geometry.
    void refinementDue();

    /// Called by the frame clock. Returns what to draw, or nothing when no frame is needed, in
    /// which case it stops the clock once the view has been still a moment.
    std::optional<Frame> frame();

    /// The current view drawn offscreen, as BGRA pixels the size of the viewport.
    /// The view drawn offscreen, with the view cube and scale bar if they show and `overlay` asks.
    std::vector<u8> snapshot(bool overlay = true);

    nav::Viewport viewport() const { return viewport_; }
    /// The pick id under the pointer as of the last frame, for diagnostics.
    u32 hoveredId() const { return hoveredId_; }

    /// Triangle mode (ADR 0021): the triangles selected, and the one under the pointer as of the
    /// newest answer.
    const model::TriangleSelection& selectedTriangles() const { return triangles_; }
    const std::optional<model::PickedTriangle>& hoveredTriangle() const { return hoveredTriangle_; }
    /// Whether a mesh file is open, whose triangles triangle mode selects.
    bool hasMeshes() const;

private:
    // One per open file, parallel to the scene's documents. Results carry their document's token,
    // so those of a closed document are dropped.
    struct OpenDocument {
        u64 token = 0;
        std::string path;
        bool importing = true;
        double started = 0.0;
        std::vector<u32> requestedLevels; // the finest level asked for, per definition
        std::string blobPath;             // its cache file, once known
        bool opened = false;              // it finished opening without failing
        std::optional<u64> sourceBytes;
        std::optional<std::array<u8, 16>> sourceHash;
    };

    void emit(GeoEventKind kind, const char* message = "", u32 document = 0, u32 node = GEO_NO_NODE,
              u32 done = 0, u32 total = 0);
    u32 cubeFaceAt(double x, double y) const;
    u32 markAt(double x, double y) const;
    u32 markOf(u32 id) const;
    std::optional<nav::SurfaceHit> pickAt(double x, double y);
    std::optional<nav::SurfaceHit> surfaceOf(const render::PixelHit& pixel, double x,
                                             double y) const;
    void refreshHover();
    bool refreshItemHover();
    void updateHover();
    void flyTo(nav::StandardView view);
    void flyTo(const nav::Camera& target);
    void flyToFit(const Aabb& box);
    void fitSelection();
    std::optional<Aabb> selectionBounds() const;
    void stateChanged();
    void publishSwatches();
    void visibilityChanged();
    void frameIsolated();
    void resetCamera();
    std::optional<u32> documentOf(u64 token) const;
    void closeAll();
    void publishModel(u32 index);
    std::string cameraJson() const;
    /// What is at a pixel, as GeoAskPick answers; nothing while the renderer can't tell yet.
    std::optional<std::string> pickJson(double x, double y, u64 since);
    std::string selectionJson(u32 max) const;
    std::string filesJson() const;
    /// Answers the held picks the renderer can answer now, oldest first.
    void answerPicks();
    void reportCamera();
    void publishDetail();
    void publishPrograms();
    void requestMeshes();
    void dropMeshes();
    void forgetDrawnMeshes();
    void meshesPacked(const ImportResult& result);
    std::optional<u32> meshAt(u32 id) const;
    struct MeshLooks {
        std::vector<u32> paint; // as LookState::setMeshLooks takes them
        std::vector<u8> alpha;  // none for all opaque
    };
    MeshLooks meshLooks() const;
    void presentMeshes(model::FaceState& state) const;
    void syncScene();
    /// Lays the labels out for the view, and gives the renderer them if they changed.
    void syncLabels(const render::ViewState& view);
    /// Drawings' meshes outlined in their own look, as seen from `view`'s eye: found again only
    /// when the eye or the marks changed.
    void syncOutlines(const render::ViewState& view);
    annotate::LabelView labelView(const render::ViewState& view) const;
    /// Where the detail view the hook points' owner gives goes in a frame of `view`, kept for the
    /// labels and picks, and its own frame; none where it has no room or the view shows its spot as
    /// large.
    std::optional<render::DetailFrame> placeDetail(const render::ViewState& view);
    /// What a frame drew at a point of the view: nothing over the detail view's square, which
    /// shows another view.
    std::optional<render::PixelHit> pixelAt(double x, double y) const;
    scene::Scene drawnScene() const;
    void clickLabel(const annotate::LabelHit& hit);
    /// The kit's marks and the drawings', merged into marks_ and given the renderer.
    void mergeMarks();
    /// Whether the item `mark` of marks_ is a drawing's, not the kit's.
    bool drawnMark(u32 mark) const { return mark >= kitItems_ && mark < marks_.items.size(); }
    /// What a pick or hover says of the item `mark`: the kit's say, or a drawing's owner, id and
    /// item.
    std::string describeMark(u32 mark) const;
    /// A click on the item `mark`: the kit's are the kit's to answer; a drawing's do nothing yet.
    void clickMark(u32 mark);
    void syncStateAndLooks();
    void frameScene(bool reset);
    void evictCache();
    void applyInsets();
    void navigated();
    void refine();
    bool refineDocument(u32 index);
    void publishState();
    void classifyShells();
    void classifyShellLevel(std::vector<u32> groupOf);
    void requestShellViews(bool excludeShells);
    void shellViewArrived(u64 generation, u32 round, u32 group, const render::OccurrenceIds& ids);
    void shellLevelDone();
    render::OverlayLayout overlayLayout() const;
    render::ViewState frameView() const;
    bool validNode(u32 document, u32 node) const;

    // ---- annotate::Capabilities, for the kit
    const scene::Scene& scene() const override { return scene_; }
    std::vector<annotate::OpenFile> openFiles() const override;
    std::optional<u64> readFaces(u32 document, const std::vector<u32>& definitions) override;
    bool drawsMeshes() const override { return host_.packsMeshes(); }
    render::StyleName style() const override { return look_.settings().style; }
    void setMarks(annotate::Marks marks) override;
    const annotate::Marks& marks() const override { return kitApart_ ? kitMarks_ : marks_; }
    void setLabelHover(u32 mark) override;
    void setComposed(const annotate::Composed& composed) override;
    void setPresentation(const annotate::Presentation& shown,
                         const annotate::DrawingFocus& drawing) override;
    nav::Camera camera() const override {
        return flight_.active() ? flight_.destination() : camera_;
    }
    void frame(const Aabb& box, const nav::Camera& looking, bool turnAbout) override;
    void back() override { cameraBack(true); }
    void setSection(const render::Section& section) override;
    void setExtraView(const std::optional<annotate::DetailView>& view) override;
    void setCardShown(bool shown) override;
    void cardChanged() override { publishDetail(); }
    void hoverChanged() override { refreshHover(); }
    void emit(GeoEventKind kind, std::string_view message) override;

    render::Backend& renderer_;
    Host& host_;

    std::vector<OpenDocument> documents_;
    u64 nextToken_ = 1;

    scene::Scene scene_;
    model::Interaction interaction_{scene_};
    Aabb bounds_{simd_make_double3(-1, -1, -1), simd_make_double3(1, 1, 1)};
    bool sceneChanged_ = false;
    bool hasFramed_ = false;
    bool userMovedCamera_ = false;
    // What framing and rotation treat as the model: everything not wholly hidden.
    Aabb visible_{};
    u64 seenVisibility_ = ~u64(0);
    u64 seenSelection_ = ~u64(0);
    std::optional<model::NodeRef> seenFocus_;
    u32 hiddenBodies_ = 0; // bodies with anything hidden
    // The view to return to when an isolate ends, kept from the first of nested isolates.
    std::optional<nav::Camera> cameraBeforeIsolate_;

    // Finer geometry for what the view shows closely. One job runs at a time.
    double lastNavigation_ = -1e9;
    bool detailReduced_ = false; // the last frame left out edges and the shadow
    // A scene this heavy leaves out edges and the shadow while the view moves, and draws them
    // once it settles: on the Mac, spike 5 found 30M triangles held 120 Hz without them and 48 fps
    // with them. Hosts on smaller GPUs lower it.
    u64 detailTriangles_ = 20'000'000;
    u64 detailEdgeSegments_ = 2'000'000;
    // Refinement goes no finer than this, nor than the file allows.
    u32 refinementLimit_ = ~0u;
    bool refining_ = false;

    nav::Camera camera_;
    nav::Flight flight_;
    nav::Viewport viewport_;
    float pixelsPerPoint_ = 2.0f;
    nav::Insets insetPoints_; // as the app gives them
    nav::Insets detailPoints_; // the detail card's, added while an item is focused
    float detailWidth_ = 0.0f;
    bool detailFolded_ = false;
    std::vector<annotate::Program> programs_;
    std::vector<std::string> takenKeys_;
    float programsWidth_ = 0.0f;
    gallery::Display programsDisplay_;
    std::string publishedPrograms_; // the Programs view's items and text, as last published
    // As last published: the items' bytes and text, and its height; none while nothing is focused.
    std::optional<std::pair<std::string, float>> publishedDetail_;
    // For programs that drive the viewer: the reports asked for, the camera as last reported, and
    // picks held until the renderer can answer them (ask, x and y in pixels).
    u32 reports_ = 0;
    std::string reportedCamera_;
    struct HeldPick {
        u32 ask;
        double x, y;
        u64 since;          // the frame it waits for: the one owed when it was asked, if any
        bool query = false; // scene.at's: answered with the surface's normal at the point
    };
    std::vector<HeldPick> heldPicks_;

    // ---- Geometry queries (core_queries.cpp): each waiting on the bytes of the bodies it reads.
    struct Query;
    struct QueryRead {
        u64 read = 0;
        std::shared_ptr<Query> query;
        u32 body = 0;
        u32 range = 0; // points, high bits, triangles or faces
    };
    std::vector<std::shared_ptr<Query>> queries_;
    std::vector<QueryRead> queryReads_;
    void readQueryBodies(const std::shared_ptr<Query>& query);
    /// Takes bytes a query read; false if `read` was not one of its.
    bool queryBytes(u64 read, std::optional<std::span<const u8>> bytes);
    void finishQuery(Query& query);
    void answerQuery(Query& query, const std::string& answer);
    /// scene.at, once its pick is in: the surface's normal added to it.
    void normalOfPick(u32 ask, const std::string& pick);
    /// Answers every query waiting, as what they read from closes.
    void abandonQueries();

    // Triangle mode (ADR 0021; core_triangles.cpp). A ray test asked of the renderer, waiting for
    // its answer: one at a time, a newer replacing it.
    struct TriangleAsk {
        u32 serial = 0;
        scene::PickTarget pick{};
        bool click = false;
        bool extend = false;
        Vec3 point{}, direction{}; // the ray, in the world
    };
    bool triangleMode() const { return interaction_.mode() == model::SelectionMode::Triangle; }
    std::optional<scene::PickTarget> meshTarget(u32 id) const;
    void hoverTriangle(const std::optional<nav::SurfaceHit>& hit);
    void clickTriangle(double x, double y, bool extend);
    void askTriangle(const nav::SurfaceHit& hit, const scene::PickTarget& pick, bool click,
                     bool extend);
    bool stillUnder(const model::PickedTriangle& triangle, const nav::SurfaceHit& hit) const;
    void takeTriangleAnswer();
    void syncTriangles();
    void leaveTriangles();
    void trianglesChanged();
    Vec3 placed(u32 document, u32 occurrence, simd_float3 p) const;
    std::array<Vec3, 3> placedCorners(const model::PickedTriangle& triangle) const;
    GeoTriangleInfo triangleInfo(const model::PickedTriangle& triangle) const;
    std::optional<Aabb> triangleBounds() const;
    Vec3 rayDirection(Vec3 point) const;
    // A triangle's number in its file, and its file's own corners, read as they're wanted: for the
    // triangle under the pointer and the one selected last.
    struct TriangleRead {
        u64 read = 0;
        model::TriangleRef ref{};
        bool corners = false; // its corners from its file, rather than its number from the cache
    };
    void describeTriangles();
    void describe(model::PickedTriangle& triangle, bool corners);
    model::PickedTriangle* describedTriangle(const model::TriangleRef& ref, bool hovered);
    std::vector<TriangleRead> triangleReads_;

    model::TriangleSelection triangles_;
    std::optional<model::PickedTriangle> hoveredTriangle_;
    std::optional<TriangleAsk> triangleAsk_;
    u32 triangleSerial_ = 0;
    bool triangleHover_ = false; // the pointer is over a mesh, so the newest answer is drawn
    u64 syncedTriangles_ = ~u64(0);
    bool syncedTriangleHover_ = false;
    u64 frames_ = 0;          // live frames made, which number them (ViewState::serial)
    nav::Insets insets_;      // in pixels
    LookState look_;
    render::Section section_;
    // See-through: k moves from where it was toward the target over a short fade.
    float seeThrough_ = 0.0f;
    float seeThroughFrom_ = 0.0f;
    float seeThroughTarget_ = 0.0f;
    double seeThroughStart_ = 0.0;
    bool overlayShown_ = true;
    u32 cubeHover_ = 0;   // face index plus one, or zero
    u32 cubePressed_ = 0; // the face a press began on, plus one
    u32 markPressed_ = 0; // the mark a press began on, plus one
    std::optional<annotate::LabelHit> labelPressed_; // the pin, label or count a press began on
    u32 countHover_ = 0; // the mark plus one of the count whose list shows (LabelView.countHover)
    nav::OrbitPolicy orbit_;
    nav::PointerController pointer_;
    render::DepthDecoder depthDecoder_;

    float cursorX_ = -1, cursorY_ = -1;
    bool cursorInside_ = false;
    u32 hoveredId_ = 0;
    std::pair<u32, u32> hover_{0, 0};
    std::optional<model::NodeRef> hoveredNode_;
    std::optional<std::pair<model::NodeRef, u32>> hoveredPart_;
    GeoTool tool_ = GeoToolSelect;
    u64 publishedStateVersion_ = ~u64(0);

    // Classifying the shell: level by level, the separate assemblies and then the sub-assemblies
    // inside them, each level in two rounds of views, whose ids may arrive frames later. A newer
    // classification, or closing everything, makes the one in flight stale.
    // An assembly, classified on its own as it would be alone.
    struct ShellGroup {
        std::vector<u32> members;             // global occurrence indices
        std::vector<render::ShellPart> parts; // the members', in that order
        Aabb bounds{};
        render::ShellCounts counts{0};
    };
    struct ShellClassification {
        u64 generation = 0;
        u32 level = 0; // 0 for the separate assemblies, then each level inside them
        u32 round = 0; // counts every round of views, so a stale view is known
        bool secondRound = false;
        u32 arrived = 0;
        u32 expected = 0;
        u32 nestedGroups = 0;                  // sub-assemblies classified so far, against a budget
        std::vector<render::ShellPart> parts;  // every occurrence's, in global order
        std::vector<render::AssemblyRow> rows; // every document's tree, in global order
        std::vector<ShellGroup> groups;        // group g is g + 1 on the GPU
        std::vector<u32> groupOf;              // each occurrence's group on the GPU, 0 for none
        std::vector<u32> local;                // each occurrence's index within its group
        std::vector<u8> found; // the shell found so far, at any level, in global order
        double started = 0.0;
    };
    std::optional<ShellClassification> classifying_;
    // What is drawn on the model, as the kit (or, later, an extension) gives it (annotate/hooks.h).
    std::vector<std::pair<u64, u64>> faceReads_; // reads of face records, with the file's token
    u64 nextRead_ = 1;
    // The tones over the person's state, how the rest shows while something is focused, and how
    // the items drawn show beside the one emphasised.
    annotate::Composed composed_;
    annotate::Presentation shown_;
    // How the items drawn show beside the one emphasised: the kit's focus, else a session's
    // (draw.focus), whose others step back too, its drawings' items among them (focusDrawn_).
    annotate::DrawingFocus drawingFocus_, kitFocus_;
    bool focusDrawn_ = false;
    // The kit's marks, as it gave them, kept apart while extensions' drawings (ADR 0023) are drawn
    // after them; else they are marks_ itself. The items of marks_ from kitItems_ on are
    // drawnItems_.
    annotate::Marks kitMarks_;
    bool kitApart_ = false;
    bool marksSent_ = false; // the renderer holds some
    // The eye the outlines the renderer holds were found from, none if it holds none or the marks
    // changed since.
    std::optional<simd_float4> outlineEye_;
    bool outlinesSent_ = false;
    annotate::Drawings drawings_;
    // Extensions' appearances, and what they give together, applied over the kit's presentation.
    annotate::Appearances appearances_;
    annotate::Applied applied_;
    bool appearancesDirty_ = false;
    std::vector<annotate::DrawnItem> drawnItems_;
    u32 kitItems_ = 0;
    bool drawingsDirty_ = false; // merged again before the next frame
    // The lines, pins, labels and values drawn, and where each item's are: the kit's, then the
    // drawings'.
    annotate::Marks marks_;
    // The marks' meshes (ADR 0020, decision 6): packed by the host from marks_.meshRequest into a
    // document of their own, drawn after the scene's documents but never one of them, so the
    // tree, framing, the facts, see-through and the person's own state all leave it out. The one
    // drawn, and one packing; a new request drops the one drawn, whose meshes are no longer
    // marks_.meshes.
    // Packed meshes, drawn as the marks they were packed for were last: while the next are packed,
    // the marks may have moved on, and these stay drawn as they were, so a new time step's shapes
    // replace the last's without a frame of neither.
    struct MeshDocument {
        u64 token = 0;
        std::shared_ptr<scene::Document> document;
        std::vector<u32> meshOfOccurrence; // a place in `marks`
        double askedAt = 0.0;              // host time, for the trace
        std::vector<annotate::MarkMesh> marks;
        std::vector<annotate::MarkField> fields;
        u32 kitItems = 0; // the kit's items then: a mesh of a later item was a drawing's
        std::string blobPath;
    };
    /// Takes the marks' meshes as the drawn ones', theirs being the same request.
    void meshesAsMarks();
    /// Whether the drawn mesh `m` is a drawing's.
    bool drawnMesh(u32 m) const {
        return meshes_->marks[m].mark >= meshes_->kitItems && drawnMark(meshes_->marks[m].mark);
    }
    std::optional<MeshDocument> meshes_, meshesPacking_;
    u64 fieldsVersion_ = 0;        // drawn meshes' fields, as they change
    u64 fieldsAt_ = 0;             // as the looks have them
    std::vector<u32> meshFieldOf_; // each mesh occurrence's field, or MeshFields::kNone
    std::vector<u8> meshRequest_; // the request drawn or packing
    annotate::LabelLayout labels_; // as the renderer has them
    // The close view the kit gives, else the last a session set (views.set), and where it is drawn.
    std::optional<annotate::DetailView> extraView_;
    // ---- What sessions present (core_present.cpp)
    struct OwnerView {
        std::string owner, id;
        annotate::DetailView view;
    };
    struct DrawnRef {
        std::string owner, drawing;
        u32 item = 0;
        bool operator==(const DrawnRef&) const = default;
    };
    struct OwnerFocus {
        DrawnRef item;
        u8 meshContext = 0; // the other items' meshes: 0, kStateGhost or kStateHidden
        bool quietMeshes = false;
    };
    std::vector<OwnerView> ownerViews_; // in the order set, the last shown
    std::optional<OwnerFocus> ownerFocus_;
    std::optional<DrawnRef> ownerHover_;
    u32 ownerHoverMark_ = 0; // ownerHover_'s mark plus one, while it is drawn
    // A session's section (protocol 2.3), drawn in place of yours, kept, until you change yours or
    // the session goes.
    struct OwnerSection {
        std::string owner;
        render::Section section;
    };
    std::optional<OwnerSection> ownerSection_;
    std::optional<nav::Camera> cameraBeforeTurn_;
    /// The mark of a session's drawn item, if it is drawn.
    std::optional<u32> drawnMarkOf(const DrawnRef& ref) const;
    /// The kit's focus, else a session's; its hover. After the marks or either changes.
    void refocus();
    /// The detail view drawn: the kit's, else the last a session set.
    const annotate::DetailView* shownView() const;
    std::optional<annotate::DetailPlacement> detailPlacement_;
    annotate::LabelHistory labelHistory_;
    u32 markHover_ = 0; // the item under the pointer, its pin, label, marks or meshes: mark + 1
    // ---- Hooks (core_hooks.cpp): what is under the pointer, asked of the program that answers
    // hover, and a click, asked of the one that answers clicks. Until its answer, or its time,
    // the default is held back; a click's is done then.
    struct HoverAsk {
        u32 ask = 0;
        std::string under; // what is under the pointer, as asked: a new one is asked again
        std::string body;  // the same without its face: an answer stays while only that changes
        double deadline = 0.0;
        bool fallen = false; // the default shows: answered so, or not answered in time
        bool answered = false;
        std::string shownBy; // the owner whose answer shows, as an appearance of its own
    };
    struct ClickAsk {
        u32 ask = 0;
        double deadline = 0.0;
        // The default: a label's, an item's or the surface's click.
        std::optional<annotate::LabelHit> label;
        u32 mark = 0; // plus one
        u32 clickedId = 0;
        bool extend = false;
    };
    // The card: what it shows, asked as the selection or the focus changes; until the answer, or
    // its time, the card shown stays. A program's rows are laid out as its panel.
    struct CardAsk {
        u32 ask = 0;
        std::string about;
        double deadline = 0.0;
        bool settled = false;
    };
    // A session's scope: whose items and which targets it is asked about, and whether from face
    // to face of a part.
    struct HookScope {
        std::string owner; // its drawings' owner; its layers' ids start with it and a colon
        u32 points = 0;    // GeoHook bits
        bool own = false;  // only its own items and targets; else everything
        bool faces = true;
        std::vector<annotate::AppearanceItem::Named> targets;
    };
    // What hover or a click is asked about: what is under, and what a scope may take in of it.
    struct HookSubject {
        std::string under;             // as asked, with its face
        std::string body;              // without its face
        std::string owner;             // a drawing's item's owner
        std::string layer;             // a layer's item's layer
        std::optional<u32> occurrence; // a part's, global
    };
    // Of the sessions answering `point`, those whose scope takes the subject in: their owners as
    // a JSON list, whether any is, and whether any is asked from face to face.
    struct HookAsked {
        std::string owners;
        bool any = false;
        bool faces = false;
    };
    HookAsked hookAsked(u32 point, const HookSubject& subject) const;
    bool inTargets(usize scope, u32 occurrence) const;
    /// What is under the pointer, or the list's row hovered, as hover asks of it.
    HookSubject hoverSubject() const;
    /// The subject of the mark `mark`: an item of a layer or of a drawing.
    HookSubject markSubject(u32 mark) const;
    /// The subject of the part with pick id `id`.
    HookSubject partSubject(u32 id) const;
    /// The kit hears what is hovered of its own, the list's row or an item under the pointer, or,
    /// while a program's answer is awaited or shows, nothing.
    void kitHovers(bool shows);
    std::vector<HookScope> hookScopes_;
    bool hookScoped_ = false;
    mutable std::vector<std::optional<std::vector<std::pair<u32, u32>>>> scopeRanges_;
    mutable std::vector<std::unique_ptr<annotate::Addresses>> scopeAddresses_;
    struct ListRow {
        std::string layer, item;
        bool operator==(const ListRow&) const = default;
    };
    std::optional<ListRow> listRow_;
    u32 hooked_ = 0;
    u32 nextHookAsk_ = 1;
    std::optional<HoverAsk> hoverAsk_;
    std::optional<ClickAsk> clickAsk_;
    std::optional<CardAsk> cardAsk_;
    bool cardAnswered_ = false;                  // a program's card shows: its rows, or none
    std::vector<annotate::Program> cardProgram_; // the one that answered, its rows one panel
    gallery::Display cardDisplay_;
    /// What the card is about now: the selection and the focus, as JSON.
    std::string cardAbout() const;
    /// The card's subject changed, perhaps: asked again if so. True while the card is held.
    bool cardHeld();
    void readCard(std::string_view owner, std::string_view text);
    /// Whether the default hover is held back for an answer.
    bool hoverHeld() const { return hoverAsk_ && !hoverAsk_->fallen; }
    /// What is under the pointer changed to `under`: asked again, the default held back. An
    /// answer shown for the same body stays until the next comes. `owners` says whose to ask.
    void askHover(std::string under, std::string body, const std::string& owners);
    /// The default hover shows for what was asked, and any answer shown goes.
    void hoverFalls();
    void clearHoverAnswer();
    /// A click, asked of its program; false if no program answers clicks.
    bool askClick(const ClickAsk& click, double x, double y, bool shift);
    void clickDefault(const ClickAsk& click);
    void selectTargets(std::string_view text);
    /// Asks past their time take their defaults.
    void hookDeadlines(double now);
    u32 labelHover_ = 0;    // the item whose label shows as hovered though the pointer isn't on it
    // ---- The pointer, for programs that hear it (GeoReportPointer)
    u32 buttonsDown_ = 0;       // 1 << GeoPointerButton, for each held
    u32 pointerModifiers_ = 0;  // as the last pointer event had them
    bool pointerMoved_ = false; // a move not yet said: said once a frame, after hover is found
    /// Says a pointer event: where, the buttons and modifiers, and what hover found there.
    void emitPointer(std::string_view kind, double x, double y, GeoPointerButton button);
    std::string saidHover_; // what the last GeoEventHoverChanged said, to say each change once
    // The owner's section, drawn until you set one; whether its card shows, framed clear of.
    render::Section focusSection_;
    bool cardShown_ = false;
    // What the renderer draws while faces are toned or a focus hides, ghosts or reveals: a copy of
    // your state with the presentation in it.
    model::FaceState presentedState_;
    bool presenting_ = false;
    u64 presentation_ = 1; // counts changes to what is composed or how it is shown
    u64 presentedAt_ = 0;  // the count the renderer's state was last made at
    u64 composedFrom_ = 0; // and the version of your state it was made from
    u64 classifyGeneration_ = 0;
    // Held weakly by callbacks the renderer makes later, so none reaches a core that is gone.
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);

    bool needsFrame_ = false;
    double lastActivity_ = 0.0;
    double pendingInputTime_ = 0.0;
    const bool traceLaunch_;

    // The owner of the hook points: the kit, built on the capabilities above. Last, so all it
    // reaches is made before it.
    kit::Kit kit_{*this};
    annotate::Hooks* hooks_ = &kit_;
};

} // namespace geo::engine
