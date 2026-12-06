#include "mesh/indexed_mesh.h"

#include "base/parallel_sort.h"
#include "base/trace.h"
#include "mesh/dedupe.h"

#include "base/simd.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace geo::import {
namespace {

constexpr u32 kNone = 0xFFFFFFFF;
constexpr usize kGrain = 1 << 15;

struct Welded {
    std::vector<float> positions;
    std::vector<u32> indices;
    std::vector<u32> sources; // each vertex's first corner's source, where corners have them
};

simd_float3 readPosition(const std::vector<float>& positions, u32 vertex) {
    const float* p = positions.data() + usize(vertex) * 3;
    return simd_make_float3(p[0], p[1], p[2]);
}

// Merges corners with identical coordinates. Adding zero turns -0 into +0, so the two compare equal
// by bit pattern, which is what the hash sees.
// `numbers`, the file's number of each triangle or empty for their places, follows the triangles
// kept.
Welded weldCorners(const std::vector<float>& corners, std::vector<u32>& numbers,
                   const std::vector<u32>& cornerSources) {
    const usize cornerCount = corners.size() / 3;
    const auto bitsOf = [&](usize corner, usize axis) {
        return std::bit_cast<u32>(corners[corner * 3 + axis] + 0.0f);
    };
    std::vector<u32> ids, firstCorner;
    const u32 unique = dedupe(
        cornerCount,
        [&](usize c) {
            return mixHash(u64(bitsOf(c, 0)) | u64(bitsOf(c, 1)) << 32) ^
                   mixHash(u64(bitsOf(c, 2)) + 0x9E3779B97F4A7C15ull);
        },
        [&](u32 a, u32 b) {
            return bitsOf(a, 0) == bitsOf(b, 0) && bitsOf(a, 1) == bitsOf(b, 1) &&
                   bitsOf(a, 2) == bitsOf(b, 2);
        },
        ids, firstCorner);

    Welded welded;
    welded.positions.resize(usize(unique) * 3);
    if (cornerSources.size() == cornerCount) {
        welded.sources.resize(unique);
        for (usize v = 0; v < unique; ++v) {
            welded.sources[v] = cornerSources[firstCorner[v]];
        }
    }
    parallelRanges(unique, kGrain, [&](usize first, usize last, usize) {
        for (usize v = first; v < last; ++v) {
            const float* source = corners.data() + usize(firstCorner[v]) * 3;
            std::copy_n(source, 3, welded.positions.data() + v * 3);
        }
    });

    // Triangles that collapse to a line or point can never contribute a surface.
    welded.indices.reserve(ids.size());
    usize kept = 0;
    for (usize t = 0; t + 2 < ids.size(); t += 3) {
        const u32 a = ids[t], b = ids[t + 1], c = ids[t + 2];
        if (a != b && b != c && a != c) {
            welded.indices.insert(welded.indices.end(), {a, b, c});
            if (!numbers.empty()) {
                numbers[kept] = numbers[t / 3];
            }
            ++kept;
        } else if (numbers.empty()) {
            // The first dropped: from here on a triangle's place is no longer its number.
            numbers.resize(ids.size() / 3);
            for (usize n = 0; n < numbers.size(); ++n) {
                numbers[n] = u32(n);
            }
        }
    }
    if (!numbers.empty()) {
        numbers.resize(kept);
    }
    return welded;
}

// Union-find whose roots are the lowest index in their set, so the sets do not depend on the order
// of operations or the number of threads. `find` and `unite` are for one thread at a time;
// `findShared` and `uniteShared` may run on many at once, lock-free. Atomics cost a full barrier
// each in WebAssembly, so only the shared pair uses them.
class DisjointSets {
public:
    explicit DisjointSets(usize count) : parent_(count) {
        parallelRanges(count, kGrain, [&](usize first, usize last, usize) {
            for (usize i = first; i < last; ++i) {
                parent_[i] = u32(i);
            }
        });
    }

    u32 find(u32 item) {
        while (parent_[item] != item) {
            parent_[item] = parent_[parent_[item]]; // path halving
            item = parent_[item];
        }
        return item;
    }

    void unite(u32 a, u32 b) {
        a = find(a);
        b = find(b);
        if (a != b) {
            parent_[std::max(a, b)] = std::min(a, b);
        }
    }

    u32 findShared(u32 item) {
        u32 parent = shared(item).load(std::memory_order_relaxed);
        while (parent != item) {
            const u32 grandparent = shared(parent).load(std::memory_order_relaxed);
            if (grandparent == parent) {
                return parent; // the parent is the root, so there is nothing to shorten
            }
            // Path halving. Losing this race only means a later find does the work.
            shared(item).compare_exchange_weak(parent, grandparent, std::memory_order_relaxed);
            item = grandparent;
            parent = shared(item).load(std::memory_order_relaxed);
        }
        return item;
    }

    void uniteShared(u32 a, u32 b) {
        while (true) {
            a = findShared(a);
            b = findShared(b);
            if (a == b) {
                return;
            }
            u32 high = std::max(a, b);
            const u32 low = std::min(a, b);
            // Links only a current root, so a concurrent link can never be lost.
            if (shared(high).compare_exchange_weak(high, low, std::memory_order_relaxed)) {
                return;
            }
        }
    }

private:
    std::atomic_ref<u32> shared(u32 item) { return std::atomic_ref<u32>(parent_[item]); }

    std::vector<u32> parent_;
};

// Replaces each element's root with a dense id in order of first appearance.
u32 denseLabels(DisjointSets& sets, usize count, std::vector<u32>& labels) {
    labels.resize(count);
    std::vector<u32> labelOfRoot(count, kNone);
    u32 next = 0;
    for (usize i = 0; i < count; ++i) {
        const u32 root = sets.find(u32(i));
        if (labelOfRoot[root] == kNone) {
            labelOfRoot[root] = next++;
        }
        labels[i] = labelOfRoot[root];
    }
    return next;
}

struct EdgeTable {
    std::vector<u32> edgeOfCorner; // edge id per triangle corner
    std::vector<u32> firstCorner;  // one corner per edge, the same on every run
    std::vector<u8> uses;          // how many triangles share each edge, up to 255
    u32 edgeCount = 0;
};

EdgeTable matchEdges(const std::vector<u32>& indices) {
    const usize cornerCount = indices.size();
    const auto keyOf = [&](usize corner) {
        const usize t = corner / 3;
        const u32 a = indices[corner];
        const u32 b = indices[t * 3 + (corner + 1) % 3];
        return u64(std::min(a, b)) | u64(std::max(a, b)) << 32;
    };
    EdgeTable table;
    table.edgeCount = dedupe(
        cornerCount, [&](usize c) { return mixHash(keyOf(c)); },
        [&](u32 a, u32 b) { return keyOf(a) == keyOf(b); }, table.edgeOfCorner, table.firstCorner,
        &table.uses);
    return table;
}

struct Regions {
    std::vector<u32> groupOfTriangle;
    std::vector<u32> faceOfGroup;
    u32 groupCount = 0;
    u32 faceCount = 0;
};

// One entry per corner that shares an edge with a triangle in a different group, for small groups.
// Sorted, so a group's entries are adjacent and equal pairs count the length of a shared border.
std::vector<u64> collectBorders(const EdgeTable& edges, const Regions& regions,
                                const std::vector<u32>& size, u32 minTriangles) {
    const usize cornerCount = edges.edgeOfCorner.size();
    const usize ranges = parallelRangeCount(cornerCount, kGrain);
    std::vector<std::vector<u64>> parts(ranges);
    parallelRanges(cornerCount, kGrain, [&](usize first, usize last, usize range) {
        std::vector<u64>& part = parts[range];
        for (usize corner = first; corner < last; ++corner) {
            const u32 other = edges.firstCorner[edges.edgeOfCorner[corner]];
            if (other == corner) {
                continue;
            }
            const u32 a = regions.groupOfTriangle[corner / 3];
            const u32 b = regions.groupOfTriangle[other / 3];
            if (a == b) {
                continue;
            }
            if (size[a] < minTriangles) {
                part.push_back(u64(a) << 32 | b);
            }
            if (size[b] < minTriangles) {
                part.push_back(u64(b) << 32 | a);
            }
        }
    });

    usize total = 0;
    for (const std::vector<u64>& part : parts) {
        total += part.size();
    }
    std::vector<u64> borders;
    borders.reserve(total);
    for (const std::vector<u64>& part : parts) {
        borders.insert(borders.end(), part.begin(), part.end());
    }
    parallelSort(borders, [](u64 border) { return border; });
    return borders;
}

// Merges groups below `minTriangles` into neighbours, preferring the longest shared border.
//
// A size cap on the merged region is what keeps faces from chaining together: without it, every
// small region's best neighbour soon becomes the one large region, and a whole surface collapses
// into a single face. The cap starts near `minTriangles`, so regions end up similar in size, and it
// doubles each pass, so a region left stranded between large neighbours is still absorbed. The last
// pass has no cap, which guarantees the bound on the number of faces.
void mergeSmallGroups(const EdgeTable& edges, Regions& regions, std::vector<u32> size,
                      u32 minTriangles) {
    constexpr int kMaxPasses = 6;
    DisjointSets faces(regions.groupCount);
    const std::vector<u64> borders = collectBorders(edges, regions, size, minTriangles);

    for (int pass = 0; pass < kMaxPasses; ++pass) {
        const u64 cap = pass + 1 == kMaxPasses ? ~u64(0) : u64(minTriangles) << (pass + 1);
        bool anySmall = false;
        usize i = 0;
        while (i < borders.size()) {
            const u32 group = u32(borders[i] >> 32);
            const u32 root = faces.find(group);
            u32 best = kNone;
            usize bestLength = 0;
            while (i < borders.size() && u32(borders[i] >> 32) == group) {
                const u64 pair = borders[i];
                usize length = 0;
                while (i < borders.size() && borders[i] == pair) {
                    ++length;
                    ++i;
                }
                const u32 neighbour = faces.find(u32(pair));
                if (neighbour != root && length > bestLength &&
                    u64(size[root]) + size[neighbour] <= cap) {
                    bestLength = length;
                    best = neighbour;
                }
            }
            if (size[root] >= minTriangles) {
                continue;
            }
            anySmall = true;
            if (best != kNone) {
                const u32 combined = size[root] + size[best];
                faces.unite(root, best);
                size[faces.find(root)] = combined;
            }
        }
        if (!anySmall) {
            break;
        }
    }
    regions.faceCount = denseLabels(faces, regions.groupCount, regions.faceOfGroup);
}

// Each group's count of triangles, counted in runs, since a mesh's triangles mostly come a group at
// a time: one count after another into the same group's would wait on each other.
std::vector<u32> groupSizes(const Regions& regions) {
    const usize count = regions.groupOfTriangle.size();
    std::vector<std::vector<std::pair<u32, u32>>> runs(parallelRangeCount(count, kGrain));
    parallelRanges(count, kGrain, [&](usize first, usize last, usize range) {
        std::vector<std::pair<u32, u32>>& out = runs[range];
        u32 current = regions.groupOfTriangle[first], length = 0;
        for (usize t = first; t < last; ++t) {
            const u32 group = regions.groupOfTriangle[t];
            if (group != current) {
                out.emplace_back(current, length);
                current = group;
                length = 0;
            }
            ++length;
        }
        out.emplace_back(current, length);
    });
    std::vector<u32> size(regions.groupCount, 0);
    for (const std::vector<std::pair<u32, u32>>& part : runs) {
        for (const auto [group, length] : part) {
            size[group] += length;
        }
    }
    return size;
}

// Groups a scan's noise cut off a smooth surface join the group around them (RegionOptions::
// islandTriangles). An island is a set of small groups that touch, each under the limit and all
// of them together within it, every side of whose triangles is shared by exactly two; every side
// it shares with the rest of the mesh is with one group, at least 16 times its size. A flat
// island, as the cap of a cylinder tessellated by a CAD program, stays: its triangles lie in a
// plane, where a spike's or a pit's do not. Renumbers the groups and their sizes; returns how many
// joined another.
u32 absorbIslands(const EdgeTable& edges, const std::vector<simd_float3>& normals, Regions& regions,
                  std::vector<u32>& size, const RegionOptions& options) {
    constexpr u32 kHostShare = 16;
    constexpr u32 kMany = kNone - 1; // bordered by more than one large group
    const float cosFlat = std::cos(0.25f * std::numbers::pi_v<float> / 180.0f);
    const u32 limit = options.islandTriangles;
    const usize triangleCount = regions.groupOfTriangle.size();
    if (limit == 0 || regions.groupCount < 2) {
        return 0;
    }
    StageTrace trace("islands");
    std::vector<u8> small(regions.groupCount, 0);
    bool anySmall = false;
    for (u32 g = 0; g < regions.groupCount; ++g) {
        small[g] = size[g] < limit ? 1 : 0;
        anySmall = anySmall || small[g] != 0;
    }
    if (!anySmall) {
        return 0;
    }

    // What each small triangle meets across its sides: a triangle of a small group, which makes
    // one island with it, or of a large one, around it. A side not shared by exactly two makes
    // its group unfit. Each side is met once: from its second corner's triangle if that is
    // small, else, in a second pass, from the first's, whose side is marked for it.
    struct Met {
        std::vector<std::pair<u32, u32>> touching, around; // small and small; small and large
        std::vector<std::pair<u32, bool>> inner;           // a side inside an island, if flat
        std::vector<u32> unfit, marked;
    };
    const auto meet = [&](Met& out, u32 t, u32 u) { // t's group is small
        const u32 a = regions.groupOfTriangle[t], b = regions.groupOfTriangle[u];
        if (small[b] == 0) {
            out.around.emplace_back(a, b);
            return;
        }
        if (a != b) {
            out.touching.emplace_back(a, b);
        }
        out.inner.emplace_back(a, simd_dot(normals[t], normals[u]) >= cosFlat);
    };
    std::vector<Met> met(parallelRangeCount(triangleCount, kGrain));
    parallelRanges(triangleCount, kGrain, [&](usize first, usize last, usize range) {
        Met& out = met[range];
        for (usize t = first; t < last; ++t) {
            const u32 group = regions.groupOfTriangle[t];
            if (small[group] == 0) {
                continue;
            }
            for (usize corner = t * 3; corner < t * 3 + 3; ++corner) {
                const u32 edge = edges.edgeOfCorner[corner];
                if (edges.uses[edge] != 2) {
                    out.unfit.push_back(group);
                    continue;
                }
                const u32 other = edges.firstCorner[edge];
                if (other != corner) {
                    meet(out, u32(t), other / 3);
                } else {
                    out.marked.push_back(edge);
                }
            }
        }
    });
    std::vector<u64> marked((usize(edges.edgeCount) + 63) / 64, 0);
    bool anyMarked = false;
    for (const Met& out : met) {
        for (const u32 edge : out.marked) {
            marked[edge / 64] |= u64(1) << (edge % 64);
            anyMarked = true;
        }
    }
    trace.lap("sides");
    const usize cornerCount = edges.edgeOfCorner.size();
    std::vector<Met> metLater(anyMarked ? parallelRangeCount(cornerCount, kGrain) : 0);
    if (anyMarked) {
        parallelRanges(cornerCount, kGrain, [&](usize first, usize last, usize range) {
            Met& out = metLater[range];
            for (usize corner = first; corner < last; ++corner) {
                const u32 edge = edges.edgeOfCorner[corner];
                if ((marked[edge / 64] >> (edge % 64) & 1) == 0) {
                    continue;
                }
                const u32 other = edges.firstCorner[edge];
                const u32 u = u32(corner / 3);
                // A small triangle's second side met its first in the first pass.
                if (other != corner && small[regions.groupOfTriangle[u]] == 0) {
                    meet(out, other / 3, u);
                }
            }
        });
    }
    std::vector<u64>().swap(marked);
    trace.lap("across");

    // Each island's size, its one large neighbour, and how flat it is, kept at its root.
    DisjointSets islands(regions.groupCount);
    std::vector<u8> unfit(regions.groupCount, 0);
    for (const std::vector<Met>* all : {&met, &metLater}) {
        for (const Met& out : *all) {
            for (const auto [a, b] : out.touching) {
                islands.unite(a, b);
            }
            for (const u32 group : out.unfit) {
                unfit[group] = 1;
            }
        }
    }
    std::vector<u32> total(regions.groupCount, 0), host(regions.groupCount, kNone);
    std::vector<u32> pairs(regions.groupCount, 0), flat(regions.groupCount, 0);
    for (u32 g = 0; g < regions.groupCount; ++g) {
        if (small[g] != 0) {
            const u32 root = islands.find(g);
            total[root] += size[g];
            unfit[root] |= unfit[g];
        }
    }
    for (const std::vector<Met>* all : {&met, &metLater}) {
        for (const Met& out : *all) {
            for (const auto [group, neighbour] : out.around) {
                const u32 root = islands.find(group);
                host[root] = host[root] == kNone || host[root] == neighbour ? neighbour : kMany;
            }
            for (const auto [group, isFlat] : out.inner) {
                const u32 root = islands.find(group);
                ++pairs[root];
                flat[root] += isFlat ? 1 : 0;
            }
        }
    }
    std::vector<Met>().swap(met);
    std::vector<Met>().swap(metLater);
    const auto joins = [&](u32 root) {
        const u32 h = host[root];
        const bool flatIsland = flat[root] >= 3 && flat[root] * 4 >= pairs[root];
        return unfit[root] == 0 && total[root] <= limit && h != kNone && h != kMany &&
               u64(size[h]) >= u64(kHostShare) * total[root] && !flatIsland;
    };

    // Each group's new number, dense, in the order of the old.
    std::vector<u32> target(regions.groupCount);
    u32 joined = 0;
    for (u32 g = 0; g < regions.groupCount; ++g) {
        target[g] = g;
        if (small[g] != 0) {
            const u32 root = islands.find(g);
            if (joins(root)) {
                target[g] = host[root];
                ++joined;
            }
        }
    }
    if (joined == 0) {
        return 0;
    }
    std::vector<u32> label(regions.groupCount, kNone);
    u32 next = 0;
    for (u32 g = 0; g < regions.groupCount; ++g) {
        if (target[g] == g) {
            label[g] = next++;
        }
    }
    std::vector<u32> joinedSize(next, 0);
    for (u32 g = 0; g < regions.groupCount; ++g) {
        target[g] = label[target[g]];
        joinedSize[target[g]] += size[g];
    }
    parallelRanges(triangleCount, kGrain, [&](usize first, usize last, usize) {
        for (usize t = first; t < last; ++t) {
            regions.groupOfTriangle[t] = target[regions.groupOfTriangle[t]];
        }
    });
    regions.groupCount = next;
    size = std::move(joinedSize);
    trace.lap("join");
    return joined;
}

Regions growRegions(const Welded& mesh, const EdgeTable& edges, const RegionOptions& options) {
    const usize triangleCount = mesh.indices.size() / 3;

    std::vector<simd_float3> normals(triangleCount);
    parallelRanges(triangleCount, kGrain, [&](usize first, usize last, usize) {
        for (usize t = first; t < last; ++t) {
            const simd_float3 a = readPosition(mesh.positions, mesh.indices[t * 3]);
            const simd_float3 b = readPosition(mesh.positions, mesh.indices[t * 3 + 1]);
            const simd_float3 c = readPosition(mesh.positions, mesh.indices[t * 3 + 2]);
            const simd_float3 n = simd_cross(b - a, c - a);
            const float length = simd_length(n);
            normals[t] = length > 0.0f ? n / length : simd_make_float3(0.0f, 0.0f, 0.0f);
        }
    });

    const float cosCrease = std::cos(options.creaseDegrees * std::numbers::pi_v<float> / 180.0f);
    StageTrace trace("grow");
    // In two passes, so threads seldom share a root. Each range of triangles first unites the
    // edges inside it, single-threaded, since no other range touches its triangles; the edges
    // between ranges, few where neighbours are near in the file as they usually are, then unite
    // through the shared, atomic path.
    DisjointSets groups(triangleCount);
    std::vector<std::vector<std::pair<u32, u32>>> between(
        parallelRangeCount(triangleCount, kGrain));
    parallelRanges(triangleCount, kGrain, [&](usize first, usize last, usize range) {
        for (usize corner = first * 3; corner < last * 3; ++corner) {
            const u32 firstCorner = edges.firstCorner[edges.edgeOfCorner[corner]];
            if (firstCorner == corner) {
                continue;
            }
            const u32 a = u32(corner / 3), b = firstCorner / 3;
            // A zero-area triangle has no normal, and it joins whatever it touches.
            const bool degenerate =
                simd_length_squared(normals[a]) == 0.0f || simd_length_squared(normals[b]) == 0.0f;
            if (degenerate || simd_dot(normals[a], normals[b]) >= cosCrease) {
                if (b >= first && b < last) {
                    groups.unite(a, b);
                } else {
                    between[range].push_back({a, b});
                }
            }
        }
    });
    parallelFor(between.size(), [&](usize range) {
        for (const auto [a, b] : between[range]) {
            groups.uniteShared(a, b);
        }
    });
    trace.lap("union by crease");
    Regions regions;
    regions.groupCount = denseLabels(groups, triangleCount, regions.groupOfTriangle);
    trace.lap("dense labels");
    std::vector<u32> size = groupSizes(regions);
    trace.lap("sizes");
    const u32 joined = absorbIslands(edges, normals, regions, size, options);
    if (traceEnabled()) {
        std::fprintf(stderr, "trace: islands    %u groups joined the group around them\n", joined);
    }
    trace.lap("islands");
    const u32 minTriangles = std::max<u32>(1, u32(triangleCount / options.maxLargeFaces));
    mergeSmallGroups(edges, regions, std::move(size), minTriangles);
    trace.lap("merge small groups");
    return regions;
}

// A surface is closed when every edge is used by exactly two triangles.
bool isClosed(const EdgeTable& edges) {
    std::vector<u8> open(parallelRangeCount(edges.uses.size(), kGrain), 0);
    parallelRanges(edges.uses.size(), kGrain, [&](usize first, usize last, usize range) {
        const u8* uses = edges.uses.data();
        open[range] =
            std::any_of(uses + first, uses + last, [](u8 count) { return count != 2; }) ? 1 : 0;
    });
    return std::none_of(open.begin(), open.end(), [](u8 o) { return o != 0; });
}

float cornerAngle(simd_float3 corner, simd_float3 toNext, simd_float3 toPrevious) {
    const simd_float3 u = simd_normalize(toNext - corner);
    const simd_float3 v = simd_normalize(toPrevious - corner);
    return std::acos(std::clamp(simd_dot(u, v), -1.0f, 1.0f));
}

// Sums each triangle's unit normal into its vertices, weighted by the corner's angle. Weighting by
// angle makes the result independent of how a surface was split into triangles: two 45 degree
// corners count the same as one 90 degree corner, whereas area weighting favours the side split in
// two and shows up as faint bands on smooth surfaces. Normals here are left unnormalised.
//
// Contributions are worked out in parallel a block at a time and summed in triangle order, so the
// sums are the same on any number of threads, and the scratch is a block's, not the mesh's.
void accumulateAngleWeightedNormals(IndexedMesh& mesh) {
    struct Contribution {
        simd_float3 normal;
        std::array<float, 3> angles;
    };
    constexpr usize kBlock = 1 << 20;
    const usize triangleCount = mesh.triangleCount();
    std::vector<Contribution> contributions(std::min(triangleCount, kBlock));
    for (usize base = 0; base < triangleCount; base += kBlock) {
        const usize count = std::min(kBlock, triangleCount - base);
        parallelRanges(count, kGrain, [&](usize first, usize last, usize) {
            for (usize i = first; i < last; ++i) {
                const usize t = base + i;
                const simd_float3 a = readPosition(mesh.positions, mesh.indices[t * 3]);
                const simd_float3 b = readPosition(mesh.positions, mesh.indices[t * 3 + 1]);
                const simd_float3 c = readPosition(mesh.positions, mesh.indices[t * 3 + 2]);
                const simd_float3 n = simd_cross(b - a, c - a);
                const float length = simd_length(n);
                if (length > 0.0f) {
                    contributions[i] = {
                        n / length,
                        {cornerAngle(a, b, c), cornerAngle(b, c, a), cornerAngle(c, a, b)}};
                } else {
                    contributions[i] = {};
                }
            }
        });
        for (usize i = 0; i < count; ++i) {
            const Contribution& contribution = contributions[i];
            const usize t = base + i;
            for (usize corner = 0; corner < 3; ++corner) {
                float* out = mesh.normals.data() + usize(mesh.indices[t * 3 + corner]) * 3;
                const simd_float3 weighted = contribution.normal * contribution.angles[corner];
                out[0] += weighted.x;
                out[1] += weighted.y;
                out[2] += weighted.z;
            }
        }
    }
}

} // namespace

// Each stage's input is freed as soon as the next has what it needs: the soup once welded, the edge
// table once the regions are grown, the welded mesh once its vertices are split. Swapping with an
// empty vector frees; assigning {} would keep the memory.
IndexedMesh buildIndexedMesh(TriangleSoup soup, const RegionOptions& options) {
    StageTrace trace("regions");
    Welded welded = weldCorners(soup.corners, soup.numbers, soup.cornerSources);
    std::vector<float>().swap(soup.corners);
    std::vector<u32>().swap(soup.cornerSources);
    trace.lap("weld");
    Regions regions;
    bool closed = false;
    {
        const EdgeTable edges = matchEdges(welded.indices);
        trace.lap("match edges");
        regions = growRegions(welded, edges, options);
        closed = isClosed(edges);
    }
    trace.lap("grow regions");

    if (traceEnabled()) {
        std::vector<u32> size(regions.groupCount, 0);
        for (u32 group : regions.groupOfTriangle) {
            ++size[group];
        }
        const u32 largest = *std::max_element(size.begin(), size.end());
        std::fprintf(stderr, "trace: regions    %u smoothing groups (largest %.1f%%), %u faces\n",
                     regions.groupCount,
                     100.0 * double(largest) / double(regions.groupOfTriangle.size()),
                     regions.faceCount);
    }

    // A final vertex is a welded position within one smoothing group.
    const usize cornerCount = welded.indices.size();
    const auto keyOf = [&](usize corner) {
        return u64(welded.indices[corner]) | u64(regions.groupOfTriangle[corner / 3]) << 32;
    };
    std::vector<u32> finalIds, firstCorner;
    const u32 vertexCount = dedupe(
        cornerCount, [&](usize c) { return mixHash(keyOf(c)); },
        [&](u32 a, u32 b) { return keyOf(a) == keyOf(b); }, finalIds, firstCorner);

    IndexedMesh mesh;
    mesh.faceCount = regions.faceCount;
    mesh.closed = closed;
    mesh.numbers = std::move(soup.numbers);
    mesh.indices = std::move(finalIds);
    mesh.positions.resize(usize(vertexCount) * 3);
    mesh.normals.assign(usize(vertexCount) * 3, 0.0f);
    mesh.faceOfVertex.resize(vertexCount);
    mesh.sources.resize(welded.sources.empty() ? 0 : vertexCount);
    parallelRanges(vertexCount, kGrain, [&](usize first, usize last, usize) {
        for (usize v = first; v < last; ++v) {
            const u32 corner = firstCorner[v];
            const float* source = welded.positions.data() + usize(welded.indices[corner]) * 3;
            std::copy_n(source, 3, mesh.positions.data() + v * 3);
            mesh.faceOfVertex[v] = regions.faceOfGroup[regions.groupOfTriangle[corner / 3]];
            if (!welded.sources.empty()) {
                mesh.sources[v] = welded.sources[welded.indices[corner]];
            }
        }
    });
    welded = {};
    regions = {};
    std::vector<u32>().swap(firstCorner);

    trace.lap("split vertices");
    accumulateAngleWeightedNormals(mesh);
    parallelRanges(vertexCount, kGrain, [&](usize first, usize last, usize) {
        for (usize v = first; v < last; ++v) {
            float* n = mesh.normals.data() + v * 3;
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (length > 0.0f) {
                n[0] /= length;
                n[1] /= length;
                n[2] /= length;
            }
        }
    });
    trace.lap("normals");
    return mesh;
}

} // namespace geo::import
