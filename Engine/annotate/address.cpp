#include "annotate/address.h"

#include "base/parallel.h"
#include "base/parallel_sort.h"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <string_view>
#include <utility>

namespace geo::annotate {
namespace {

constexpr u32 kNone = 0xFFFFFFFF;
constexpr u32 kUnread = 0xFFFFFFFE; // faceOf: the records to look in are not in memory

// Sorts (key, value) pairs whose pairs are all distinct, the same on every platform and thread
// count.
void sortPairs(std::vector<std::pair<u32, u32>>& pairs) {
#if GEO_HAS_THREADS
    parallelSort(pairs, [](const std::pair<u32, u32>& p) { return u64(p.first) << 32 | p.second; });
#else
    // With one thread, the plain sort gives the same order for less code in the page's engine.
    std::sort(pairs.begin(), pairs.end());
#endif
}

} // namespace

const char* statusName(Status status) {
    switch (status) {
    case Status::Ok:
        return "ok";
    case Status::Missing:
        return "missing";
    case Status::Ambiguous:
        return "ambiguous";
    case Status::Stale:
        return "stale";
    case Status::Unsupported:
        return "unsupported";
    }
    return "missing";
}

Addresses::Addresses(const format::SegmentView& model) : model_(model) {}

u32 Addresses::parentKey(u32 n) const {
    const u32 parent = node(n).parent;
    return parent == format::kNoParent ? 0 : parent + 1;
}

std::vector<u32> Addresses::pathOf(u32 n) const {
    std::vector<u32> path;
    if (!hasSourceIds() || n >= model_.nodes.size()) {
        return path;
    }
    // A parent always comes before its child (format/blob.cpp checks), so this ends.
    for (u32 at = n; at != format::kNoParent; at = node(at).parent) {
        path.push_back(node(at).sourceId);
    }
    std::reverse(path.begin(), path.end());
    return path;
}

void Addresses::buildPathIndex() const {
    if (pathIndexed_) {
        return;
    }
    pathIndexed_ = true;
    // Each parent's children together, by a counting sort on the parent: a count per parent, the
    // counts summed into starts, and each child placed at its parent's next free slot, which
    // leaves every start at the next parent's, so they are moved back up one.
    const u32 count = u32(model_.nodes.size());
    const u32 parents = count + 1;
    childStart_.assign(usize(parents) + 1, 0);
    for (u32 n = 0; n < count; ++n) {
        ++childStart_[parentKey(n)];
    }
    u32 sum = 0;
    for (u32 k = 0; k < parents; ++k) {
        sum += std::exchange(childStart_[k], sum);
    }
    childStart_[parents] = sum;
    children_.resize(count);
    for (u32 n = 0; n < count; ++n) {
        children_[childStart_[parentKey(n)]++] = {node(n).sourceId, n};
    }
    for (u32 k = parents - 1; k > 0; --k) {
        childStart_[k] = childStart_[k - 1];
    }
    childStart_[0] = 0;
    // Siblings by id, and siblings of one id in tree order: nodes are distinct, so sorting the
    // pairs keeps the order they were placed in.
    for (u32 k = 0; k < parents; ++k) {
        const auto first = children_.begin() + childStart_[k];
        const auto last = children_.begin() + childStart_[k + 1];
        if (last - first > 1) {
            std::sort(first, last);
        }
    }
}

bool Addresses::childById(u32 parent, u32 id, u32 step, Resolution& out, u32& child) const {
    const u32 key = parent == format::kNoParent ? 0 : parent + 1;
    const std::span<const std::pair<u32, u32>> siblings(children_.data() + childStart_[key],
                                                        childStart_[key + 1] - childStart_[key]);
    const auto placed =
        std::equal_range(siblings.begin(), siblings.end(), std::pair<u32, u32>(id, 0),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
    u32 found = u32(placed.second - placed.first);
    child = found != 0 ? placed.first->second : 0;
    if (found == 0) {
        // A body placed through a mapped item is also named by its solid.
        for (const auto& [sourceId, sibling] : siblings) {
            const format::NodeRecord& row = node(sibling);
            if (row.kind == u32(format::NodeKind::Body) &&
                row.occurrenceEnd == row.firstOccurrence + 1 &&
                model_.occurrences[row.firstOccurrence].sourceId == id && found++ == 0) {
                child = sibling;
            }
        }
    }
    if (found == 1) {
        return true;
    }
    out.status = found == 0 ? Status::Missing : Status::Ambiguous;
    out.step = step;
    out.count = found;
    return false;
}

Resolution Addresses::byPath(std::span<const u32> path) const {
    Resolution out;
    if (path.empty()) {
        out.status = Status::Missing;
        return out;
    }
    buildPathIndex();
    u32 at = format::kNoParent;
    for (u32 step = 0; step < path.size(); ++step) {
        u32 child = 0;
        if (childById(at, path[step], step, out, child)) {
            at = child;
            continue;
        }
        // A part whose one body has no row of its own: the body's solid may still end the path.
        const bool last = step + 1 == path.size();
        if (out.status == Status::Missing && last && at != format::kNoParent) {
            const format::NodeRecord& part = node(at);
            if (part.kind != u32(format::NodeKind::Body) && part.subtreeEnd == at + 1 &&
                part.occurrenceEnd == part.firstOccurrence + 1 &&
                model_.occurrences[part.firstOccurrence].sourceId == path[step]) {
                out = {};
                break;
            }
        }
        return out;
    }
    out.nodes.push_back(at);
    return out;
}

Resolution Addresses::byNames(std::span<const NameStep> names) const {
    Resolution out;
    const u32 count = u32(model_.nodes.size());
    if (names.empty()) {
        // The root, where there is one; a file of several roots doesn't say which.
        u32 roots = 0;
        for (u32 c = 0; c < count; c = node(c).subtreeEnd) {
            if (node(c).parent == format::kNoParent) {
                if (roots == 0) {
                    out.nodes.push_back(c);
                }
                ++roots;
            }
        }
        if (roots != 1) {
            out.nodes.clear();
            out.status = roots == 0 ? Status::Missing : Status::Ambiguous;
            out.count = roots;
        }
        return out;
    }
    u32 at = format::kNoParent;
    for (u32 step = 0; step < names.size(); ++step) {
        const NameStep& wanted = names[step];
        const u32 first = at == format::kNoParent ? 0 : at + 1;
        const u32 end = at == format::kNoParent ? count : node(at).subtreeEnd;
        u32 matches = 0, chosen = kNone;
        // Children follow their parent, each after the last one's subtree.
        for (u32 c = first; c < end; c = node(c).subtreeEnd) {
            const format::NodeRecord& row = node(c);
            const std::string_view name(model_.strings.data() + row.nameOffset, row.nameLength);
            if (row.parent != at || name != wanted.name) {
                continue;
            }
            if (matches == (wanted.instance == NameStep::kOnly ? 0 : wanted.instance)) {
                chosen = c;
            }
            ++matches;
        }
        const bool unique = wanted.instance != NameStep::kOnly || matches <= 1;
        if (chosen == kNone || !unique) {
            out.status = chosen == kNone ? Status::Missing : Status::Ambiguous;
            out.step = step;
            out.count = matches;
            return out;
        }
        at = chosen;
    }
    out.nodes.push_back(at);
    return out;
}

u32 Addresses::productOfUsage(u32 usage) const {
    const std::span<const format::UsageRun> runs = model_.usages;
    const auto run =
        std::lower_bound(runs.begin(), runs.end(), usage,
                         [](const format::UsageRun& r, u32 value) { return r.last < value; });
    return run != runs.end() ? run->product : 0;
}

void Addresses::buildPartIndex() const {
    if (partIndexed_) {
        return;
    }
    partIndexed_ = true;
    for (u32 n = 0; n < model_.nodes.size(); ++n) {
        const format::NodeRecord& row = node(n);
        if (row.kind == u32(format::NodeKind::Body)) {
            continue;
        }
        const u32 product =
            row.parent == format::kNoParent ? row.sourceId : productOfUsage(row.sourceId);
        if (product != 0) {
            nodesOfProduct_.emplace_back(product, n);
        }
    }
    sortPairs(nodesOfProduct_);
    occurrenceSolids_.reserve(model_.occurrences.size());
    for (u32 o = 0; o < model_.occurrences.size(); ++o) {
        if (model_.occurrences[o].sourceId != 0) {
            occurrenceSolids_.emplace_back(model_.occurrences[o].sourceId, o);
        }
    }
    sortPairs(occurrenceSolids_);
}

Resolution Addresses::byPart(u32 id) const {
    Resolution out;
    buildPartIndex();
    const auto products =
        std::equal_range(nodesOfProduct_.begin(), nodesOfProduct_.end(), std::pair<u32, u32>(id, 0),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto it = products.first; it != products.second; ++it) {
        out.nodes.push_back(it->second);
    }
    const auto solids = std::equal_range(
        occurrenceSolids_.begin(), occurrenceSolids_.end(), std::pair<u32, u32>(id, 0),
        [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto it = solids.first; it != solids.second; ++it) {
        out.nodes.push_back(model_.occurrences[it->second].node);
    }
    std::sort(out.nodes.begin(), out.nodes.end());
    out.nodes.erase(std::unique(out.nodes.begin(), out.nodes.end()), out.nodes.end());
    if (out.nodes.empty()) {
        out.status = Status::Missing;
    }
    return out;
}

u32 Addresses::faceOf(u32 o, u32 id, const FaceRecords& faceRecords) const {
    const format::OccurrenceRecord& occurrence = model_.occurrences[o];
    const u32 d = occurrence.definition;
    // A merged solid whose ids are not a shift of the definition's lists its own.
    const std::span<const format::BodyFaces> listed = model_.bodyFaces;
    const auto body =
        std::lower_bound(listed.begin(), listed.end(), std::pair<u32, u32>(occurrence.sourceId, d),
                         [](const format::BodyFaces& b, const std::pair<u32, u32>& key) {
                             return std::pair<u32, u32>(b.solid, b.definition) < key;
                         });
    if (body != listed.end() && body->solid == occurrence.sourceId && body->definition == d) {
        const std::span<const u32> ids = model_.faceIds.subspan(body->firstFaceId, body->faceCount);
        const auto it = std::find(ids.begin(), ids.end(), id);
        return it != ids.end() ? u32(it - ids.begin()) : kNone;
    }
    // Otherwise its ids are the definition's, shifted by the difference of the solids' ids. The
    // arithmetic wraps, as the writer's does.
    const u32 shift =
        d < model_.definitionSources.size() ? occurrence.sourceId - model_.definitionSources[d] : 0;
    if (facesById_.empty()) {
        facesById_.resize(model_.definitionInfos.size());
    }
    std::vector<std::pair<u32, u32>>& byId = facesById_[d];
    if (byId.empty()) {
        const std::span<const format::FaceRecord> records =
            faceRecords ? faceRecords(d) : std::span<const format::FaceRecord>();
        if (records.size() != model_.definitionInfos[d].faceCount) {
            return kUnread; // its geometry has not arrived, or is not kept in memory
        }
        byId.reserve(records.size());
        for (u32 f = 0; f < records.size(); ++f) {
            byId.emplace_back(records[f].sourceId, f);
        }
        std::sort(byId.begin(), byId.end());
    }
    const u32 wanted = id - shift;
    const auto it = std::lower_bound(byId.begin(), byId.end(), std::pair<u32, u32>(wanted, 0));
    return it != byId.end() && it->first == wanted ? it->second : kNone;
}

void Addresses::resolveFaces(std::span<const u32> faceIds, const FaceRecords& faceRecords,
                             Resolution& out) const {
    std::vector<u32> wanted(faceIds.begin(), faceIds.end());
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
    // Per id: 1 once found, 2 where some body's records could not be read.
    std::vector<u8> found(wanted.size(), 0);
    for (const u32 n : out.nodes) {
        const format::NodeRecord& row = node(n);
        for (u32 o = row.firstOccurrence; o < row.occurrenceEnd; ++o) {
            for (usize w = 0; w < wanted.size(); ++w) {
                const u32 face = faceOf(o, wanted[w], faceRecords);
                if (face == kUnread) {
                    found[w] |= 2;
                    out.unreadDefinitions.push_back(model_.occurrences[o].definition);
                } else if (face != kNone) {
                    out.faces.push_back({o, face});
                    found[w] |= 1;
                }
            }
        }
    }
    std::vector<u32>& unread = out.unreadDefinitions;
    std::sort(unread.begin(), unread.end());
    unread.erase(std::unique(unread.begin(), unread.end()), unread.end());
    for (usize w = 0; w < wanted.size(); ++w) {
        if (found[w] == 2) {
            out.unreadFaces.push_back(wanted[w]);
        } else if (found[w] == 0) {
            out.missingFaces.push_back(wanted[w]);
        }
    }
    if (!out.missingFaces.empty()) {
        out.status = Status::Missing;
    }
}

Resolution Addresses::resolve(const Target& target, bool stale,
                              const FaceRecords& faceRecords) const {
    Resolution out;
    const bool byIds = target.form != Target::Form::Names;
    if (byIds && !hasSourceIds()) {
        out.status = Status::Unsupported;
        return out;
    }
    switch (target.form) {
    case Target::Form::Occurrence:
        out = byPath(target.path);
        break;
    case Target::Form::Names:
        out = byNames(target.names);
        break;
    case Target::Form::Part:
        out = byPart(target.part);
        break;
    }
    if (out.status == Status::Ok && !target.faces.empty()) {
        if (!hasFaceIds()) {
            out.status = Status::Unsupported;
            out.nodes.clear();
            return out;
        }
        resolveFaces(target.faces, faceRecords, out);
    }
    if (out.status == Status::Missing && stale) {
        out.status = Status::Stale;
    }
    return out;
}

std::optional<std::array<float, 12>> nodeFrame(const format::SegmentView& model, u32 node) {
    if (node >= model.nodes.size()) {
        return std::nullopt;
    }
    const format::NodeRecord& n = model.nodes[node];
    const u32 end = std::min<u32>(n.occurrenceEnd, u32(model.occurrences.size()));
    if (n.firstOccurrence >= end) {
        return std::nullopt;
    }
    const std::array<float, 12>& first = model.occurrences[n.firstOccurrence].transform;
    // A thousandth of a millimetre, or a millionth of the frame's own scale and reach.
    double reach = 1.0;
    for (const float value : first) {
        reach = std::max(reach, double(std::abs(value)));
    }
    for (u32 o = n.firstOccurrence + 1; o < end; ++o) {
        const std::array<float, 12>& other = model.occurrences[o].transform;
        for (usize k = 0; k < first.size(); ++k) {
            if (std::abs(double(other[k]) - double(first[k])) > 1e-6 * reach) {
                return std::nullopt;
            }
        }
    }
    return first;
}

} // namespace geo::annotate
