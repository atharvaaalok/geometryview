#include "core/offscreen_view.h"

#include "annotate/appearances.h"
#include "annotate/check.h"
#include "annotate/drawings.h"
#include "annotate/layout.h"
#include "annotate/marks.h"
#include "base/fmt.h"
#include "core/look_state.h"
#include "kit/picture.h"
#include "model/face_state.h"
#include "model/visibility.h"
#include "nav/camera.h"
#include "render/style_data.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <numbers>
#include <ranges>
#include <unistd.h>

namespace geo::engine {
namespace {

constexpr double kFitMargin = 1.12;

bool containsIgnoringCase(std::string_view text, std::string_view part) {
    return std::search(text.begin(), text.end(), part.begin(), part.end(), [](char a, char b) {
               return std::tolower(u8(a)) == std::tolower(u8(b));
           }) != text.end();
}

// Hides every occurrence outside the tree nodes whose names contain one of the comma-separated
// `names`. Returns false if no node matches.
bool isolateByName(const scene::Scene& scene, std::string_view names, model::FaceState& state) {
    std::vector<u8> keep(scene.occurrenceCount(), 0);
    bool any = false;
    const format::SegmentView& model = scene.document(0).model();
    for (const format::NodeRecord& node : model.nodes) {
        const std::string_view name(model.strings.data() + node.nameOffset, node.nameLength);
        for (auto part : std::views::split(names, ',')) {
            const std::string_view filter(part.begin(), part.end());
            if (filter.empty() || !containsIgnoringCase(name, filter)) {
                continue;
            }
            for (u32 o = node.firstOccurrence; o < node.occurrenceEnd && o < keep.size(); ++o) {
                keep[o] = 1;
                any = true;
            }
        }
    }
    for (u32 o = 0; o < keep.size(); ++o) {
        if (keep[o] == 0) {
            state.set({o, model::Target::kWholeOccurrence}, kStateHidden, true);
        }
    }
    return any;
}

// Packs the layer's meshes with the caller's packer, into a document drawn after the file's, and
// sizes `state` for them, `faces` being the file's occurrences' face counts: while another item is
// focused, they take the context, as in the view.
bool packMeshes(const GeoRenderOptions& options, const annotate::Marks& marks,
                const annotate::DrawingFocus& drawing, std::vector<u32> faces,
                std::shared_ptr<scene::Document>& out, MeshFields& fields, model::FaceState& state,
                std::string& error) {
    const int fd = options.pack_meshes(marks.meshRequest.data(), marks.meshRequest.size(),
                                       options.pack_meshes_context);
    std::vector<std::shared_ptr<scene::Segment>> segments;
    bool read = fd >= 0 && scene::openCacheFile(fd, segments, error);
    if (fd >= 0) {
        close(fd);
    }
    auto document = std::make_shared<scene::Document>();
    document->setAnnotation(true);
    for (std::shared_ptr<scene::Segment>& segment : segments) {
        read = read && document->add(std::move(segment), error);
    }
    u32 placements = 0;
    for (const annotate::MarkMesh& mesh : marks.meshes) {
        placements += mesh.placements;
    }
    if (!read || !document->hasModel() || !document->isComplete() ||
        document->model().definitionInfos.size() != marks.meshes.size() ||
        document->model().occurrences.size() != placements) {
        error = "The annotation layer's meshes could not be packed.";
        return false;
    }
    const format::SegmentView& model = document->model();
    u32 o = u32(faces.size());
    for (const format::OccurrenceRecord& occurrence : model.occurrences) {
        faces.push_back(model.definitionInfos[occurrence.definition].faceCount);
    }
    state.resize(faces);
    // Drawings' meshes coloured by their fields.
    std::vector<u32> meshOfOccurrence;
    meshOfOccurrence.reserve(placements);
    for (u32 m = 0; m < marks.meshes.size(); ++m) {
        meshOfOccurrence.insert(meshOfOccurrence.end(), marks.meshes[m].placements, m);
    }
    fields = meshFields(marks.meshes, marks.fields, *document, meshOfOccurrence);
    // As the view shows them: by their items' disclosure, and in the context beside a focus.
    const u32 markFocus = drawing.markFocus;
    const u8 context = drawing.meshContext;
    for (const annotate::MarkMesh& mesh : marks.meshes) {
        // A drawing's mesh at its own opacity, with none of the focus: see-through below 1, and
        // clicked through, as a ghost (core.cpp).
        const bool drawn = marks.items[mesh.mark].layer == annotate::kDrawnLayer;
        const u8 flag = drawn ? (mesh.opacity <= 0.0f  ? kStateHidden
                                 : mesh.opacity < 1.0f ? kStateGhost
                                                       : 0)
                        : annotate::shownNow(marks.items[mesh.mark], mesh.mark, markFocus) !=
                                annotate::Shown::All
                            ? kStateHidden
                        : markFocus != mesh.mark + 1 ? context
                                                     : 0;
        for (u32 p = 0; p < mesh.placements; ++p, ++o) {
            const usize at = o - (faces.size() - placements);
            const bool field =
                at < fields.ofOccurrence.size() && fields.ofOccurrence[at] != MeshFields::kNone;
            if (flag != 0) {
                state.set({o, model::Target::kWholeOccurrence}, flag, true);
            }
            if (field) {
                state.setField(o);
            }
            if (drawn) {
                state.setDrawn(o, mesh.drawn); // its cap, edges and outline
            }
        }
    }
    out = std::move(document);
    return true;
}

} // namespace

bool prepareOffscreen(render::Backend& backend,
                      std::vector<std::shared_ptr<scene::Segment>> segments,
                      const GeoRenderOptions& options, OffscreenView& out, std::string& error) {
    const u32 width = options.width, height = options.height;
    scene::Document& document = out.scene.document(out.scene.addDocument());
    for (std::shared_ptr<scene::Segment>& segment : segments) {
        if (!document.add(std::move(segment), error)) {
            return false;
        }
    }
    const std::optional<Aabb> sceneBounds = out.scene.bounds();
    if (!sceneBounds) {
        error = "The cache file is empty.";
        return false;
    }
    backend.resize(width, height);
    model::FaceState state;
    state.resize(out.scene.faceCounts());
    Aabb bounds = *sceneBounds;
    if (options.isolate != nullptr && options.isolate[0] != '\0') {
        if (!isolateByName(out.scene, options.isolate, state)) {
            error = std::string("No part's name contains ") + options.isolate + ".";
            return false;
        }
        bounds = model::visibleBounds(out.scene, state).value_or(bounds);
    }
    // An annotation layer, resolved here: the file's name isn't known, so the layer is taken to be
    // for it. Focused, as the live view shows a focus.
    const bool focusing = options.focus != nullptr && options.focus[0] != '\0';
    if (focusing && options.annotations == nullptr) {
        error = "A focus needs an annotation layer.";
        return false;
    }
    if (u32(options.focus_context) > u32(GeoFocusHidden)) {
        error = "The focus context is not quiet, glass or hidden.";
        return false;
    }
    kit::Picture picture; // what the layer shows, focused as asked
    std::shared_ptr<scene::Document> meshes;
    MeshFields fields; // the layer's, packed
    if (options.annotations != nullptr) {
        if (!picture.make({options.annotations, options.annotations_length}, out.scene,
                          focusing ? options.focus : "", options.focus_place, options.focus_context,
                          options.pack_meshes != nullptr, error)) {
            return false;
        }
        out.annotationReport = picture.report();
        annotate::present(state, picture.composed, picture.shown);
    }
    // Drawings after the layer's marks, as the live view draws them.
    if (options.drawings != nullptr) {
        std::vector<annotate::Drawing> given;
        if (!annotate::readDrawings({options.drawings, options.drawings_length}, given, error)) {
            return false;
        }
        annotate::Drawings drawings;
        out.drawingReport = "[";
        for (annotate::Drawing& drawing : given) {
            out.drawingReport += out.drawingReport.size() > 1 ? ", " : "";
            out.drawingReport += drawings.set("picture", std::move(drawing), out.scene);
        }
        out.drawingReport += "]";
        std::vector<annotate::DrawnItem> items;
        drawings.build(out.scene, picture.marks, items);
    }
    // The layer's meshes and the drawings', packed together; without a packer, left out, as the
    // layer leaves its own.
    if (!picture.marks.meshRequest.empty() && options.pack_meshes != nullptr &&
        !packMeshes(options, picture.marks, picture.drawing, out.scene.faceCounts(), meshes, fields,
                    state, error)) {
        return false;
    }
    // Appearances over the layer's tones and the person's state, as the live view shows them.
    annotate::Applied applied;
    if (options.appearances != nullptr) {
        std::vector<annotate::Appearance> given;
        if (!annotate::readAppearances({options.appearances, options.appearances_length}, given,
                                       error)) {
            return false;
        }
        annotate::Appearances appearances;
        for (annotate::Appearance& appearance : given) {
            appearances.set("picture", std::move(appearance), out.scene);
        }
        applied = appearances.compose(out.scene);
        annotate::apply(state, applied);
    }
    const annotate::Marks& marks = picture.marks;
    const u32 markFocus = picture.drawing.markFocus;
    const std::optional<Aabb>& focusBox = picture.focusBox;
    // The file, then the meshes, drawn as parts are but never classified for see-through.
    scene::Scene drawn = out.scene;
    if (meshes) {
        drawn.addShared(meshes);
    }
    backend.syncScene(drawn);
    backend.syncState(state);
    std::vector<MarkSegment> uploaded;
    backend.syncMarks(marks.uploaded(uploaded)); // none takes away a picture before's
    const float pixelsPerPoint =
        options.pixels_per_point > 0.0f ? std::clamp(options.pixels_per_point, 0.25f, 8.0f) : 2.0f;
    LookState looks;
    looks.set(lookSettings(options.look));
    if (options.style_data != nullptr && options.style_data_length > 0) {
        std::string why;
        std::optional<render::StyleData> data =
            render::parseStyle({options.style_data, options.style_data_length}, why);
        if (!data) {
            error = "The style can't be read: " + why;
            return false;
        }
        looks.setCustom(std::move(data->style));
    }
    looks.setRaster(
        {.pixelsPerPoint = pixelsPerPoint,
         .lineScale = options.line_scale > 0.0f ? std::min(options.line_scale, 4.0f) : 1.0f,
         .sheetAlpha = options.transparent ? 0.0f : 1.0f});
    if (options.first_color >= 0) {
        looks.setFirstColors({u32(options.first_color)});
    }
    looks.setTones(std::move(picture.composed.tones));
    looks.setApplied(
        applied.paint, applied.alpha,
        std::any_of(applied.faces.begin(), applied.faces.end(),
                    [](const annotate::Applied::Face& face) { return face.tone != 0; }));
    if (meshes) {
        std::vector<u32> paint;
        std::vector<u8> alpha;
        for (const annotate::MarkMesh& mesh : marks.meshes) {
            const bool own = marks.items[mesh.mark].layer == annotate::kDrawnLayer;
            const bool other = !own && picture.drawing.quietMeshes && markFocus != mesh.mark + 1;
            const u32 code = annotate::Applied::kPaintTone | annotate::toneCode(mesh.tone);
            paint.insert(paint.end(), mesh.placements,
                         own && mesh.color ? annotate::Applied::kPaintColor | *mesh.color
                         : other           ? 0u
                                           : code);
            alpha.insert(alpha.end(), mesh.placements,
                         own ? u8(std::lround(std::clamp(mesh.opacity, 0.0f, 1.0f) * 255.0f))
                             : u8(255));
        }
        looks.setMeshLooks(std::move(paint), std::move(alpha));
        looks.setMeshFields(std::move(fields));
    }
    looks.apply(backend, out.scene);
    backend.setTriangleLines(options.triangles);

    const nav::Viewport viewport{double(width), double(height)};
    const double azimuth = options.azimuth_degrees * std::numbers::pi / 180.0;
    const double elevation = options.elevation_degrees * std::numbers::pi / 180.0;
    const Vec3 direction =
        simd_make_double3(std::cos(elevation) * std::sin(azimuth),
                          -std::cos(elevation) * std::cos(azimuth), std::sin(elevation));
    // A focus fits its box, from its direction if it gives one; the view keeps the file's bounds.
    const Aabb fitted = focusBox.value_or(bounds);
    nav::Camera camera;
    camera.perspective = options.perspective;
    camera.lookAt(fitted.center() + direction, fitted.center(), simd_make_double3(0.0, 0.0, 1.0));
    picture.look(camera);
    nav::fit(camera, fitted, viewport, kFitMargin);
    if (options.world_per_pixel > 0.0 && !options.perspective) {
        camera.orthoHalfHeight = options.world_per_pixel * double(height) * 0.5;
    }
    out.worldPerPixel = 2.0 * camera.halfHeightAt(camera.focusDistance) / double(height);

    out.view = render::makeView(camera, viewport, marks.reach(bounds));
    // Drawings' meshes outlined in their own look, from this picture's eye; none takes away a
    // picture before's.
    {
        const FrameUniforms& u = out.view.uniforms;
        const annotate::Eye eye{u.perspective != 0
                                    ? simd_make_double3(u.eye.x, u.eye.y, u.eye.z)
                                    : simd_make_double3(-u.forward.x, -u.forward.y, -u.forward.z),
                                u.perspective != 0};
        std::vector<MarkSegment> outlines;
        backend.syncOutlines(marks.outlined(eye, outlines));
    }
    out.view.uniforms.aoRadius = float(0.025 * simd_length(bounds.max - bounds.min));
    out.view.uniforms.aoSamples = 12;
    out.view.uniforms.markFocus = markFocus;
    render::setLitColors(out.view.uniforms, applied.litColors);
    // The picture's own section, planes or axis cuts, else the focus's.
    render::Section section;
    if (options.section_planes != nullptr && options.section_plane_count > 0) {
        if (options.section_plane_count > kMaxSectionPlanes) {
            error = "A section has at most six planes.";
            return false;
        }
        for (u32 p = 0; p < options.section_plane_count; ++p) {
            const GeoPlane& plane = options.section_planes[p];
            if (!section.addPlane(
                    simd_make_double3(plane.point[0], plane.point[1], plane.point[2]),
                    simd_make_double3(plane.normal[0], plane.normal[1], plane.normal[2]))) {
                error = "A section plane's normal is zero or not a number.";
                return false;
            }
        }
    } else {
        for (int axis = 0; axis < 3; ++axis) {
            section.enabled[axis] = options.section.enabled[axis];
            section.position[axis] = options.section.position[axis];
            section.flip[axis] = options.section.flip[axis];
        }
        if (!section.any()) {
            section = picture.section();
        }
    }
    // Across the whole file, as the live view places it, whatever is isolated.
    render::applySection(section, *sceneBounds, out.view.uniforms);
    render::OverlayLayout layout;
    if (looks.style().dark) {
        layout.ink = render::kOverlayInkOnDark;
    }
    // Laid out cold, with no history: the same model, view and layer give the same picture. A
    // picture has no cards; its labels keep out of the cube and scale bar where it shows them.
    annotate::LabelView labelView{
        .camera = camera,
        .viewport = viewport,
        .pixelsPerPoint = pixelsPerPoint,
        .sectionPlanes = {out.view.uniforms.sectionPlanes, out.view.uniforms.sectionPlaneCount},
        .markFocus = markFocus,
        .markHover = 0,
        .focusDrawn = false,
        .style = looks.settings().style,
        .styleData = &looks.style(),
        .insets = {},
        .keepOut = options.overlay ? render::overlayAreas(viewport, pixelsPerPoint, layout)
                                   : std::array<simd_float4, 2>{},
        .detail = nullptr};
    // The focused item's detail view, or its place's, as the live view shows it.
    std::optional<annotate::DetailPlacement> detail;
    if (const std::optional<annotate::DetailView> given = picture.detail()) {
        detail = annotate::placeDetail(*given, labelView);
    }
    if (detail) {
        labelView.detail = &*detail;
        out.detail =
            render::detailFrame(out.view, detail->camera, detail->rect, marks.reach(bounds));
    }
    const annotate::LabelLayout labels = annotate::layoutLabels(marks, labelView);
    if (options.check_layout != GeoLayoutCheckNone &&
        (options.annotations != nullptr || options.drawings != nullptr)) {
        const annotate::LayoutProblems problems = annotate::checkLayout(marks, labelView, labels);
        std::optional<annotate::Steadiness> steadiness;
        if (options.check_layout == GeoLayoutCheckSteadiness) {
            steadiness = annotate::checkSteadiness(marks, labelView);
        }
        std::optional<annotate::FocusSeen> seen;
        if (picture.focused()) {
            seen = annotate::checkFocus(
                marks, labelView, labels,
                markFocus != 0 && markFocus != kMarkFocusElsewhere ? markFocus - 1 : ~0u, focusBox);
        }
        out.layoutReport = annotate::layoutProblemsJson(
            problems, steadiness ? &*steadiness : nullptr, seen ? &*seen : nullptr);
        out.inks = annotate::inkBoxes(marks, labels);
    }
    backend.syncLabels(labels.glyphs); // none takes away a picture before's
    out.overlay = render::makeOverlay(camera, viewport, out.view.uniforms.viewRotation,
                                      pixelsPerPoint, backend.glyphAdvance(), 0, layout);
    return true;
}

} // namespace geo::engine

GeoRenderOptions geo_default_render_options(void) {
    return {.width = 1600,
            .height = 1000,
            .azimuth_degrees = 35.0,
            .elevation_degrees = 25.0,
            .perspective = false,
            .overlay = true,
            .look = geo_default_look(),
            .section = {},
            .isolate = nullptr,
            .pixels_per_point = 2.0f,
            .line_scale = 1.0f,
            .first_color = -1,
            .transparent = false,
            .world_per_pixel = 0.0,
            .supersample = 1,
            .triangles = false,
            .annotations = nullptr,
            .annotations_length = 0,
            .focus = nullptr,
            .focus_context = GeoFocusQuiet,
            .focus_place = 0,
            .section_planes = nullptr,
            .section_plane_count = 0,
            .pack_meshes = nullptr,
            .pack_meshes_context = nullptr,
            .check_layout = GeoLayoutCheckNone,
            .drawings = nullptr,
            .drawings_length = 0,
            .appearances = nullptr,
            .appearances_length = 0,
            .style_data = nullptr,
            .style_data_length = 0};
}
