#!/bin/zsh
# Builds the fuzz targets with Homebrew LLVM's libFuzzer and runs each for a while.
#
# Usage: Tools/fuzz.sh [seconds per target, default 300]
set -euo pipefail
root=${0:A:h:h}
seconds=${1:-300}
llvm=$(brew --prefix llvm)
out=$root/build/fuzz
mkdir -p $out
# base/about.cpp takes the version from CMake; nothing here prints it.
flags=(-std=c++23 -O1 -g -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer
       -DGEO_VERSION='"fuzz"' -I$root/Engine -I$root/Engine/include -I$root/Import
       -isysroot $(xcrun --show-sdk-path))
base=($root/Engine/base/*.cpp)
build() {
    local name=$1; shift
    $llvm/bin/clang++ $flags $root/Tests/fuzz/$name.cpp $@ $base -o $out/$name
}
build fuzz_part21 $root/Import/step/part21.cpp
build fuzz_stl $root/Import/stl/stl_reader.cpp
build fuzz_blob $root/Import/format/blob.cpp $root/Engine/annotate/address.cpp
build fuzz_stream $root/Engine/scene/segment.cpp $root/Import/format/blob.cpp
build fuzz_annotations $root/Engine/kit/layer.cpp $root/Engine/annotate/read.cpp \
    $root/Engine/annotate/address.cpp \
    $root/Engine/annotate/drawing.cpp $root/Engine/annotate/marks.cpp \
    $root/Engine/render/labels.cpp $root/Engine/annotate/layout.cpp $root/Engine/render/style.cpp \
    $root/Engine/render/looks.cpp $root/Engine/scene/scene.cpp $root/Engine/kit/detail.cpp \
    $root/Engine/gallery/panel.cpp $root/Engine/gallery/display.cpp $root/Engine/gallery/text.cpp \
    $root/Import/format/blob.cpp
build fuzz_drawings $root/Engine/annotate/drawings.cpp $root/Engine/annotate/strokes.cpp \
    $root/Engine/annotate/read.cpp $root/Engine/annotate/address.cpp \
    $root/Engine/annotate/drawing.cpp $root/Engine/annotate/marks.cpp \
    $root/Engine/render/labels.cpp $root/Engine/annotate/layout.cpp $root/Engine/render/style.cpp \
    $root/Engine/render/looks.cpp $root/Engine/scene/scene.cpp $root/Import/format/blob.cpp \
    $root/Import/format/mesh_request.cpp $root/Engine/nav/camera.cpp \
    $root/Engine/render/colour_maps.cpp
build fuzz_appearances $root/Engine/annotate/appearances.cpp $root/Engine/annotate/read.cpp \
    $root/Engine/annotate/address.cpp $root/Engine/annotate/drawing.cpp \
    $root/Engine/model/face_state.cpp $root/Engine/scene/scene.cpp $root/Import/format/blob.cpp \
    $root/Import/format/mesh_request.cpp
build fuzz_mesh_request $root/Import/format/mesh_request.cpp
build fuzz_programs $root/Engine/annotate/programs.cpp $root/Engine/gallery/panel.cpp \
    $root/Engine/render/style.cpp $root/Engine/render/looks.cpp $root/Engine/scene/scene.cpp \
    $root/Engine/gallery/display.cpp $root/Engine/gallery/text.cpp $root/Import/format/blob.cpp \
    $root/Engine/annotate/address.cpp
build fuzz_style $root/Engine/render/style_data.cpp $root/Engine/render/style.cpp \
    $root/Engine/render/looks.cpp $root/Engine/scene/scene.cpp $root/Import/format/blob.cpp \
    $root/Engine/annotate/address.cpp
for name in fuzz_part21 fuzz_stl fuzz_blob fuzz_stream fuzz_annotations fuzz_drawings \
            fuzz_appearances fuzz_mesh_request fuzz_programs fuzz_style; do
    mkdir -p $out/corpus/$name
    # Valid inputs to start from, where a target has them: a fuzzer seldom finds its way past a
    # format's header from nothing.
    if [[ -d $root/Tests/fuzz/seeds/$name ]]; then
        cp -n $root/Tests/fuzz/seeds/$name/* $out/corpus/$name/ 2>/dev/null || true
    fi
    echo "== $name, $seconds s"
    $out/$name -max_total_time=$seconds -max_len=65536 -print_final_stats=1 $out/corpus/$name \
        2>&1 | grep -E "Done|stat::number_of_executed_units|ERROR|SUMMARY|crash" || true
done
