#include "core/fields.h"

#include <algorithm>
#include <cmath>

namespace geo::engine {

MeshFields meshFields(std::span<const annotate::MarkMesh> meshes,
                      std::span<const annotate::MarkField> fields, const scene::Document& packed,
                      std::span<const u32> meshOfOccurrence) {
    MeshFields out;
    if (fields.empty()) {
        return out;
    }
    std::vector<u32> ofMesh(meshes.size(), MeshFields::kNone);
    for (u32 m = 0; m < meshes.size(); ++m) {
        const u32 f = meshes[m].field;
        const format::DefinitionRecord* record = packed.geometry(m);
        const scene::Segment* segment = packed.geometrySegment(m);
        if (f >= fields.size() || record == nullptr || segment == nullptr) {
            continue;
        }
        const std::span<const u32> points = segment->view().vertexSources;
        if (usize(record->firstVertex) + record->vertexCount > points.size()) {
            continue; // packed before vertices knew their points
        }
        const annotate::MarkField& field = fields[f];
        const float span = field.high - field.low;
        FieldLook look;
        look.map = field.map;
        look.along.resize(record->vertexCount);
        for (u32 v = 0; v < record->vertexCount; ++v) {
            const u32 point = points[record->firstVertex + v];
            if (point >= field.values.size()) {
                look.along[v] = -1.0f;
                continue;
            }
            const float t = span > 0.0f ? (field.values[point] - field.low) / span : 0.5f;
            look.along[v] = std::clamp(std::isfinite(t) ? t : 0.5f, 0.0f, 1.0f);
        }
        ofMesh[m] = u32(out.fields.size());
        out.fields.push_back(std::move(look));
    }
    if (out.fields.empty()) {
        return out;
    }
    out.ofOccurrence.reserve(meshOfOccurrence.size());
    for (const u32 m : meshOfOccurrence) {
        out.ofOccurrence.push_back(m < ofMesh.size() ? ofMesh[m] : MeshFields::kNone);
    }
    return out;
}

} // namespace geo::engine
