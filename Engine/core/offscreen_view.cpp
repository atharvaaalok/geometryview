#include "core/offscreen_view.h"

#include "annotate/check.h"
#include "annotate/emphasis.h"
#include "annotate/focus.h"
#include "annotate/layout.h"
#include "annotate/marks.h"
#include "base/fmt.h"
#include "core/look_state.h"
#include "model/face_state.h"
#include "model/visibility.h"
#include "nav/camera.h"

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
bool packMeshes(const GeoRenderOptions& options, const annotate::Marks& marks, u32 markFocus,
                bool focusing, std::vector<u32> faces, std::shared_ptr<scene::Document>& out,
                model::FaceState& state, std::string& error) {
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
    // As the view shows them: by their items' disclosure, and in the context beside a focus.
    const u8 context = !focusing || options.focus_context == GeoFocusQuiet ? 0
                       : options.focus_context == GeoFocusGlass            ? kStateGhost
                                                                           : kStateHidden;
    for (const annotate::MarkMesh& mesh : marks.meshes) {
        const u8 flag =
            annotate::shownNow(marks.items[mesh.mark], mesh.mark, markFocus) != annotate::Shown::All
                ? kStateHidden
            : markFocus != mesh.mark + 1 ? context
                                         : 0;
        for (u32 p = 0; p < mesh.placements; ++p, ++o) {
            if (flag != 0) {
                state.set({o, model::Target::kWholeOccurrence}, flag, true);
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
    annotate::LayerSet layers;
    annotate::Composed toned;
    const annotate::Item* focused = nullptr;
    const annotate::Place* place = nullptr; // the focused item's, if one it gives is asked for
    std::optional<Aabb> focusBox; // what a focus fits in view
    std::optional<Aabb> placementBox; // a placement of a part it names, if one is asked for
    annotate::Marks marks;
    u32 markFocus = 0;
    std::shared_ptr<scene::Document> meshes; // the layer's, packed
    if (options.annotations != nullptr) {
        layers.setMeshesDrawn(options.pack_meshes != nullptr);
        const std::vector<annotate::OpenFile> files{{{}, true}};
        const std::optional<annotate::LayerSet::Reported> report =
            layers.set({options.annotations, options.annotations_length}, files, out.scene);
        out.annotationReport = report ? report->json : "null";
        std::optional<annotate::Focus> focus;
        for (usize l = 0; focusing && l < layers.layers().size(); ++l) {
            const std::vector<annotate::Item>& items = layers.layers()[l].layer.items;
            for (u32 i = 0; i < items.size() && !focus; ++i) {
                if (items[i].id == options.focus) {
                    focus = annotate::Focus{l, i};
                    focused = &items[i];
                }
            }
        }
        if (focusing && !focus) {
            error = std::string("The annotation layer has no item ") + options.focus + ".";
            return false;
        }
        if (options.focus_place > 0 && !focusing) {
            error = "A place needs a focus.";
            return false;
        }
        if (focus && options.focus_place > 0) {
            const u32 number = options.focus_place;
            if (number <= focused->places.size()) {
                place = &focused->places[number - 1];
                focus->place = i32(number - 1);
            } else if (focused->places.empty()) {
                const annotate::LayerSet::Shown& shown = layers.layers()[focus->layer];
                const std::vector<u32> nodes =
                    annotate::placementNodes(shown, focus->item, out.scene);
                if (number <= nodes.size()) {
                    placementBox = annotate::nodeBox(out.scene, shown.document, nodes[number - 1]);
                }
            }
            if (place == nullptr && !placementBox) {
                error = fmt("The item {} has no place {}.", options.focus, number);
                return false;
            }
        }
        toned = annotate::compose(layers, out.scene, focus ? &*focus : nullptr);
        marks = annotate::buildMarks(layers, out.scene);
        std::optional<Aabb> marked;
        if (const std::optional<u32> mark =
                focus ? marks.find(u32(focus->layer), focus->item) : std::nullopt) {
            marked = marks.items[*mark].bounds;
            markFocus = *mark + 1;
        } else if (focus) {
            markFocus = kMarkFocusElsewhere; // focused, with no marks: the rest are all aside
        }
        if (placementBox) {
            focusBox = placementBox;
        } else if (focused != nullptr) {
            focusBox = annotate::focusBox(*focused, out.scene, toned, place ? std::nullopt : marked,
                                          place);
        }
        annotate::present(state, toned,
                          {.focused = focused != nullptr,
                           .context = annotate::Context(options.focus_context),
                           .reveal = focused == nullptr || focused->reveal});
        if (!marks.meshRequest.empty() &&
            !packMeshes(options, marks, markFocus, focused != nullptr, out.scene.faceCounts(),
                        meshes, state, error)) {
            return false;
        }
    }
    // The file, then the meshes, drawn as parts are but never classified for see-through.
    scene::Scene drawn = out.scene;
    if (meshes) {
        drawn.addShared(meshes);
    }
    backend.syncScene(drawn);
    backend.syncState(state);
    backend.syncMarks(marks.segments); // none takes away a picture before's
    const float pixelsPerPoint =
        options.pixels_per_point > 0.0f ? std::clamp(options.pixels_per_point, 0.25f, 8.0f) : 2.0f;
    LookState looks;
    looks.set(lookSettings(options.look));
    looks.setRaster(
        {.pixelsPerPoint = pixelsPerPoint,
         .lineScale = options.line_scale > 0.0f ? std::min(options.line_scale, 4.0f) : 1.0f,
         .sheetAlpha = options.transparent ? 0.0f : 1.0f});
    if (options.first_color >= 0) {
        looks.setFirstColors({u32(options.first_color)});
    }
    looks.setTones(std::move(toned.tones));
    if (meshes) {
        std::vector<u8> tones;
        const bool quiet = focused != nullptr && options.focus_context == GeoFocusQuiet;
        for (const annotate::MarkMesh& mesh : marks.meshes) {
            const bool other = quiet && markFocus != mesh.mark + 1;
            tones.insert(tones.end(), mesh.placements, other ? 0 : annotate::toneCode(mesh.tone));
        }
        looks.setMeshTones(std::move(tones));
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
    if (focusBox && !placementBox) {
        annotate::lookFrom(*focused, *focusBox, camera, place);
    }
    nav::fit(camera, fitted, viewport, kFitMargin);
    if (options.world_per_pixel > 0.0 && !options.perspective) {
        camera.orthoHalfHeight = options.world_per_pixel * double(height) * 0.5;
    }
    out.worldPerPixel = 2.0 * camera.halfHeightAt(camera.focusDistance) / double(height);

    out.view = render::makeView(camera, viewport, marks.reach(bounds));
    out.view.uniforms.aoRadius = float(0.025 * simd_length(bounds.max - bounds.min));
    out.view.uniforms.aoSamples = 12;
    out.view.uniforms.markFocus = markFocus;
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
        if (!section.any() && focused != nullptr) {
            section = annotate::focusSection(*focused, place);
        }
    }
    // Across the whole file, as the live view places it, whatever is isolated.
    render::applySection(section, *sceneBounds, out.view.uniforms);
    render::OverlayLayout layout;
    if (geo_style_on_dark(options.look.style)) {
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
        .style = looks.settings().style,
        .insets = {},
        .keepOut = options.overlay ? render::overlayAreas(viewport, pixelsPerPoint, layout)
                                   : std::array<simd_float4, 2>{},
        .detail = nullptr};
    // The focused item's detail view, or its place's, as the live view shows it.
    std::optional<annotate::DetailPlacement> detail;
    if (focused != nullptr) {
        const std::optional<annotate::DetailView>& given =
            place != nullptr && place->view.detail ? place->view.detail : focused->view.detail;
        if (given) {
            detail = annotate::placeDetail(*given, labelView);
        }
    }
    if (detail) {
        labelView.detail = &*detail;
        out.detail =
            render::detailFrame(out.view, detail->camera, detail->rect, marks.reach(bounds));
    }
    const annotate::LabelLayout labels = annotate::layoutLabels(marks, labelView);
    if (options.check_layout != GeoLayoutCheckNone && options.annotations != nullptr) {
        const annotate::LayoutProblems problems = annotate::checkLayout(marks, labelView, labels);
        std::optional<annotate::Steadiness> steadiness;
        if (options.check_layout == GeoLayoutCheckSteadiness) {
            steadiness = annotate::checkSteadiness(marks, labelView);
        }
        std::optional<annotate::FocusSeen> seen;
        if (focused != nullptr) {
            seen = annotate::checkFocus(
                marks, labelView, labels,
                markFocus != 0 && markFocus != kMarkFocusElsewhere ? markFocus - 1 : ~0u, focusBox);
        }
        out.layoutReport = annotate::layoutProblemsJson(
            problems, steadiness ? &*steadiness : nullptr, seen ? &*seen : nullptr);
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
            .check_layout = GeoLayoutCheckNone};
}
