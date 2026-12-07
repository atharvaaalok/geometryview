# GeometryView's helper service (ADR 0023, X5): an XPC service inside the app that starts the
# processes that parse files. The app holds the network, for WebKit; a child inherits its parent's
# sandbox, so the importer and the OCCT workers are this service's children, in its sandbox, which
# has none. They are bundled inside it (App/CMakeLists.txt).
add_executable(GeometryViewHelpers MACOSX_BUNDLE main.c)
set_target_properties(GeometryViewHelpers PROPERTIES
    BUNDLE_EXTENSION xpc
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    C_STANDARD 17
)
target_compile_options(GeometryViewHelpers PRIVATE -Wall -Wextra -Werror)
