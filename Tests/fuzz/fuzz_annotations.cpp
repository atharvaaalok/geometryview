// Fuzzes annotation layers, which come from programs GeometryView does not control: any bytes must
// read as a layer or be refused, and whatever reads must resolve against a model safely, and its
// dimensions' text be set as glyphs.
#include "annotate/layer.h"
#include "render/labels.h"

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
    return sum == usize(-1) ? 1 : 0;
}
