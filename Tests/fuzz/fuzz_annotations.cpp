// Fuzzes annotation layers, which come from programs GeometryView does not control: any bytes must
// read as a layer or be refused, and whatever reads must resolve against a model safely, its
// dimensions' text be set as glyphs, its pins, labels and values be laid out, for a view and as
// that view turns, and each item's detail card be laid out inside its width.
#include "annotate/detail.h"
#include "annotate/layer.h"
#include "annotate/layout.h"
#include "annotate/marks.h"
#include "render/labels.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

using namespace geo;
using namespace geo::format;

namespace {

// A root (#1) with two parts placed by usages #10 and #11 of product #5, each one body of solid #30
// with three faces (#31 to #33).
struct Fixture {
    std::array<NodeRecord, 3> nodes{};
    std::array<OccurrenceRecord, 2> occurrences{};
    std::array<DefinitionInfo, 1> definitions{};
    std::array<u32, 1> sources{30};
    std::array<UsageRun, 1> usages{{{11, 5}}};
    std::array<FaceRecord, 3> faces{{{31, 0}, {32, 0}, {33, 0}}};
    std::string strings = "rigpinpin";
    std::array<ModelInfo, 1> info{};
    SegmentView view;

    Fixture() {
        info[0].flags = kModelSourceIds | kModelFaceIds;
        nodes[0] = {kNoParent, 3, 0, 2, 0, 3, u32(NodeKind::Assembly), 1};
        nodes[1] = {0, 2, 0, 1, 3, 3, u32(NodeKind::Part), 10};
        nodes[2] = {0, 3, 1, 2, 6, 3, u32(NodeKind::Part), 11};
        for (u32 o = 0; o < 2; ++o) {
            occurrences[o].node = o + 1;
            occurrences[o].sourceId = 30;
        }
        definitions[0].faceCount = 3;
        view.modelInfo = info;
        view.nodes = nodes;
        view.occurrences = occurrences;
        view.definitionInfos = definitions;
        view.definitionSources = sources;
        view.usages = usages;
        view.strings = std::span<const char>(strings.data(), strings.size());
    }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static const Fixture fixture;
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    annotate::Layer layer;
    std::string error;
    if (!annotate::readLayer(text, layer, error)) {
        return 0;
    }
    const annotate::Addresses addresses(fixture.view);
    const annotate::FaceRecords records = [&](u32) {
        return std::span<const FaceRecord>(fixture.faces);
    };
    const annotate::Report report = annotate::resolveLayer(
        layer, addresses, annotate::madeForAnother(layer, {"rig.step", 100, std::nullopt}),
        records);
    usize sum = report.count(annotate::Status::Ok);
    std::vector<LabelGlyph> glyphs;
    for (const annotate::Item& item : layer.items) {
        sum += usize(item.markTone());
        for (const annotate::Shape& shape : item.shapes) {
            if (shape.kind == annotate::Shape::Kind::Dimension) {
                const std::vector<u32> text = render::codePoints(shape.text);
                sum += render::setLabelText(text, {10, 20}, 22, 0xFF0000FFu, 0xFFFFFFFFu, glyphs);
            }
        }
    }
    sum += glyphs.size();

    // Pins where items give anchors, with their labels, and dimensions' values, laid out for a view
    // that turns a little each layout, and once as a picture.
    const auto vec = [](const annotate::Point& p) { return simd_make_double3(p[0], p[1], p[2]); };
    annotate::Marks marks;
    for (u32 i = 0; i < layer.items.size(); ++i) {
        const annotate::Item& item = layer.items[i];
        marks.items.push_back({0, i, std::nullopt, item.show});
        std::vector<u32> label = render::codePoints(item.label);
        label.resize(std::min<usize>(label.size(), annotate::kPinLabelLength));
        if (item.anchor) {
            marks.pins.push_back({vec(*item.anchor), label, i, item.markTone()});
        }
        // A pin at each place's frame, one item's many pins together, as at its placements.
        for (const annotate::Place& place : item.places) {
            if (place.view.frame) {
                marks.pins.push_back(
                    {(vec(place.view.frame->min) + vec(place.view.frame->max)) * 0.5, label, i,
                     item.markTone()});
            }
        }
        for (const annotate::Shape& shape : item.shapes) {
            if (shape.kind == annotate::Shape::Kind::Dimension && shape.points.size() == 2) {
                marks.texts.push_back({vec(shape.points[0]), vec(shape.points[1]),
                                       render::codePoints(shape.text), i, item.markTone()});
            }
        }
    }
    annotate::LabelView view;
    view.viewport = {640, 400};
    view.pixelsPerPoint = 2.0f;
    view.insets = {120, 0, 0, 40};
    view.keepOut[0] = simd_make_float4(560, 0, 640, 80);
    view.markFocus = layer.items.empty() ? 0 : 1;
    annotate::LabelHistory history;
    for (int turn = 0; turn < 3; ++turn) {
        view.camera.perspective = turn == 1;
        view.camera.position = simd_make_double3(300.0 - 40.0 * turn, -200.0, 150.0);
        view.camera.orientation = simd_quaternion(0.36 + 0.01 * turn, 0.48, 0.64, 0.48);
        const annotate::LabelLayout layout = annotate::layoutLabels(marks, view, &history);
        sum += layout.glyphs.size() + layout.hits.size();
        if (const annotate::LabelHit* hit = layout.hitAt(320, 200)) {
            sum += hit->count;
        }
    }
    sum += annotate::layoutLabels(marks, view).glyphs.size();
    // With nothing focused, and with a focus that has no marks: each item as its disclosure says.
    for (const u32 focus : {0u, u32(kMarkFocusElsewhere)}) {
        view.markFocus = focus;
        view.markHover = layer.items.size() > 1 ? 2 : 0;
        sum += annotate::layoutLabels(marks, view).glyphs.size();
    }

    // Each item's detail card, as its focus shows it, its label standing for what it names: every
    // line inside the card, whatever bytes its text holds.
    gallery::Display card;
    for (u32 i = 0; i < std::min<usize>(layer.items.size(), 64); ++i) {
        const annotate::Item& item = layer.items[i];
        annotate::Detail detail{.tone = item.markTone(),
                                .layer = layer.title,
                                .index = i + 1,
                                .count = u32(layer.items.size()),
                                .title = item.title,
                                .body = item.body,
                                .facts = item.facts,
                                .placement = i % 3,
                                .placements = 2,
                                .given = !item.places.empty(),
                                .placeTitle =
                                    item.places.empty() ? std::string_view() : item.places[0].title,
                                .names = {{item.markTone(), item.label, i % 2 == 1}},
                                .moreNames = i % 4};
        card.clear();
        sum += usize(annotate::layoutDetail(detail, render::StyleName::Blueprint,
                                            annotate::kDetailWidth, card));
        sum += annotate::factsText(item.facts).size();
        for (const GeoGalleryItem& line : card.items()) {
            if (!(line.x >= 0.0f && line.x + line.width <= annotate::kDetailWidth + 0.01f)) {
                __builtin_trap();
            }
        }
    }
    return sum == usize(-1) ? 1 : 0;
}
