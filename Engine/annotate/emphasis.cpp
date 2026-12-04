#include "annotate/emphasis.h"

#include <algorithm>

namespace geo::annotate {
namespace {

// The stronger of two tone codes: the smaller, other than none.
u8 stronger(u8 a, u8 b) {
    return a == 0 ? b : b == 0 ? a : std::min(a, b);
}

} // namespace

// Kept out of line: inlined into the core, it would be built for speed rather than size.
[[gnu::noinline]] Composed compose(const LayerSet& layers, const scene::Scene& scene) {
    Composed out;
    const u32 count = scene.occurrenceCount();
    std::vector<u8> tones;
    std::vector<u8> nodeTones;
    std::vector<u32> toned; // nodes given a tone
    struct Open {
        u32 end;
        u8 code;
    };
    std::vector<Open> open; // the ranges over the next occurrence, innermost last
    for (u32 d = 0; d < scene.documentCount(); ++d) {
        const scene::Document& document = scene.document(d);
        if (!document.hasModel()) {
            continue;
        }
        const format::SegmentView& model = document.model();
        const u32 base = scene.occurrenceBase(d);
        if (base >= count) {
            continue;
        }
        const u32 span = std::min(u32(model.occurrences.size()), count - base);
        // The strongest tone each node is given, however many targets name it.
        nodeTones.assign(model.nodes.size(), 0);
        toned.clear();
        for (const LayerSet::Shown& shown : layers.layers()) {
            if (shown.document != d || !shown.report) {
                continue;
            }
            for (const Outcome& outcome : shown.report->outcomes) {
                const Resolution& r = outcome.resolution;
                if (r.status != Status::Ok) {
                    continue; // never toned, nor guessed at
                }
                const Emphasis& emphasis =
                    shown.layer.items[outcome.item].emphasis[outcome.emphasis];
                const u8 code = toneCode(emphasis.tone);
                if (!emphasis.target.faces.empty()) {
                    for (const FaceRef& face : r.faces) {
                        if (face.occurrence < span) {
                            out.faceTones.push_back({base + face.occurrence, face.face, code});
                        }
                    }
                    continue;
                }
                for (const u32 n : r.nodes) {
                    if (n < nodeTones.size()) {
                        if (nodeTones[n] == 0) {
                            toned.push_back(n);
                        }
                        nodeTones[n] = stronger(nodeTones[n], code);
                    }
                }
            }
        }
        if (toned.empty()) {
            continue;
        }
        if (tones.empty()) {
            tones.assign(count, 0);
        }
        // Each occurrence takes the strongest tone of the nodes over it. A tree's ranges nest, so
        // in depth-first order, which is the nodes' own, a stack of the ranges still open paints
        // each occurrence once, in time linear in the occurrences. A malformed file's crossing
        // ranges are painted in some order, never outside the file.
        std::sort(toned.begin(), toned.end());
        u32 at = 0; // painted up to here
        const auto paint = [&](u32 to, u8 code) {
            if (at < to) {
                std::fill(tones.begin() + base + at, tones.begin() + base + to, code);
                at = to;
            }
        };
        for (const u32 n : toned) {
            const u8 tone = nodeTones[n];
            const u32 first = std::min(model.nodes[n].firstOccurrence, span);
            const u32 end = std::min(model.nodes[n].occurrenceEnd, span);
            if (first >= end) {
                continue;
            }
            while (!open.empty() && open.back().end <= first) {
                paint(open.back().end, open.back().code);
                open.pop_back();
            }
            if (open.empty()) {
                at = std::max(at, first);
            } else {
                paint(first, open.back().code);
            }
            open.push_back({end, open.empty() ? tone : stronger(open.back().code, tone)});
        }
        for (; !open.empty(); open.pop_back()) {
            paint(open.back().end, open.back().code);
        }
    }
    if (tones.empty() && out.faceTones.empty()) {
        return {};
    }
    if (tones.empty()) {
        tones.assign(count, 0); // faces only: the rest goes quiet all the same
    }
    // One entry a face, the strongest, and as strong as its whole occurrence's tone. Sorted as
    // (occurrence, face × 8 + tone) pairs, a sort the address index has already, so the strongest
    // of a face comes first. A face past 2^29 in its part, which no real part has, is not toned.
    std::vector<std::pair<u32, u32>> keys;
    keys.reserve(out.faceTones.size());
    for (const Composed::FaceTone& face : out.faceTones) {
        if (face.face < (1u << 29)) {
            keys.emplace_back(face.occurrence, face.face << 3 | face.tone);
        }
    }
    std::sort(keys.begin(), keys.end());
    out.faceTones.clear();
    for (const auto& [occurrence, packed] : keys) {
        const u32 face = packed >> 3;
        if (out.faceTones.empty() || out.faceTones.back().occurrence != occurrence ||
            out.faceTones.back().face != face) {
            out.faceTones.push_back(
                {occurrence, face, stronger(u8(packed & 7), tones[occurrence])});
        }
    }
    out.tones = std::move(tones);
    return out;
}

void toneFaces(model::FaceState& state, std::span<const Composed::FaceTone> faces) {
    for (const Composed::FaceTone& face : faces) {
        state.setFaceTone(face.occurrence, face.face, face.tone);
    }
}

} // namespace geo::annotate
