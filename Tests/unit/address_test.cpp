// Addresses name a model's nodes and faces as the file names them (ADR 0020, decision 4). These
// tests read the model a real import writes, so they check the importer's ids, the cache format
// and the resolver together. They are portable: faces are checked against the face records the
// importer would write, built here as it builds them.
#include "annotate/address.h"
#include "base/time.h"
#include "cache/blob_writer.h"
#include "format/blob.h"
#include "step/definitions.h"
#include "step/part21.h"
#include "step/slicing.h"
#include "step/step_import.h"
#include "step/structure.h"
#include "step_fixture.h"

#include <algorithm>
#include <doctest/doctest.h>
#include <format>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

using namespace geo;
using annotate::Addresses;
using annotate::NameStep;
using annotate::Resolution;
using annotate::Status;
using annotate::Target;

namespace {

// A rig with a sub-assembly placed twice, two products whose boxes are identical but separate
// solids (so they share one definition), a part with two bodies, and a part whose one box is mapped
// three times. Ids are kept, to check that the model names what the file names.
struct Rig {
    std::string text;
    int rig = 0, arm = 0, pin = 0, left = 0, right = 0, twin = 0, pattern = 0;
    int armA = 0, armB = 0, pinA = 0, pinB = 0, leftUsage = 0, rightUsage = 0, twinUsage = 0,
        patternUsage = 0;
    std::vector<int> mappedItems;

    Rig() {
        test::StepWriter writer;
        rig = writer.assembly("rig");
        arm = writer.assembly("arm");
        const int pinShape = writer.box({0, 0, 0}, {1, 1, 4});
        pin = writer.part("pin", pinShape);
        pinA = writer.place(arm, pin, pinShape, {0, 0, 0});
        pinB = writer.place(arm, pin, pinShape, {3, 0, 0});
        armA = writer.place(rig, arm, writer.representationOf(arm), {0, 10, 0});
        armB = writer.place(rig, arm, writer.representationOf(arm), {0, 20, 0});

        const int leftShape = writer.box({0, 0, 0}, {1, 2, 3});
        const int rightShape = writer.box({0, 0, 0}, {1, 2, 3});
        left = writer.part("left", leftShape);
        right = writer.part("right", rightShape);
        leftUsage = writer.place(rig, left, leftShape, {10, 0, 0});
        rightUsage = writer.place(rig, right, rightShape, {20, 0, 0});

        const int twinShape = writer.boxes(
            {{{0, 0, 0}, {1, 1, 1}, false, "upper"}, {{0, 0, 2}, {1, 1, 3}, false, "lower"}});
        twin = writer.part("twin", twinShape);
        twinUsage = writer.place(rig, twin, twinShape, {30, 0, 0});

        const int unit = writer.box({0, 0, 0}, {2, 2, 2});
        const int patternShape =
            writer.mapped(unit, {{0, 0, 0}, {5, 0, 0}, {10, 0, 0}}, &mappedItems);
        pattern = writer.part("pattern", patternShape);
        patternUsage = writer.place(rig, pattern, patternShape, {40, 0, 0});
        text = writer.text();
    }
};

// A model as a structure-only import writes it, kept in memory and parsed as a viewer would.
struct Model {
    std::vector<u8> bytes;
    format::SegmentView view;

    explicit Model(const std::string& text) {
        char path[] = "/tmp/geoaddressXXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        import::StepImport importer;
        import::StepOptions options;
        options.structureOnly = true;
        import::StepStats stats;
        std::string error;
        REQUIRE_MESSAGE(importer.begin({reinterpret_cast<const u8*>(text.data()), text.size()}, fd,
                                       nullptr, options, stats, error),
                        error);
        REQUIRE_FALSE(importer.needsWholeFile());
        REQUIRE_MESSAGE(importer.finishStructure(error), error);
        bytes.resize(usize(lseek(fd, 0, SEEK_END)));
        REQUIRE(pread(fd, bytes.data(), bytes.size(), 0) == ssize_t(bytes.size()));
        close(fd);
        unlink(path);
        std::span<const format::SegmentEntry> segments;
        REQUIRE_MESSAGE(format::parseHeader(bytes, segments, error), error);
        for (const format::SegmentEntry& entry : segments) {
            const std::span<const u8> segment =
                std::span<const u8>(bytes).subspan(usize(entry.offset), usize(entry.size));
            REQUIRE_MESSAGE(format::parseSegment(segment, view, error), error);
            if (view.hasModel()) {
                return;
            }
        }
        FAIL("no model");
    }

    u32 nodeNamed(std::string_view name) const {
        for (u32 n = 0; n < view.nodes.size(); ++n) {
            const format::NodeRecord& row = view.nodes[n];
            if (std::string_view(view.strings.data() + row.nameOffset, row.nameLength) == name) {
                return n;
            }
        }
        FAIL("no node named ", name);
        return 0;
    }
};

// Each definition's face records, as the importer writes them with its geometry.
struct Faces {
    std::string text;
    std::vector<u8> scratch;
    import::step::Part21 index;
    import::step::Structure structure;
    import::step::Definitions definitions;
    std::vector<std::vector<format::FaceRecord>> records;

    explicit Faces(std::string file) : text(std::move(file)) {
        std::string error;
        REQUIRE(import::step::indexPart21({reinterpret_cast<const u8*>(text.data()), text.size()},
                                          index, scratch, error));
        structure = import::step::readStructure(index);
        definitions = import::step::buildDefinitions(index, structure);
        for (const import::step::Definition& d : definitions.items) {
            std::vector<format::FaceRecord>& out = records.emplace_back();
            for (u32 f = 0; f < d.faceCount; ++f) {
                out.push_back({index.ids[definitions.faces[d.firstFace + f].record], 0});
            }
        }
    }

    annotate::FaceRecords reader() const {
        return [this](u32 definition) {
            return std::span<const format::FaceRecord>(records[definition]);
        };
    }

    /// A body's face ids, in file order, by its solid's id.
    std::vector<u32> faceIdsOf(u32 solid) const {
        for (const import::step::Body& body : structure.bodies) {
            if (index.ids[body.record] == solid) {
                std::vector<u32> ids;
                for (u32 f = 0; f < body.faceCount; ++f) {
                    ids.push_back(index.ids[structure.faces[body.firstFace + f].record]);
                }
                return ids;
            }
        }
        FAIL("no solid #", solid);
        return {};
    }
};

// A model written as an importer would write it, and parsed back.
struct Written {
    std::vector<u8> bytes;
    format::SegmentView view;

    explicit Written(const import::ModelData& data) {
        char path[] = "/tmp/geoaddressXXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        import::BlobStream stream(fd, nullptr);
        REQUIRE(stream.writeModel(data));
        REQUIRE(stream.finish({}));
        bytes.resize(usize(lseek(fd, 0, SEEK_END)));
        REQUIRE(pread(fd, bytes.data(), bytes.size(), 0) == ssize_t(bytes.size()));
        close(fd);
        unlink(path);
        std::span<const format::SegmentEntry> segments;
        std::string error;
        REQUIRE(format::parseHeader(bytes, segments, error));
        const std::span<const u8> segment =
            std::span<const u8>(bytes).subspan(usize(segments[0].offset), usize(segments[0].size));
        REQUIRE_MESSAGE(format::parseSegment(segment, view, error), error);
    }
};

std::vector<u32> ids(std::initializer_list<int> values) {
    return {values.begin(), values.end()};
}

Target pathTarget(std::vector<u32> path, std::vector<u32> faces = {}) {
    Target target;
    target.form = Target::Form::Occurrence;
    target.path = std::move(path);
    target.faces = std::move(faces);
    return target;
}

// Exchanges two ids throughout a STEP file, as a writer numbering its records differently would.
std::string swapIds(const std::string& text, u32 a, u32 b) {
    const std::regex reference("#([0-9]+)");
    std::string out;
    std::sregex_iterator it(text.begin(), text.end(), reference), end;
    usize at = 0;
    for (; it != end; ++it) {
        const u32 id = u32(std::stoul((*it)[1]));
        out.append(text, at, usize(it->position()) - at);
        out += std::format("#{}", id == a ? b : id == b ? a : id);
        at = usize(it->position() + it->length());
    }
    out.append(text, at);
    return out;
}

} // namespace

TEST_CASE("every node's address names it, and it alone") {
    const Rig rig;
    const Model model(rig.text);
    const Addresses addresses(model.view);
    REQUIRE(addresses.hasSourceIds());
    REQUIRE(addresses.hasFaceIds());
    std::set<std::vector<u32>> seen;
    for (u32 n = 0; n < model.view.nodes.size(); ++n) {
        const std::vector<u32> path = addresses.pathOf(n);
        REQUIRE_FALSE(path.empty());
        CHECK(seen.insert(path).second);
        const Resolution found = addresses.byPath(path);
        REQUIRE_MESSAGE(found.status == Status::Ok, "node ", n);
        CHECK(found.nodes == std::vector<u32>{n});
    }
}

TEST_CASE("a node's address is the ids of what placed it, from its root") {
    const Rig rig;
    const Model model(rig.text);
    const Addresses addresses(model.view);
    // The root is its product definition, each component its usage.
    CHECK(addresses.pathOf(model.nodeNamed("rig")) == ids({rig.rig}));
    CHECK(addresses.pathOf(model.nodeNamed("left")) == ids({rig.rig, rig.leftUsage}));
    // The sub-assembly is placed twice, so its pins have four distinct addresses.
    for (const int arm : {rig.armA, rig.armB}) {
        for (const int pin : {rig.pinA, rig.pinB}) {
            const Resolution found = addresses.byPath(ids({rig.rig, arm, pin}));
            REQUIRE(found.status == Status::Ok);
            const format::NodeRecord& row = model.view.nodes[found.nodes[0]];
            CHECK(std::string_view(model.view.strings.data() + row.nameOffset, row.nameLength) ==
                  "pin");
        }
    }
    // A body placed through a mapped item is named by the item.
    const Resolution mapped =
        addresses.byPath(ids({rig.rig, rig.patternUsage, rig.mappedItems[1]}));
    REQUIRE(mapped.status == Status::Ok);
    const format::NodeRecord& body = model.view.nodes[mapped.nodes[0]];
    CHECK(body.kind == u32(format::NodeKind::Body));
    CHECK(model.view.occurrences[body.firstOccurrence].transform[9] == doctest::Approx(45));
}

TEST_CASE("a solid names its body, unless the part places it more than once") {
    const Rig rig;
    const Model model(rig.text);
    const Addresses addresses(model.view);
    // The twin part's two bodies have rows of their own, named by their solids.
    const u32 twin = model.nodeNamed("twin");
    const std::vector<u32> upper = addresses.pathOf(twin + 1);
    REQUIRE(upper.size() == 3);
    CHECK(model.view.occurrences[model.view.nodes[twin + 1].firstOccurrence].sourceId == upper[2]);
    // The pattern's one solid is mapped three times: by the solid alone, that is ambiguous.
    const u32 solid =
        model.view.occurrences[model.view.nodes[model.nodeNamed("pattern")].firstOccurrence]
            .sourceId;
    const Resolution three = addresses.byPath(ids({rig.rig, rig.patternUsage, int(solid)}));
    CHECK(three.status == Status::Ambiguous);
    CHECK(three.count == 3);
    CHECK(three.step == 2);
    CHECK(three.nodes.empty());
}

TEST_CASE("a part whose one body has no row is also named with its solid at the end") {
    const Rig rig;
    const Model model(rig.text);
    const Addresses addresses(model.view);
    const u32 left = model.nodeNamed("left");
    const u32 solid = model.view.occurrences[model.view.nodes[left].firstOccurrence].sourceId;
    const Resolution found = addresses.byPath(ids({rig.rig, rig.leftUsage, int(solid)}));
    REQUIRE(found.status == Status::Ok);
    CHECK(found.nodes == std::vector<u32>{left});
    // But not with any other id there.
    const Resolution wrong = addresses.byPath(ids({rig.rig, rig.leftUsage, rig.rightUsage}));
    CHECK(wrong.status == Status::Missing);
    CHECK(wrong.step == 2);
}

TEST_CASE("a path that leads nowhere says where it failed") {
    const Rig rig;
    const Model model(rig.text);
    const Addresses addresses(model.view);
    const Resolution root = addresses.byPath(ids({rig.leftUsage}));
    CHECK(root.status == Status::Missing);
    CHECK(root.step == 0);
    const Resolution deep = addresses.byPath(ids({rig.rig, rig.armA, 999999}));
    CHECK(deep.status == Status::Missing);
    CHECK(deep.step == 2);
    CHECK(addresses.resolve(pathTarget(ids({rig.rig, 999999})), true).status == Status::Stale);
    CHECK(addresses.byPath({}).status == Status::Missing);
}

TEST_CASE("a part names every placement of it: a product by its definition, a solid by its id") {
    const Rig rig;
    const Model model(rig.text);
    const Addresses addresses(model.view);
    CHECK(addresses.productOfUsage(u32(rig.pinA)) == u32(rig.pin));
    CHECK(addresses.productOfUsage(u32(rig.armB)) == u32(rig.arm));
    CHECK(addresses.productOfUsage(999999) == 0); // past every usage

    const Resolution pins = addresses.byPart(u32(rig.pin));
    REQUIRE(pins.status == Status::Ok);
    CHECK(pins.nodes.size() == 4);
    const Resolution arms = addresses.byPart(u32(rig.arm));
    CHECK(arms.nodes.size() == 2);
    CHECK(addresses.byPart(u32(rig.rig)).nodes == std::vector<u32>{0});

    // Left's and right's boxes share a definition, but each solid names only its own product.
    const u32 left = model.nodeNamed("left");
    const u32 leftSolid = model.view.occurrences[model.view.nodes[left].firstOccurrence].sourceId;
    CHECK(addresses.byPart(leftSolid).nodes == std::vector<u32>{left});
    CHECK(addresses.byPart(999999).status == Status::Missing);
}

TEST_CASE("names name a node, with a number among siblings of the same name") {
    const Rig rig;
    const Model model(rig.text);
    const Addresses addresses(model.view);
    const auto names = [](std::vector<NameStep> steps) { return steps; };
    const Resolution both = addresses.byNames(names({{"rig"}, {"arm"}}));
    CHECK(both.status == Status::Ambiguous);
    CHECK(both.count == 2);
    CHECK(both.step == 1);
    const Resolution second = addresses.byNames(names({{"rig"}, {"arm", 1}, {"pin", 0}}));
    REQUIRE(second.status == Status::Ok);
    CHECK(addresses.pathOf(second.nodes[0]) == ids({rig.rig, rig.armB, rig.pinA}));
    CHECK(addresses.byNames(names({{"rig"}, {"left"}})).nodes ==
          std::vector<u32>{model.nodeNamed("left")});
    const Resolution none = addresses.byNames(names({{"rig"}, {"arm", 2}}));
    CHECK(none.status == Status::Missing);
    CHECK(none.count == 2);
    CHECK(addresses.byNames(names({{"Rig"}})).status == Status::Missing); // names are exact
}

TEST_CASE("faces are named by their ids, on bodies merged into another's definition too") {
    const Rig rig;
    const Model model(rig.text);
    const Faces faces(rig.text);
    const Addresses addresses(model.view);
    const u32 left = model.nodeNamed("left"), right = model.nodeNamed("right");
    const format::OccurrenceRecord& leftBody =
        model.view.occurrences[model.view.nodes[left].firstOccurrence];
    const format::OccurrenceRecord& rightBody =
        model.view.occurrences[model.view.nodes[right].firstOccurrence];
    REQUIRE(leftBody.definition == rightBody.definition);
    // The fixture writes the second box after the first, so its ids are a shift: no table needed.
    CHECK(model.view.bodyFaces.empty());
    CHECK(model.view.definitionSources[leftBody.definition] == leftBody.sourceId);

    for (const u32 node : {left, right}) {
        const u32 solid = model.view.occurrences[model.view.nodes[node].firstOccurrence].sourceId;
        const std::vector<u32> own = faces.faceIdsOf(solid);
        REQUIRE(own.size() == 6);
        for (const u32 face : own) {
            const Resolution found = addresses.resolve(pathTarget(addresses.pathOf(node), {face}),
                                                       false, faces.reader());
            REQUIRE(found.status == Status::Ok);
            REQUIRE(found.faces.size() == 1);
            // The face found is the one with that id: the definition's face at that slot, shifted.
            const u32 slot = found.faces[0].face;
            CHECK(faces.records[leftBody.definition][slot].sourceId + (solid - leftBody.sourceId) ==
                  face);
        }
    }
    // Right's face ids are not left's.
    const u32 leftFace = faces.faceIdsOf(leftBody.sourceId)[0];
    const Resolution wrong =
        addresses.resolve(pathTarget(addresses.pathOf(right), {leftFace}), false, faces.reader());
    CHECK(wrong.status == Status::Missing);
    CHECK(wrong.missingFaces == std::vector<u32>{leftFace});
    CHECK(wrong.faces.empty());
}

TEST_CASE("a merged body whose ids are not a shift keeps a table of its own") {
    const Rig rig;
    // Renumber two of right's faces, so its ids are no longer left's shifted.
    const Model original(rig.text);
    const u32 rightSolid =
        original.view.occurrences[original.view.nodes[original.nodeNamed("right")].firstOccurrence]
            .sourceId;
    const std::vector<u32> rightFaces = Faces(rig.text).faceIdsOf(rightSolid);
    const std::string text = swapIds(rig.text, rightFaces[0], rightFaces[3]);
    const Model model(text);
    const Faces faces(text);
    const Addresses addresses(model.view);
    REQUIRE(model.view.bodyFaces.size() == 1);
    CHECK(model.view.bodyFaces[0].solid == rightSolid);

    const u32 right = model.nodeNamed("right");
    const std::vector<u32> own = faces.faceIdsOf(rightSolid);
    std::set<u32> slots;
    for (const u32 face : own) {
        const Resolution found =
            addresses.resolve(pathTarget(addresses.pathOf(right), {face}), false, faces.reader());
        REQUIRE(found.status == Status::Ok);
        REQUIRE(found.faces.size() == 1);
        slots.insert(found.faces[0].face);
        // The slot found holds this face: the table lists right's ids in the definition's order.
        const format::BodyFaces& table = model.view.bodyFaces[0];
        CHECK(model.view.faceIds[table.firstFaceId + found.faces[0].face] == face);
    }
    CHECK(slots.size() == 6);
}

TEST_CASE("a part's faces are named on every placement") {
    const Rig rig;
    const Model model(rig.text);
    const Faces faces(rig.text);
    const Addresses addresses(model.view);
    const u32 pinSolid =
        model.view.occurrences[model.view.nodes[model.nodeNamed("pin")].firstOccurrence].sourceId;
    const std::vector<u32> pinFaces = faces.faceIdsOf(pinSolid);
    Target target;
    target.form = Target::Form::Part;
    target.part = u32(rig.pin);
    target.faces = {pinFaces[2], pinFaces[4], pinFaces[2]};
    const Resolution found = addresses.resolve(target, false, faces.reader());
    REQUIRE(found.status == Status::Ok);
    CHECK(found.nodes.size() == 4);
    CHECK(found.faces.size() == 8); // two faces on four placements, asked twice counts once
}

TEST_CASE("faces wait for their geometry rather than being guessed") {
    const Rig rig;
    const Model model(rig.text);
    const Addresses addresses(model.view);
    const u32 left = model.nodeNamed("left");
    const Faces faces(rig.text);
    const u32 face =
        faces.faceIdsOf(model.view.occurrences[model.view.nodes[left].firstOccurrence].sourceId)[0];
    const Resolution found =
        addresses.resolve(pathTarget(addresses.pathOf(left), {face}), false,
                          [](u32) { return std::span<const format::FaceRecord>(); });
    // Neither found nor missing: unread, the target's parts resolved.
    CHECK(found.status == Status::Ok);
    CHECK(found.faces.empty());
    CHECK(found.missingFaces.empty());
    CHECK(found.unreadFaces == std::vector<u32>{face});
}

TEST_CASE("a model without the file's ids says so, and names still work") {
    import::ModelData data;
    data.definitions.push_back({{0, 0, 0}, {1, 1, 1}, 2, 0});
    format::OccurrenceRecord occurrence{};
    occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    data.occurrences.push_back(occurrence);
    format::NodeRecord root{};
    root.parent = format::kNoParent;
    root.subtreeEnd = 1;
    root.occurrenceEnd = 1;
    root.nameLength = 4;
    root.kind = u32(format::NodeKind::Part);
    data.nodes.push_back(root);
    data.strings = "mesh";
    const Written written(data);

    const Addresses addresses(written.view);
    CHECK_FALSE(addresses.hasSourceIds());
    CHECK(addresses.pathOf(0).empty());
    CHECK(addresses.resolve(pathTarget(ids({1}))).status == Status::Unsupported);
    Target part;
    part.form = Target::Form::Part;
    part.part = 1;
    CHECK(addresses.resolve(part).status == Status::Unsupported);
    Target named;
    named.form = Target::Form::Names;
    named.names = {{"mesh"}};
    CHECK(addresses.resolve(named).status == Status::Ok);
    named.faces = {1};
    const Resolution faces = addresses.resolve(named);
    CHECK(faces.status == Status::Unsupported);
    CHECK(faces.nodes.empty());
}

TEST_CASE("no names name the root, where there is one; an empty name, a node that has none") {
    // As an STL's only node: no name, no ids.
    const auto unnamedRoots = [](u32 roots) {
        import::ModelData data;
        data.definitions.push_back({{0, 0, 0}, {1, 1, 1}, 2, 0});
        for (u32 r = 0; r < roots; ++r) {
            format::OccurrenceRecord occurrence{};
            occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
            data.occurrences.push_back(occurrence);
            format::NodeRecord root{};
            root.parent = format::kNoParent;
            root.subtreeEnd = r + 1;
            root.firstOccurrence = r;
            root.occurrenceEnd = r + 1;
            root.kind = u32(format::NodeKind::Part);
            data.nodes.push_back(root);
        }
        return data;
    };
    Target root;
    root.form = Target::Form::Names;
    {
        const Written one(unnamedRoots(1));
        const Addresses addresses(one.view);
        const Resolution whole = addresses.resolve(root);
        REQUIRE(whole.status == Status::Ok);
        CHECK(whole.nodes == std::vector<u32>{0});
        Target unnamed = root;
        unnamed.names = {{""}};
        CHECK(addresses.resolve(unnamed).nodes == std::vector<u32>{0});
        unnamed.names = {{"mesh"}};
        CHECK(addresses.resolve(unnamed).status == Status::Missing);
    }
    const Written two(unnamedRoots(2));
    const Resolution several = Addresses(two.view).resolve(root);
    CHECK(several.status == Status::Ambiguous);
    CHECK(several.count == 2);
    CHECK(several.nodes.empty());
}

TEST_CASE("the same file imports to the same addresses") {
    const Rig rig;
    const Model first(rig.text), second(rig.text);
    const Addresses a(first.view), b(second.view);
    REQUIRE(first.view.nodes.size() == second.view.nodes.size());
    for (u32 n = 0; n < first.view.nodes.size(); ++n) {
        CHECK(a.pathOf(n) == b.pathOf(n));
    }
    CHECK(first.view.usages.size() == second.view.usages.size());
}

TEST_CASE("usages that place one product in a row take one run") {
    // A rack: one bolt placed many times in a row, as the 1M-part stress model is.
    test::StepWriter writer;
    const int rack = writer.assembly("rack");
    const int shape = writer.box({0, 0, 0}, {1, 1, 1});
    const int bolt = writer.part("bolt", shape);
    for (int i = 0; i < 50; ++i) {
        writer.place(rack, bolt, shape, {double(i), 0, 0});
    }
    const Model model(writer.text());
    REQUIRE(model.view.usages.size() == 1);
    CHECK(model.view.usages[0].product == u32(bolt));
    const Addresses addresses(model.view);
    CHECK(addresses.byPart(u32(bolt)).nodes.size() == 50);
}

TEST_CASE("ten thousand paths into a million parts resolve within the budget") {
    // As the 1M stress rack is: a root, a thousand racks, each with a thousand bolts of one part
    // and one solid. Usage ids rise in tree order, with other records' ids between them.
    constexpr u32 kRacks = 1000, kBolts = 1000, kRoot = 1, kRack = 2, kBolt = 3, kSolid = 4;
    import::ModelData data;
    data.info.flags = format::kModelSourceIds;
    data.definitions.push_back({{0, 0, 0}, {1, 1, 1}, 6, 0});
    data.definitionSources = {kSolid};
    format::NodeRecord root{};
    root.parent = format::kNoParent;
    root.subtreeEnd = 1 + kRacks * (1 + kBolts);
    root.occurrenceEnd = kRacks * kBolts;
    root.sourceId = kRoot;
    data.nodes.push_back(root);
    u32 usage = 100;
    for (u32 r = 0; r < kRacks; ++r) {
        format::NodeRecord rack{};
        rack.parent = 0;
        rack.subtreeEnd = u32(data.nodes.size()) + 1 + kBolts;
        rack.firstOccurrence = r * kBolts;
        rack.occurrenceEnd = (r + 1) * kBolts;
        rack.sourceId = usage += 3;
        data.usages.push_back({usage, kRack});
        const u32 rackNode = u32(data.nodes.size());
        data.nodes.push_back(rack);
        for (u32 b = 0; b < kBolts; ++b) {
            format::NodeRecord bolt{};
            bolt.parent = rackNode;
            bolt.subtreeEnd = u32(data.nodes.size()) + 1;
            bolt.firstOccurrence = r * kBolts + b;
            bolt.occurrenceEnd = bolt.firstOccurrence + 1;
            bolt.kind = u32(format::NodeKind::Part);
            bolt.sourceId = usage += 3;
            format::OccurrenceRecord occurrence{};
            occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, float(b), float(r), 0};
            occurrence.node = u32(data.nodes.size());
            occurrence.sourceId = kSolid;
            data.occurrences.push_back(occurrence);
            data.nodes.push_back(bolt);
        }
        data.usages.push_back({usage, kBolt});
    }
    const Written written(data);
    const u32 count = u32(written.view.nodes.size());

    // The best of five, each from a fresh index, built before the clock starts.
    double elapsed = 1e9, indexing = 1e9;
    for (int run = 0; run < 5; ++run) {
        const Addresses addresses(written.view);
        std::vector<u32> wanted;
        std::vector<std::vector<u32>> paths;
        for (u32 i = 0; i < 10000; ++i) {
            wanted.push_back(u32((u64(i) * 2654435761u) % count));
            paths.push_back(addresses.pathOf(wanted.back()));
        }
        double start = nowSeconds();
        REQUIRE(addresses.byPath(paths[0]).status == Status::Ok);
        indexing = std::min(indexing, nowSeconds() - start);
        start = nowSeconds();
        u32 right = 0;
        for (usize i = 0; i < paths.size(); ++i) {
            const Resolution found = addresses.byPath(paths[i]);
            right += found.status == Status::Ok && found.nodes[0] == wanted[i];
        }
        elapsed = std::min(elapsed, nowSeconds() - start);
        CHECK(right == 10000);
        if (run == 0) {
            CHECK(addresses.byPart(kBolt).nodes.size() == kRacks * kBolts);
            CHECK(addresses.byPart(kRack).nodes.size() == kRacks);
            CHECK(addresses.byPart(kSolid).nodes.size() == kRacks * kBolts); // the bolts again
            // A bolt's path may end in its solid; a rack is not named by its bolts' solid.
            const Resolution bolt = addresses.byPath(std::vector<u32>{kRoot, 103, 106, kSolid});
            REQUIRE(bolt.status == Status::Ok);
            CHECK(bolt.nodes == std::vector<u32>{2});
            const Resolution rack = addresses.byPath(std::vector<u32>{kRoot, 103, kSolid});
            CHECK(rack.status == Status::Missing);
            CHECK(rack.step == 2);
        }
    }
    MESSAGE(std::format("resolved 10k paths into a million parts in {:.2f} ms, after {:.1f} ms "
                        "building the index",
                        elapsed * 1e3, indexing * 1e3));
#if defined(NDEBUG) && !GEO_SANITIZED
    CHECK(elapsed < 0.005);
#endif
}
