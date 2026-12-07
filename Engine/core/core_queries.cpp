// The geometry queries' part in the core (ADR 0023, X10): each read and answered by
// scene_queries, the core reading what the bodies need of a cache file that is not in memory,
// through the host, as triangle mode reads a triangle's number, and picking for scene.at. Nothing
// is kept once the answer is sent, so nothing costs while no one asks.

#include "core/core.h"
#include "core/scene_queries.h"

#include <algorithm>

namespace geo::engine {
namespace {

constexpr int kNoModel = -32004;
constexpr int kNotOffered = -32005;

} // namespace

struct Core::Query {
    u32 ask = 0;
    bool done = false;
    u32 pending = 0; // reads not yet in
    SceneQuery plan;
};

void Core::answerQuery(Query& q, const std::string& answer) {
    if (q.done) {
        return;
    }
    q.done = true;
    std::erase_if(queryReads_, [&](const QueryRead& r) { return r.query.get() == &q; });
    const u32 ask = q.ask;
    std::erase_if(queries_, [&](const std::shared_ptr<Query>& held) { return held.get() == &q; });
    emit(GeoEventAnswer, answer.c_str(), 0, GEO_NO_NODE, ask, u32(GeoAskQuery));
}

void Core::query(u32 ask, std::string_view method, std::string_view params) {
    auto q = std::make_shared<Query>();
    q->ask = ask;
    queries_.push_back(q);
    std::string error;
    if (!readQuery(scene_, method, params, q->plan, error)) {
        answerQuery(*q, error);
        return;
    }
    if (q->plan.kind == SceneQuery::Kind::At) {
        // A pick first, as GeoAskPick's, then the normal under it (normalOfPick).
        std::erase(queries_, q);
        heldPicks_.push_back({ask, q->plan.x * pixelsPerPoint_, q->plan.y * pixelsPerPoint_,
                              needsFrame_ || flight_.active() || seeThrough_ != seeThroughTarget_
                                  ? frames_ + 1
                                  : frames_,
                              true});
        answerPicks();
        if (!heldPicks_.empty()) {
            requestFrame();
        }
        return;
    }
    readQueryBodies(q);
}

void Core::readQueryBodies(const std::shared_ptr<Query>& q) {
    for (u32 b = 0; b < q->plan.bodies.size(); ++b) {
        SceneQuery::Body& body = q->plan.bodies[b];
        std::optional<model::BodyRanges> ranges;
        std::string error;
        if (!findBody(scene_, body, ranges, error)) {
            answerQuery(*q, error);
            return;
        }
        if (body.ready) {
            continue;
        }
        const std::array<model::FileRange, 4> list = {ranges->vertices, ranges->highBits,
                                                      ranges->triangles, ranges->faces};
        for (u32 range = 0; range < 4; ++range) {
            if (list[range].length == 0) {
                continue;
            }
            const u64 read = nextRead_++;
            if (list[range].length > 0xFFFFFFFFull ||
                !host_.readBytes(read, documents_[body.document].path, false, list[range].offset,
                                 u32(list[range].length))) {
                answerQuery(*q, queryError(kNotOffered, "Its cache file can't be read here."));
                return;
            }
            queryReads_.push_back({read, q, b, range});
            ++q->pending;
        }
    }
    if (q->pending == 0) {
        finishQuery(*q);
    }
}

bool Core::queryBytes(u64 read, std::optional<std::span<const u8>> bytes) {
    const auto at = std::find_if(queryReads_.begin(), queryReads_.end(),
                                 [&](const QueryRead& r) { return r.read == read; });
    if (at == queryReads_.end()) {
        return false;
    }
    const QueryRead entry = *at;
    queryReads_.erase(at);
    Query& q = *entry.query;
    if (q.done) {
        return true;
    }
    if (!bytes) {
        answerQuery(q, queryError(kNotOffered, "Its cache file could not be read."));
        return true;
    }
    q.plan.bodies[entry.body].bytes[entry.range].assign(bytes->begin(), bytes->end());
    if (--q.pending > 0) {
        return true;
    }
    for (SceneQuery::Body& body : q.plan.bodies) {
        std::string error;
        if (!body.ready && !decodeRead(body, error)) {
            answerQuery(q, error);
            return true;
        }
    }
    finishQuery(q);
    return true;
}

void Core::finishQuery(Query& q) {
    answerQuery(q, answerSceneQuery(scene_, q.plan));
}

void Core::normalOfPick(u32 ask, const std::string& pick) {
    auto q = std::make_shared<Query>();
    q->ask = ask;
    if (!normalQuery(scene_, pick, q->plan)) {
        emit(GeoEventAnswer, pick.c_str(), 0, GEO_NO_NODE, ask, u32(GeoAskQuery));
        return;
    }
    queries_.push_back(q);
    readQueryBodies(q);
}

void Core::abandonQueries() {
    // What they read from is closing: each is answered, so no program waits on it.
    while (!queries_.empty()) {
        std::shared_ptr<Query> q = queries_.front();
        answerQuery(*q, queryError(kNoModel, "The file closed before its answer."));
    }
    queryReads_.clear();
}

} // namespace geo::engine
