// The geometry queries (ADR 0023, X10; Docs/api/protocol-2.md, "Scene") over what a scene has
// open, for whoever answers them: the core, for programs, and gcli, for its command line. A query
// is read from its params, names the bodies it needs, and is answered once each is decoded, from
// its records in memory or from bytes read at the ranges its cache file holds them.
#pragma once

#include "annotate/address.h"
#include "base/types.h"
#include "math/geometry.h"
#include "model/body_mesh.h"
#include "scene/scene.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace geo::engine {

/// The most triangles one query reads: the drawings' room.
inline constexpr u64 kQueryTriangles = 4'000'000;
/// The largest answer: a message's.
inline constexpr usize kQueryAnswerBytes = 16u << 20;

/// The protocol's error answer: {"error": {"code", "message"}}.
std::string queryError(int code, std::string_view message);

/// A query as read from its params, and the bodies it reads.
struct SceneQuery {
    enum class Kind : u8 { Box, Faces, Mesh, Distance, Normal, At };
    struct Body {
        u32 document = 0;
        u32 definition = 0;
        const format::DefinitionRecord* record = nullptr;
        const scene::Segment* segment = nullptr;
        std::array<std::vector<u8>, 4>
            bytes; // read at its ranges: points, high bits, triangles, faces
        model::BodyMesh mesh;
        bool ready = false;
    };
    struct Side {
        u32 document = 0;
        annotate::Target target;
        std::vector<u32> occurrences;
    };

    Kind kind = Kind::Box;
    std::vector<Body> bodies;

    u32 document = 0;
    std::vector<u32> nodes;  // asked of, in order
    std::vector<bool> exact; // a box's: whether its points are read
    bool base64 = false;
    std::array<Side, 2> sides;
    double x = 0.0, y = 0.0; // scene.at's, in points, for its asker to pick at
    u32 occurrence = 0;      // the normal's
    u32 face = 0;
    Vec3 point{};
    std::string pick; // the pick's answer, to which the normal is added

    /// Adds the body a definition draws, once.
    void need(u32 document, u32 definition);
    /// A body's mesh, once decoded.
    const model::BodyMesh* meshOf(u32 document, u32 definition) const;
};

/// Reads `method` and its params against what `scene` has open, into `out`. False, with `error`
/// the answer to send, where they ask for nothing it can answer. scene.at is read as Kind::At, its
/// x and y, for the asker to pick there and then ask normalQuery.
bool readQuery(const scene::Scene& scene, std::string_view method, std::string_view params,
               SceneQuery& out, std::string& error);

/// Finds a body's records: decoded at once where they are in memory (`body.ready`), else where its
/// cache file holds them, the finest level it does (`ranges`), for the bytes to be read into
/// `body.bytes` and given to decodeRead. False, with `error` the answer, where neither is.
bool findBody(const scene::Scene& scene, SceneQuery::Body& body,
              std::optional<model::BodyRanges>& ranges, std::string& error);

/// Decodes a body from the bytes read at its ranges.
bool decodeRead(SceneQuery::Body& body, std::string& error);

/// The answer, once every body the query needs is ready: its result, or an error.
std::string answerSceneQuery(const scene::Scene& scene, const SceneQuery& query);

/// scene.at's second half: the query for the surface's normal under a pick's point, its answer
/// being `pick` with the normal added. False where the pick is of no part's surface, when the pick
/// is the answer as it is.
bool normalQuery(const scene::Scene& scene, const std::string& pick, SceneQuery& out);

} // namespace geo::engine
