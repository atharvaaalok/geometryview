// Fuzzes extensions' drawings (ADR 0023, "Drawing"; annotate/drawings.h). draw.set's params come
// from programs GeometryView does not run: any bytes must read within limits or be refused, and
// whatever reads must build into marks whose strokes name items and patterns that exist, at finite
// places, and lay out as text that is finite and on the view. Meshes go into one request with a
// layer's, which reads back whole.
#include "annotate/drawings.h"
#include "annotate/layout.h"
#include "annotate/strokes.h"
#include "format/mesh_request.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

using namespace geo;

namespace {

bool finite(const simd_float4& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    annotate::DrawingLimits limits;
    limits.items = 2000; // small enough to run quickly, large enough to pass
    limits.points = 20000;
    limits.triangles = 20000;
    limits.texts = 200;
    std::vector<annotate::Drawing> given;
    std::string error;
    if (!text.empty() && text[0] == '[') {
        if (!annotate::readDrawings(text, given, error, limits)) {
            return 0;
        }
    } else {
        annotate::Drawing one;
        if (!annotate::readDrawing(text, one, error, limits)) {
            return 0;
        }
        given.push_back(std::move(one));
    }
    const scene::Scene scene;
    annotate::Drawings drawings;
    for (annotate::Drawing& drawing : given) {
        (void)drawings.set(drawing.id.size() % 2 == 0 ? "a" : "b", std::move(drawing), scene);
    }
    // Half the time, a layer's mesh before the drawings'.
    annotate::Marks marks;
    if (size % 2 == 1) {
        annotate::MeshRequestWriter kit;
        const std::array<annotate::Point, 3> points = {{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}};
        const std::array<u32, 3> triangle = {0, 1, 2};
        const std::array<annotate::Frame, 1> identity = {{{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}}};
        kit.add(points, triangle, identity);
        marks.meshRequest = kit.write();
        marks.items.push_back({0, 0, std::nullopt, {}});
        marks.meshes.push_back(
            {0, annotate::Tone::Note, 1, std::nullopt, 1.0f, annotate::MarkMesh::kNoField});
    }
    const usize kitItems = marks.items.size();
    std::vector<annotate::DrawnItem> items;
    drawings.build(scene, marks, items);
    if (kitItems + items.size() != marks.items.size()) {
        __builtin_trap();
    }
    if (!marks.meshes.empty()) {
        format::MeshRequest request;
        if (!format::readMeshRequest(marks.meshRequest, request, error) ||
            request.meshes.size() != marks.meshes.size()) {
            std::fprintf(stderr, "meshes: %zu asked, %s\n", marks.meshes.size(), error.c_str());
            __builtin_trap();
        }
    }
    for (const annotate::MarkMesh& mesh : marks.meshes) {
        if (mesh.mark >= marks.items.size() || mesh.placements == 0 ||
            !(mesh.opacity >= 0.0f && mesh.opacity <= 1.0f) ||
            (mesh.field != annotate::MarkMesh::kNoField && mesh.field >= marks.fields.size())) {
            __builtin_trap();
        }
    }
    for (const MarkSegment& s : marks.segments) {
        const u32 pattern = s.look & kMarkPatternMask;
        if (s.mark >= marks.items.size() || pattern > marks.patterns.size() || !finite(s.a) ||
            !finite(s.b)) {
            std::fprintf(stderr, "segment: mark %u of %zu, pattern %u of %zu\n", s.mark,
                         marks.items.size(), pattern, marks.patterns.size());
            __builtin_trap();
        }
    }
    for (const annotate::MarkField& field : marks.fields) {
        if (!(field.low <= field.high) || !std::isfinite(field.low) || !std::isfinite(field.high)) {
            __builtin_trap();
        }
    }
    for (const MarkPattern& p : marks.patterns) {
        if (!std::isfinite(p.period) || p.period <= 0.0f) {
            __builtin_trap();
        }
    }
    std::vector<MarkSegment> scratch;
    if (marks.uploaded(scratch).size() != marks.patterns.size() + marks.segments.size()) {
        __builtin_trap();
    }

    // Laid out on a view: every glyph finite, every hit an item there is.
    annotate::LabelView view;
    view.viewport = {400, 300};
    view.pixelsPerPoint = 2.0f;
    view.camera.lookAt(simd_make_double3(0, -100, 0), simd_make_double3(0, 0, 0),
                       simd_make_double3(0, 0, 1));
    const annotate::LabelLayout laid = annotate::layoutLabels(marks, view);
    for (const LabelGlyph& glyph : laid.glyphs) {
        if (!std::isfinite(glyph.origin.x) || !std::isfinite(glyph.origin.y) ||
            !std::isfinite(glyph.scale)) {
            __builtin_trap();
        }
    }
    for (const annotate::LabelHit& hit : laid.hits) {
        if (hit.mark >= marks.items.size() || !finite(hit.rect)) {
            __builtin_trap();
        }
    }
    return 0;
}
