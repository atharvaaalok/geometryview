# probe runs the portable import stages on real files, natively and as WebAssembly, so the two
# builds can be compared bit for bit and timed against each other.
add_executable(probe probe/main.cpp)
target_include_directories(probe SYSTEM PRIVATE "${CMAKE_SOURCE_DIR}/ThirdParty/xxhash")
target_link_libraries(probe PRIVATE import_core geo_warnings)
if(GEO_WEBGPU_SPIKE)
    add_subdirectory(spikes/webgpu)
endif()
if(GEO_WEBGPU AND GEO_TARGET STREQUAL "wasm")
    # The WebGPU renderer in the browser, timed. See Web/renderer.
    add_executable(geometryview-webgpu-bench webgpu/web.cpp)
    target_include_directories(geometryview-webgpu-bench PRIVATE "${CMAKE_SOURCE_DIR}/Engine")
    target_link_libraries(geometryview-webgpu-bench PRIVATE engine_webgpu engine_core geo_warnings)
    set_target_properties(geometryview-webgpu-bench PROPERTIES SUFFIX ".mjs")
    target_link_options(geometryview-webgpu-bench PRIVATE
        -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB
        -sEXPORTED_FUNCTIONS=_malloc,_free,_bench_init,_bench_state,_bench_error,_bench_load,_bench_start,_bench_results,_bench_capture,_bench_capture_bytes,_bench_format,_bench_reduced
        -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString
        -sENVIRONMENT=web -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createBench)
endif()
if(GEO_TARGET STREQUAL "wasm")
    # The real file system, through Node, and room for big files.
    target_link_options(probe PRIVATE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB
                        -sEXIT_RUNTIME=1 -sSTACK_SIZE=4MB)
    if(GEO_WASM_THREADS)
        target_link_options(probe PRIVATE -sPTHREAD_POOL_SIZE=16)
    endif()
    return()
endif()

add_executable(gcli gcli/main.cpp gcli/annotate_check.mm gcli/library_command.cpp gcli/picture_file.cpp gcli/render_command.cpp
    gcli/sheet.mm)
target_include_directories(gcli PRIVATE "${CMAKE_SOURCE_DIR}/Engine")
target_link_libraries(gcli PRIVATE engine import_core geo_warnings)

# The author kit's check, run on layers as the two example programs write them: every target
# resolved, no label over another, steady while the view turns, each focus seen, and each layout as
# approved (Docs/EXTENDING.md). The layouts alone are kept: the pictures, with the paper's
# grain, are large, and golden_test holds GeometryView's own pictures.
if(TARGET geometryview-occt-worker)
    foreach(layer review measure)
        add_test(NAME annotate_check_${layer}
                 COMMAND gcli annotate-check
                     "${CMAKE_SOURCE_DIR}/Tests/data/annotate/${layer}.annotations.json"
                     "${CMAKE_SOURCE_DIR}/Tests/data/groove_block.step"
                     --golden "${CMAKE_SOURCE_DIR}/Tests/golden/annotate-check/${layer}"
                     --layouts-only --focus all
                     --out "${CMAKE_BINARY_DIR}/annotate-check/${layer}")
    endforeach()
    # An extension's drawings, alone and over the review layer: fixed text, service text, a
    # dimension that stands off and a legend, held to the same.
    add_test(NAME annotate_check_drawings
             COMMAND gcli annotate-check "${CMAKE_SOURCE_DIR}/Tests/data/groove_block.step"
                 --drawings "${CMAKE_SOURCE_DIR}/Tests/data/annotate/probe.drawings.json"
                 --golden "${CMAKE_SOURCE_DIR}/Tests/golden/annotate-check/drawings"
                 --layouts-only --out "${CMAKE_BINARY_DIR}/annotate-check/drawings")
    # Dimensions standing off either side of what they measure, upright and level, some too
    # short for their arrows or their values: each value clear of its points, the lines and the
    # model's outline, and no arrows crossing.
    add_test(NAME annotate_check_dimensions
             COMMAND gcli annotate-check "${CMAKE_SOURCE_DIR}/Tests/data/groove_block.step"
                 --drawings "${CMAKE_SOURCE_DIR}/Tests/data/annotate/dimensions.drawings.json"
                 --out "${CMAKE_BINARY_DIR}/annotate-check/dimensions")
    add_test(NAME annotate_check_review_drawings
             COMMAND gcli annotate-check
                 "${CMAKE_SOURCE_DIR}/Tests/data/annotate/review.annotations.json"
                 "${CMAKE_SOURCE_DIR}/Tests/data/groove_block.step"
                 --drawings "${CMAKE_SOURCE_DIR}/Tests/data/annotate/probe.drawings.json"
                 --golden "${CMAKE_SOURCE_DIR}/Tests/golden/annotate-check/review-drawings"
                 --layouts-only --focus all
                 --out "${CMAKE_BINARY_DIR}/annotate-check/review-drawings")
endif()

# The WebGPU renderer on Dawn, compared with Metal and timed.
if(GEO_WEBGPU)
    add_executable(geometryview-webgpu webgpu/main.mm)
    target_include_directories(geometryview-webgpu PRIVATE "${CMAKE_SOURCE_DIR}/Engine")
    target_link_libraries(geometryview-webgpu PRIVATE engine engine_webgpu import_core geo_warnings)
    set_target_properties(geometryview-webgpu PROPERTIES
        BUILD_RPATH "${CMAKE_SOURCE_DIR}/ThirdParty/.dawn/install/lib")
endif()

# Spikes are small reproducible experiments. Their results are recorded in Docs/adr.
add_executable(spike_geometry spikes/geometry_path.mm)
target_include_directories(spike_geometry PRIVATE spikes)
target_link_libraries(spike_geometry PRIVATE
    meshoptimizer geo_options "-framework Foundation" "-framework Metal" "-framework QuartzCore")
set(spike_metallib "${CMAKE_BINARY_DIR}/shaders/spike_geometry.metallib")
geo_add_metallib(spike_geometry_shaders
    OUTPUT "${spike_metallib}"
    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/spikes/geometry_path.metal"
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/spikes"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/spikes/geometry_path_shared.h"
)
add_dependencies(spike_geometry spike_geometry_shaders)

add_executable(spike_residency spikes/residency.mm)
target_link_libraries(spike_residency PRIVATE
    geo_options "-framework Foundation" "-framework Metal")
