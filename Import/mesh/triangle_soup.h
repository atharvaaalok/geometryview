// The output of a mesh file parser: triangles with no connectivity.
#pragma once

#include "base/types.h"

#include <string>
#include <vector>

namespace geo::import {

struct TriangleSoup {
    std::vector<float> corners; // nine floats per triangle
    /// Each triangle's number in its file, from 0, where some of the file's were dropped; empty
    /// where triangle t is the file's t, as it nearly always is.
    std::vector<u32> numbers;
    std::vector<std::string> warnings;

    usize triangleCount() const { return corners.size() / 9; }
};

} // namespace geo::import
