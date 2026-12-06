// Parallel de-duplication, shared by vertex welding and edge matching.
#pragma once

#include "base/parallel.h"
#include "base/types.h"

#include <algorithm>
#include <array>
#include <bit>
#include <vector>

namespace geo::import {

/// Assigns each of `count` items an id, equal items sharing one. Returns the unique count, fills
/// `ids[item]`, and fills `firstItem[id]` with one representative of each id, and, if given,
/// `shared[id]` with how many items share it, up to 255.
///
/// Items are partitioned by the top bits of their hash, so each partition can be processed
/// independently and without locks. The result does not depend on the number of threads.
template <typename Hash, typename Equal>
u32 dedupe(usize count, Hash&& hash, Equal&& equal, std::vector<u32>& ids,
           std::vector<u32>& firstItem, std::vector<u8>* shared = nullptr) {
    constexpr usize kPartitionBits = 8;
    constexpr usize kPartitions = usize(1) << kPartitionBits;
    constexpr usize kGrain = 1 << 16;
    constexpr u32 kEmpty = 0xFFFFFFFF;
    const auto partitionOf = [](u32 h) { return usize(h >> (32 - kPartitionBits)); };

    // Each item keeps its hash's top 32 bits: the top few pick its partition and the rest its slot,
    // and `equal` settles any two that agree. A whole 64-bit hash per item would double this array,
    // the largest here, for a large mesh's corners. Which ids items get depends only on their
    // partitions and their order, so it is the same either way.
    std::vector<u32> hashes(count);
    parallelRanges(count, kGrain, [&](usize first, usize last, usize) {
        for (usize i = first; i < last; ++i) {
            hashes[i] = u32(u64(hash(i)) >> 32);
        }
    });

    // Count per range and partition, then place members. Ranges write from their own cursors, so
    // this needs no synchronisation and keeps item order within each partition, which keeps the
    // output deterministic.
    const usize ranges = parallelRangeCount(count, kGrain);
    std::vector<std::array<usize, kPartitions>> counts(ranges);
    parallelRanges(count, kGrain, [&](usize first, usize last, usize range) {
        std::array<usize, kPartitions>& local = counts[range];
        local.fill(0);
        for (usize i = first; i < last; ++i) {
            ++local[partitionOf(hashes[i])];
        }
    });
    std::array<usize, kPartitions + 1> offsets{};
    std::vector<std::array<usize, kPartitions>> cursors(ranges);
    usize placed = 0;
    for (usize p = 0; p < kPartitions; ++p) {
        offsets[p] = placed;
        for (usize range = 0; range < ranges; ++range) {
            cursors[range][p] = placed;
            placed += counts[range][p];
        }
    }
    offsets[kPartitions] = placed;

    std::vector<u32> members(count);
    parallelRanges(count, kGrain, [&](usize first, usize last, usize range) {
        std::array<usize, kPartitions>& cursor = cursors[range];
        for (usize i = first; i < last; ++i) {
            members[cursor[partitionOf(hashes[i])]++] = u32(i);
        }
    });

    // Each partition assigns ids from zero, and its base is added afterwards.
    ids.resize(count);
    std::vector<std::vector<u32>> uniques(kPartitions);
    std::vector<std::vector<u8>> shares(shared != nullptr ? kPartitions : 0);
    parallelFor(kPartitions, [&](usize p) {
        const usize size = offsets[p + 1] - offsets[p];
        if (size == 0) {
            return;
        }
        const usize capacity = std::bit_ceil(size * 2);
        std::vector<u32> table(capacity, kEmpty);
        std::vector<u32>& unique = uniques[p];
        std::vector<u8>* share = shared != nullptr ? &shares[p] : nullptr;
        for (usize m = offsets[p]; m < offsets[p + 1]; ++m) {
            const u32 item = members[m];
            const u32 h = hashes[item];
            usize slot = usize(h) & (capacity - 1);
            while (true) {
                const u32 existing = table[slot];
                if (existing == kEmpty) {
                    table[slot] = u32(unique.size());
                    ids[item] = u32(unique.size());
                    unique.push_back(item);
                    if (share != nullptr) {
                        share->push_back(1);
                    }
                    break;
                }
                const u32 candidate = unique[existing];
                if (hashes[candidate] == h && equal(candidate, item)) {
                    ids[item] = existing;
                    if (share != nullptr && (*share)[existing] < 255) {
                        ++(*share)[existing];
                    }
                    break;
                }
                slot = (slot + 1) & (capacity - 1);
            }
        }
    });

    std::array<u32, kPartitions + 1> bases{};
    for (usize p = 0; p < kPartitions; ++p) {
        bases[p + 1] = bases[p] + u32(uniques[p].size());
    }
    const u32 total = bases[kPartitions];
    firstItem.resize(total);
    if (shared != nullptr) {
        shared->resize(total);
    }
    parallelFor(kPartitions, [&](usize p) {
        const u32 base = bases[p];
        for (usize m = offsets[p]; m < offsets[p + 1]; ++m) {
            ids[members[m]] += base;
        }
        std::copy(uniques[p].begin(), uniques[p].end(), firstItem.begin() + base);
        if (shared != nullptr) {
            std::copy(shares[p].begin(), shares[p].end(), shared->begin() + base);
        }
    });
    return total;
}

/// Mixes a 64-bit value. Input bit patterns such as float coordinates are far from uniform.
constexpr u64 mixHash(u64 value) {
    value ^= value >> 33;
    value *= 0xFF51AFD7ED558CCDull;
    value ^= value >> 33;
    value *= 0xC4CEB9FE1A85EC53ull;
    value ^= value >> 33;
    return value;
}

} // namespace geo::import
