// What the core knows of the files open, for whoever draws on them: enough to tell whether
// something was made for this version of a file, and face records read again from a file whose
// geometry keeps none in memory.
#pragma once

#include "base/types.h"
#include "format/blob.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace geo::annotate {

/// The file shown, to compare with a layer's ModelRef: what is known of it.
struct FileFacts {
    std::string name; // no folders; empty if not known
    std::optional<u64> bytes;
    std::optional<std::array<u8, 16>> hash;
};

/// What is known of an open file.
struct OpenFile {
    FileFacts facts;
    bool ready = false; // it has finished opening, its model and geometry all here
};

/// Face records read again from a file, where its geometry keeps none in memory: those of the
/// definitions asked for.
struct ReadFaces {
    std::vector<u32> definitions;                       // sorted
    std::vector<std::vector<format::FaceRecord>> faces; // parallel: empty where not found

    /// `definition`'s records, or none if they were not read.
    std::span<const format::FaceRecord> of(u32 definition) const;
};

} // namespace geo::annotate
