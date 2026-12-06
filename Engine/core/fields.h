// Drawings' meshes coloured by values given for their points (ADR 0023, "Drawing"): each value
// found at the packed vertices that came from its point, as the GPU draws them.
#pragma once

#include "annotate/marks.h"
#include "base/types.h"
#include "render/colour_maps.h"
#include "scene/scene.h"

#include <span>
#include <vector>

namespace geo::engine {

/// A field as the shaders draw it: at each packed vertex of its mesh, how far along its map, 0 to
/// 1, or below 0 for a vertex whose point is not known.
struct FieldLook {
    std::vector<float> along;
    render::ColourMap map{};
};

/// Each mesh occurrence's field, as a place in `fields` or kNone.
struct MeshFields {
    std::vector<FieldLook> fields;
    std::vector<u32> ofOccurrence; // as meshOfOccurrence, the packed document's occurrences
    static constexpr u32 kNone = 0xFFFFFFFF;

    bool empty() const { return fields.empty(); }
};

/// The meshes' fields at their packed vertices. A mesh's definition in `packed` is its place among
/// `meshes`; one packed without its vertices' points has no field.
MeshFields meshFields(std::span<const annotate::MarkMesh> meshes,
                      std::span<const annotate::MarkField> fields, const scene::Document& packed,
                      std::span<const u32> meshOfOccurrence);

} // namespace geo::engine
