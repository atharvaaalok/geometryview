// Marks code no frame waits on, such as the engine's start or a layer being set: built for size in
// WebAssembly, where every byte is downloaded, and kept out of line, so its callees are built for
// size with it. Elsewhere it is built as the rest is.
#pragma once

#if defined(__EMSCRIPTEN__)
#define GEO_FOR_SIZE [[clang::minsize, clang::noinline]]
#else
#define GEO_FOR_SIZE
#endif
