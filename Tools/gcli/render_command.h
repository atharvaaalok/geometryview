// gcli render: one cache file drawn to a PNG, or many in one run.
#pragma once

#include <cstddef>
#include <cstdint>

namespace geo::gcli {

/// gcli render <metallib> <blob> <png> [positional options | --flags], or
/// gcli render <metallib> --batch [--same-scale] < shots. Returns the process's exit status.
int renderCommand(int argc, const char** argv);

/// Packs an annotation layer's meshes as an import packs a mesh file, here in the process, as gcli
/// imports: into a file with no name, which goes when the engine closes it. For
/// GeoRenderOptions.pack_meshes.
int packMeshesInProcess(const uint8_t* request, size_t size, void* context);

} // namespace geo::gcli
