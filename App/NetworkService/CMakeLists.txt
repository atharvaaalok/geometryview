# GeometryView's network service (ADR 0020, decision 11): an XPC service inside the app, the only
# GeometryView process on a Mac that may make network connections. The app bundles it and signs it
# with its own entitlements, so neither the app nor the helpers that parse files gain the network.
add_executable(GeometryViewNetwork MACOSX_BUNDLE main.swift "${CMAKE_SOURCE_DIR}/App/Shared/NetworkLink.swift")
set_target_properties(GeometryViewNetwork PROPERTIES
    BUNDLE_EXTENSION xpc
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    Swift_LANGUAGE_VERSION 6
)
target_compile_options(GeometryViewNetwork PRIVATE
    "$<$<COMPILE_LANGUAGE:Swift>:-warnings-as-errors>"
    "$<$<AND:$<COMPILE_LANGUAGE:Swift>,$<CONFIG:Release>>:-O>"
)
target_link_libraries(GeometryViewNetwork PRIVATE "-framework Foundation")
