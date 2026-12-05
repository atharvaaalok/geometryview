// gcli annotate-check: an annotation layer held, in every picture its users might see it in, to
// what GeometryView holds its own layers to.
#pragma once

namespace geo::gcli {

/// gcli annotate-check <layer.json> <model> [--golden DIR [--approve]] [--flags]. Returns the
/// process's exit status: 0 when every check passed, 1 when one failed, 2 for a usage error.
int annotateCheckCommand(int argc, const char** argv);

} // namespace geo::gcli
