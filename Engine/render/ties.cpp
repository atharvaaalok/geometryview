#include "render/ties.h"

#include "shaders/shared/gpu_types.h"

#define XXH_INLINE_ALL
#include "base/xxhash.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <functional>
#include <queue>

namespace geo::render {

namespace {

constexpr u32 kNone = ~u32(0);
// Box tests in all. A 100,000-part assembly takes a few million.
constexpr u64 kMaxTests = u64(1) << 26;
// Of two bodies' boxes, the share of their union they must share to nearly coincide. Low enough
// for two lengths of one section, and more than a label has of the panel it is on.
constexpr double kNearlyCoincide = 0.1;
// Of the places in a cut, those kept for annotations' meshes, which go before every part.
constexpr u32 kMeshPlaces = 8;
// Boxes whose room differs by less than this share of it are of one size.
constexpr double kAlike = 1e-3;
// Bodies this share of the scene apart, across it, touch as far as a cut can tell: the far walls of
// two in one place are told apart by what a cap keeps of their depth (surface.metal's
// kCapDepthShare), and this much of that is about depth's own precision.
constexpr double kTouching = 1e-3;
// Pairs of bodies a cut tells apart. A 100,000-part assembly has a few hundred thousand.
constexpr usize kMaxPairs = usize(1) << 22;

// Whether a body takes up any room: one point, or a box inside out, is one with nothing to draw.
bool hasBox(const Aabb& box) {
    const Vec3 sum = box.min + box.max;
    return simd_all(box.min <= box.max) && !simd_all(box.min == box.max) &&
           std::isfinite(sum.x + sum.y + sum.z);
}

// Whether two bodies share space, so that faces of theirs can lie in one plane, facing one way, one
// over the other. Two that only touch cannot: the faces where they meet face opposite ways, and
// others in one plane lie edge to edge. A flat body, as a patch of a surface is, has no inside to
// share, so for it touching is enough.
bool shareSpace(const TieBody& a, const TieBody& b) {
    const double slack = a.step + b.step;
    const Vec3 shared = simd_min(a.box.max, b.box.max) - simd_max(a.box.min, b.box.min);
    const Vec3 thinner = simd_min(a.box.max - a.box.min, b.box.max - b.box.min);
    for (int k = 0; k < 3; ++k) {
        // Rounding in the boxes themselves, which are placed in single precision.
        const double place = 1e-6 * std::max(std::abs(a.box.max[k]), std::abs(a.box.min[k]));
        const double least = slack + place;
        if (thinner[k] > 2.0 * least ? shared[k] <= least : shared[k] < -least) {
            return false;
        }
    }
    return true;
}

bool nearlyCoincide(const TieBody& a, const TieBody& b) {
    const double slack = std::max(a.step + b.step, 1e-12);
    const auto volume = [&](Vec3 extent) {
        return std::max(extent.x, slack) * std::max(extent.y, slack) * std::max(extent.z, slack);
    };
    const double shared = volume(simd_min(a.box.max, b.box.max) - simd_max(a.box.min, b.box.min));
    const double both = volume(a.box.max - a.box.min) + volume(b.box.max - b.box.min) - shared;
    return shared >= kNearlyCoincide * both;
}

// Rounded up, so that what is stored is never less than what is needed.
u32 halfUp(float value) {
    if (!(value > 0.0f)) {
        return 0;
    }
    int exponent = 0;
    std::frexp(value, &exponent);
    // Below 2^-14 a half's steps are all 2^-24; above, there are 1024 to each power of two.
    const int step = std::max(exponent, -13) - 11;
    u32 bits = u32(std::ceil(std::ldexp(value, -step)));
    // 1024 steps and more are a normal number's, whose exponent the sum carries into by itself.
    bits += u32(step + 24) * 1024;
    return std::min(bits, 0x7BFFu); // the largest finite half
}

// Whether two boxes come within `reach` of each other.
bool touch(const TieBody& a, const TieBody& b, double reach) {
    for (int k = 0; k < 3; ++k) {
        if (a.box.min[k] > b.box.max[k] + reach || b.box.min[k] > a.box.max[k] + reach) {
            return false;
        }
    }
    return true;
}

// Whether a body lies inside another, by their boxes: within it on every side, or flush with it,
// and smaller. Copies, whose boxes are one but for rounding, are not.
bool liesIn(const TieBody& a, const TieBody& b) {
    const double slack = a.step + b.step;
    const auto room = [](const Aabb& box) {
        const Vec3 extent = box.max - box.min;
        return extent.x * extent.y * extent.z;
    };
    return simd_all(a.box.min >= b.box.min - slack) && simd_all(a.box.max <= b.box.max + slack) &&
           room(a.box) < room(b.box) * (1.0 - kAlike);
}

// Two closed bodies that touch, the earlier first, and whether they share space.
struct Pair {
    u32 a, b;
    bool shared;
};

// Gives each body of the pairs its place in a cut, taking them in the order the cut shows them
// where several hold one point: their own, but that a body waits for those that lie inside it.
// Each is past every place of those before it that share its space, so the first of any that hold
// a point has the lowest; and in none that a body touching it has, since far walls that meet are at
// one depth, and could not say which of two in one place the point is in.
//
// A long chain of neighbours would use up the places, and leave none for a housing that reaches
// every one of them: two bodies holding a point from one place would have no cap. So past two
// thirds of them a body takes the least that tells it apart, though it shows before some then.
void placeInCut(std::span<const TieBody> bodies, std::span<const Pair> pairs, u32 places,
                std::vector<Tie>& ties) {
    if (pairs.empty()) {
        return;
    }
    // Each body's pairs, as the other body and what it is to this one.
    constexpr u32 kShared = 1u << 31, kAround = 1u << 30, kOther = kAround - 1;
    const usize n = bodies.size();
    std::vector<u32> first(n + 1, 0), links(pairs.size() * 2), waits(n, 0);
    for (const Pair& pair : pairs) {
        ++first[pair.a];
        ++first[pair.b];
    }
    u32 sum = 0;
    for (u32& at : first) {
        sum += at;
        at = sum; // where the body's end, until they are filled in from the back
    }
    for (const Pair& pair : pairs) {
        const bool in = pair.shared && liesIn(bodies[pair.a], bodies[pair.b]);
        const bool around = pair.shared && !in && liesIn(bodies[pair.b], bodies[pair.a]);
        const u32 shared = pair.shared ? kShared : 0;
        links[--first[pair.a]] = pair.b | shared | (in ? kAround : 0);
        links[--first[pair.b]] = pair.a | shared | (around ? kAround : 0);
        waits[pair.b] += in ? 1 : 0;
        waits[pair.a] += around ? 1 : 0;
    }

    static_assert(kCapPlaces < 64);
    const u64 all = (u64(1) << places) - 1;
    const u32 inOrder = places - places / 3;
    std::vector<u8> placed(n, 0);
    std::priority_queue<u32, std::vector<u32>, std::greater<>> waited;
    for (u32 next = 0;;) {
        while (next < n && (placed[next] != 0 || waits[next] != 0)) {
            ++next;
        }
        u32 body = next;
        if (!waited.empty() && waited.top() <= next) {
            body = waited.top();
            waited.pop();
        } else if (next == n) {
            break;
        }
        placed[body] = 1;
        u64 touched = 0, shared = 0;
        for (u32 k = first[body]; k < first[body + 1]; ++k) {
            const u32 other = links[k] & kOther;
            if (placed[other] != 0) {
                touched |= u64(1) << ties[other].place;
                shared |= (links[k] & kShared) != 0 ? u64(1) << ties[other].place : 0;
            } else if ((links[k] & kAround) != 0 && --waits[other] == 0) {
                waited.push(other);
            }
        }
        const u32 after = u32(std::bit_width(shared));
        const u32 least = after < inOrder ? after : 0;
        const auto freeOf = [&](u64 taken) { return all & ~taken & ~u64(0) << least; };
        const u64 free = freeOf(touched) != 0 ? freeOf(touched) : freeOf(shared);
        ties[body].place = free != 0 ? u32(std::countr_zero(free)) : places - 1;
    }
}

} // namespace

std::vector<Tie> breakTies(std::span<const TieBody> bodies, u32 places) {
    const usize n = bodies.size();
    std::vector<Tie> ties(n);
    std::vector<double> sizes;
    sizes.reserve(n);
    for (const TieBody& body : bodies) {
        if (hasBox(body.box)) {
            sizes.push_back(simd_reduce_max(body.box.max - body.box.min));
        }
    }
    if (sizes.size() < 2) {
        return ties;
    }
    // Cells twice a typical part's size, so a part is in a few of them and is tested against the
    // parts in the same ones. Cells share buckets of a table without being told apart, which costs
    // a few tests more. The parts over many cells, as a base plate is, are tested against all.
    std::nth_element(sizes.begin(), sizes.begin() + std::ptrdiff_t(sizes.size() / 2), sizes.end());
    const double cell = std::max(2.0 * sizes[sizes.size() / 2], 1e-12);
    struct Member {
        u32 body, next;
    };
    std::vector<u32> buckets(std::bit_ceil(sizes.size() * 2), kNone);
    std::vector<Member> members;
    members.reserve(sizes.size() * 2);
    std::vector<u32> large;
    std::vector<u32> tested(n, kNone); // the last body each was tested against
    const auto bucketOf = [&](i64 x, i64 y, i64 z) {
        const u64 mixed = (u64(x) * 0x9E3779B97F4A7C15u) ^ (u64(y) * 0xC2B2AE3D27D4EB4Fu) ^
                          (u64(z) * 0x165667B19E3779F9u);
        return usize((mixed ^ mixed >> 32) & (buckets.size() - 1));
    };

    // A cut tells bodies apart as far as it can where they touch, so they are found within `reach`.
    Vec3 least = simd_make_double3(INFINITY, INFINITY, INFINITY), most = -least;
    for (const TieBody& body : bodies) {
        if (hasBox(body.box)) {
            least = simd_min(least, body.box.min);
            most = simd_max(most, body.box.max);
        }
    }
    const double reach = std::min(kTouching * simd_length(most - least), cell / 8.0);
    std::vector<Pair> pairs;

    u64 tests = 0;
    for (usize i = 0; i < n && tests < kMaxTests; ++i) {
        const TieBody& body = bodies[i];
        if (!hasBox(body.box)) {
            continue;
        }
        std::array<u64, 4> taken{};
        static_assert(kMaxTieRank < 4 * 64);
        u32 rank = 0;
        double give = 0.0;
        const auto test = [&](u32 j) {
            if (tested[j] == u32(i)) {
                return;
            }
            tested[j] = u32(i);
            ++tests;
            const TieBody& other = bodies[j];
            const bool shared = shareSpace(body, other);
            if (!shared && !touch(body, other, reach)) {
                return;
            }
            if (body.closed && other.closed && pairs.size() < kMaxPairs) {
                pairs.push_back({j, u32(i), shared});
            }
            if (!shared) {
                return;
            }
            taken[ties[j].rank / 64] |= u64(1) << (ties[j].rank % 64);
            rank = std::max(rank, ties[j].rank + 1);
            const double by = nearlyCoincide(body, other) ? body.step + other.step : 0.0;
            give = std::max(give, double(ties[j].give) + by);
        };

        const auto cellOf = [&](Vec3 p) {
            // Not from zero, so that models' faces, at round numbers, seldom lie between cells.
            return simd_make_double3(std::floor(p.x / cell + 0.382), std::floor(p.y / cell + 0.382),
                                     std::floor(p.z / cell + 0.382));
        };
        const Vec3 lo = cellOf(body.box.min - 0.5 * reach), hi = cellOf(body.box.max + 0.5 * reach);
        const Vec3 span = hi - lo + 1.0;
        const bool many = span.x * span.y * span.z > 64.0;
        const auto eachBucket = [&](const auto& visit) {
            for (i64 x = i64(lo.x); x <= i64(hi.x); ++x) {
                for (i64 y = i64(lo.y); y <= i64(hi.y); ++y) {
                    for (i64 z = i64(lo.z); z <= i64(hi.z); ++z) {
                        visit(bucketOf(x, y, z));
                    }
                }
            }
        };
        if (many) {
            for (u32 j = 0; j < i; ++j) {
                if (hasBox(bodies[j].box)) {
                    test(j);
                }
            }
            large.push_back(u32(i));
        } else {
            for (const u32 j : large) {
                test(j);
            }
            eachBucket([&](usize bucket) {
                for (u32 m = buckets[bucket]; m != kNone; m = members[m].next) {
                    test(members[m].body);
                }
            });
            eachBucket([&](usize bucket) {
                members.push_back({u32(i), buckets[bucket]});
                buckets[bucket] = u32(members.size() - 1);
            });
        }

        // Past the last rank, the least that tells it from its neighbours.
        for (u32 free = 0; rank > kMaxTieRank && free <= kMaxTieRank; ++free) {
            rank = (taken[free / 64] >> (free % 64) & 1) == 0 ? free : rank;
        }
        ties[i].rank = std::min(rank, u32(kMaxTieRank));
        ties[i].give = float(give);
    }
    placeInCut(bodies, pairs, places, ties);
    return ties;
}

u32 packTie(Tie tie) {
    static_assert(kOccurrenceTieShift == 8 && kMaxTieRank == 0xFF);
    static_assert(kCapPlaces <= 1 << (kOccurrenceTieShift - kOccurrencePlaceShift));
    return std::min(tie.place, u32(kCapPlaces) - 1) << kOccurrencePlaceShift |
           std::min(tie.rank, u32(kMaxTieRank)) << kOccurrenceTieShift | halfUp(tie.give) << 16;
}

namespace {

// Each occurrence's box and step, of the documents that are, or are not, an annotation's meshes.
std::vector<TieBody> tieBodies(const scene::Scene& scene, bool annotation) {
    std::vector<TieBody> bodies;
    for (u32 d = 0; d < scene.documentCount(); ++d) {
        const scene::Document& document = scene.document(d);
        if (!document.hasModel() || document.annotation() != annotation) {
            continue;
        }
        const format::SegmentView& model = document.model();
        const bool whole = document.isComplete();
        for (const format::OccurrenceRecord& o : model.occurrences) {
            const format::DefinitionInfo& info = model.definitionInfos[o.definition];
            const format::DefinitionRecord* geometry =
                whole ? document.geometry(o.definition) : nullptr;
            const std::array<float, 3>& lo = geometry ? geometry->boundsMin : info.boundsMin;
            const std::array<float, 3>& hi = geometry ? geometry->boundsMax : info.boundsMax;
            // The centre moves with the part, and its half extent along each world axis is the sum
            // of what its own axes reach along it.
            const std::array<float, 12>& t = o.transform;
            Vec3 center = simd_make_double3(t[9], t[10], t[11]);
            Vec3 half = simd_make_double3(0, 0, 0);
            double step = 0.0;
            for (int k = 0; k < 3; ++k) {
                const Vec3 axis =
                    simd_make_double3(t[usize(k) * 3], t[usize(k) * 3 + 1], t[usize(k) * 3 + 2]);
                center += axis * (0.5 * (double(lo[usize(k)]) + double(hi[usize(k)])));
                half += simd_make_double3(std::abs(axis.x), std::abs(axis.y), std::abs(axis.z)) *
                        (0.5 * (double(hi[usize(k)]) - double(lo[usize(k)])));
                if (geometry != nullptr) {
                    step =
                        std::max(step, double(geometry->decodeScale[usize(k)]) * simd_length(axis));
                }
            }
            const u32 flags = geometry ? geometry->flags : info.flags;
            bodies.push_back(
                {{center - half, center + half}, step, (flags & kDefinitionOpen) == 0});
        }
    }
    return bodies;
}

// What the bodies above are made from, so that one sync need not make them to find nothing changed.
u64 tieKey(const scene::Scene& scene, bool annotation) {
    XXH3_state_t state;
    XXH3_64bits_reset(&state);
    for (u32 d = 0; d < scene.documentCount(); ++d) {
        const scene::Document& document = scene.document(d);
        if (!document.hasModel() || document.annotation() != annotation) {
            continue;
        }
        const format::SegmentView& model = document.model();
        XXH3_64bits_update(&state, model.occurrences.data(), model.occurrences.size_bytes());
        // The structure's own bounds until every definition has arrived: ties then come twice for a
        // file, not once for each segment of it.
        const u32 whole = document.isComplete() ? 1 : 0;
        XXH3_64bits_update(&state, &whole, sizeof whole);
        for (u32 i = 0; i < model.definitionInfos.size(); ++i) {
            const format::DefinitionRecord* geometry = whole ? document.geometry(i) : nullptr;
            if (geometry != nullptr) {
                XXH3_64bits_update(&state, geometry,
                                   offsetof(format::DefinitionRecord, boundsScale));
                XXH3_64bits_update(&state, &geometry->flags, sizeof geometry->flags);
            } else {
                const format::DefinitionInfo& info = model.definitionInfos[i];
                XXH3_64bits_update(&state, &info, offsetof(format::DefinitionInfo, faceCount));
                XXH3_64bits_update(&state, &info.flags, sizeof info.flags);
            }
        }
    }
    return XXH3_64bits_digest(&state);
}

} // namespace

std::span<const u32> SceneTies::update(const scene::Scene& scene) {
    for (const bool annotation : {false, true}) {
        Group& group = annotation ? meshes_ : parts_;
        const u64 key = tieKey(scene, annotation);
        if (key == group.key) {
            continue;
        }
        const std::vector<TieBody> bodies = tieBodies(scene, annotation);
        group.key = key;
        group.ties = breakTies(bodies, annotation ? kMeshPlaces : kCapPlaces - kMeshPlaces);
        group.step = 0.0;
        for (const TieBody& body : bodies) {
            group.step = std::max(group.step, body.step);
        }
    }

    // The parts behind every mesh, as drawn and in a cut: by a rank and a place more than any has,
    // and by the steps both are stored to, as two bodies that nearly coincide.
    Tie behind;
    for (const Tie& tie : meshes_.ties) {
        behind.rank = std::max(behind.rank, tie.rank + 1);
        behind.give = std::max(behind.give, tie.give + float(meshes_.step));
        behind.place = std::max(behind.place, tie.place + 1);
    }
    places_ = 1;
    packed_.clear();
    packed_.reserve(parts_.ties.size() + meshes_.ties.size());
    usize part = 0, mesh = 0;
    for (u32 d = 0; d < scene.documentCount(); ++d) {
        const scene::Document& document = scene.document(d);
        if (!document.hasModel()) {
            continue;
        }
        const format::SegmentView& model = document.model();
        for (const format::OccurrenceRecord& o : model.occurrences) {
            Tie tie;
            if (document.annotation()) {
                tie = meshes_.ties[mesh++];
            } else {
                tie = parts_.ties[part++];
                if (behind.rank > 0) {
                    const format::DefinitionRecord* geometry = document.geometry(o.definition);
                    const std::array<float, 12>& t = o.transform;
                    float step = 0.0f;
                    for (usize k = 0; geometry != nullptr && k < 3; ++k) {
                        step = std::max(step, geometry->decodeScale[k] *
                                                  std::hypot(t[k * 3], t[k * 3 + 1], t[k * 3 + 2]));
                    }
                    tie.rank += behind.rank;
                    tie.give += behind.give + step;
                    tie.place += behind.place;
                }
            }
            places_ = std::max(places_, tie.place + 1);
            packed_.push_back(packTie(tie));
        }
    }
    return packed_;
}

} // namespace geo::render
