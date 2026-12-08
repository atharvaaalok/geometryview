add_subdirectory(NetworkService)
add_subdirectory(HelperService)

file(GLOB_RECURSE app_sources CONFIGURE_DEPENDS Sources/*.swift)
add_executable(GeometryView MACOSX_BUNDLE ${app_sources} Shared/NetworkLink.swift)

set_target_properties(GeometryView PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Resources/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.aalok.geometryview"
    MACOSX_BUNDLE_BUNDLE_NAME "GeometryView"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    Swift_LANGUAGE_VERSION 6
)
target_compile_options(GeometryView PRIVATE
    "$<$<COMPILE_LANGUAGE:Swift>:SHELL:-I ${CMAKE_SOURCE_DIR}/Engine/include>"
    "$<$<COMPILE_LANGUAGE:Swift>:-warnings-as-errors>"
    "$<$<AND:$<COMPILE_LANGUAGE:Swift>,$<CONFIG:Release>>:-O>"
)
target_link_libraries(GeometryView PRIVATE engine "-framework AppKit" "-framework WebKit")
target_link_options(GeometryView PRIVATE
    "$<$<CONFIG:Release>:SHELL:-Xlinker -dead_strip>"
)
add_dependencies(GeometryView engine_shaders geometryview-import geometryview-occt-worker GeometryViewNetwork
    GeometryViewHelpers)
# The bundle gets the shaders, the helpers and the network service below, after it links: a change
# to any of them alone relinks the app too, or the bundle would keep the old ones.
set_property(TARGET GeometryView APPEND PROPERTY LINK_DEPENDS "${GEO_METALLIB}"
    "$<TARGET_FILE:geometryview-import>" "$<TARGET_FILE:geometryview-occt-worker>"
    "$<TARGET_FILE:GeometryViewNetwork>" "$<TARGET_FILE:GeometryViewHelpers>")

# The icon, made from its 1024 px master.
set(app_icon "${CMAKE_CURRENT_BINARY_DIR}/AppIcon.icns")
add_custom_command(OUTPUT "${app_icon}"
    COMMAND "${CMAKE_SOURCE_DIR}/Tools/make_icons.sh" "${app_icon}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Resources/AppIcon.png" "${CMAKE_SOURCE_DIR}/Tools/make_icons.sh"
    COMMENT "Making the app icon"
    VERBATIM
)
add_custom_target(app_icon DEPENDS "${app_icon}")
add_dependencies(GeometryView app_icon)
# A new icon relinks the app, as the chrome's icons below do, so the bundle gets it and is signed again.
set_property(TARGET GeometryView APPEND PROPERTY LINK_DEPENDS "${app_icon}")
# So do new entitlements: the bundle is signed with them after it links.
set_property(TARGET GeometryView APPEND PROPERTY LINK_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/GeometryView.entitlements"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/Helper.entitlements"
    "${CMAKE_CURRENT_SOURCE_DIR}/NetworkService/Network.entitlements")

file(GLOB font_files CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/ThirdParty/ibm-plex-mono/*.ttf")
# The chrome's icons, shared with the web viewer (App/Sources/Design/Icons.swift reads them). A
# change to them relinks the app, so the bundle is copied and signed again.
set(chrome_icons "${CMAKE_SOURCE_DIR}/Web/viewer/icons.js")
set_property(TARGET GeometryView APPEND PROPERTY LINK_DEPENDS "${chrome_icons}")
# Extensions inside the app (ADR 0023, X5): the page's host of them, frame, library and hub, and
# the Mac's host page, which a web view no one sees runs (App/Sources/Application/Extensions.swift).
set(extension_files "${CMAKE_SOURCE_DIR}/Web/viewer/extensions.js"
    "${CMAKE_SOURCE_DIR}/Web/viewer/extension-frame.html" "${CMAKE_SOURCE_DIR}/Web/viewer/frames.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/extension-host.html"
    # HTML panels (X6): the page's frame for one, and the Mac's page that holds it.
    "${CMAKE_SOURCE_DIR}/Web/viewer/panels.js"
    "${CMAKE_SOURCE_DIR}/Web/viewer/extension-panel.html"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/extension-panel-host.html"
    # The Extensions page (X8): the page's own, in a sheet, with what it draws with.
    "${CMAKE_SOURCE_DIR}/Web/viewer/extensions-page.js" "${CMAKE_SOURCE_DIR}/Web/viewer/ui.js"
    # Its own store, where no launcher keeps the person's packages (0.12).
    "${CMAKE_SOURCE_DIR}/Web/viewer/extensions-store.js"
    "${CMAKE_SOURCE_DIR}/Web/viewer/viewer.css"
    "${CMAKE_CURRENT_SOURCE_DIR}/Resources/extensions-page-host.html")
set(extension_api_files "${CMAKE_SOURCE_DIR}/Web/viewer/api/inside.js"
    "${CMAKE_SOURCE_DIR}/Web/viewer/api/sessions.js" "${CMAKE_SOURCE_DIR}/Web/viewer/api/view.js"
    # The install sheet's words, and what they read (extensions-page.js).
    "${CMAKE_SOURCE_DIR}/Web/viewer/api/install.js" "${CMAKE_SOURCE_DIR}/Web/viewer/api/catalogue.js"
    "${CMAKE_SOURCE_DIR}/Web/viewer/api/manifest.js" "${CMAKE_SOURCE_DIR}/Web/viewer/api/zip.js"
    "${CMAKE_SOURCE_DIR}/Web/viewer/api/kinds.js")
set_property(TARGET GeometryView APPEND PROPERTY LINK_DEPENDS ${extension_files} ${extension_api_files})
set(bundle_resources "$<TARGET_BUNDLE_CONTENT_DIR:GeometryView>/Resources")
set(helper_folder "$<TARGET_BUNDLE_CONTENT_DIR:GeometryView>/XPCServices/GeometryViewHelpers.xpc/Contents/MacOS")
add_custom_command(TARGET GeometryView POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle_resources}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GEO_METALLIB}" "${bundle_resources}/default.metallib"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${app_icon}" "${bundle_resources}/AppIcon.icns"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle_resources}/Fonts"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${font_files} "${bundle_resources}/Fonts/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${chrome_icons}" "${bundle_resources}/icons.js"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle_resources}/extensions/api"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${extension_files} "${bundle_resources}/extensions/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${extension_api_files} "${bundle_resources}/extensions/api/"
    # The helper service, offline, and inside it the helpers that parse files, its children, which
    # inherit its sandbox (ADR 0023, X5). None is left in the app's own folder from older builds.
    COMMAND ${CMAKE_COMMAND} -E rm -f "$<TARGET_BUNDLE_CONTENT_DIR:GeometryView>/MacOS/geometryview-import"
            "$<TARGET_BUNDLE_CONTENT_DIR:GeometryView>/MacOS/geometryview-occt-worker"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:GeometryView>/XPCServices"
    COMMAND rsync -a --delete "$<TARGET_BUNDLE_DIR:GeometryViewHelpers>"
            "$<TARGET_BUNDLE_CONTENT_DIR:GeometryView>/XPCServices/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:geometryview-import>"
            "${helper_folder}/geometryview-import"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:geometryview-occt-worker>"
            "${helper_folder}/geometryview-occt-worker"
    COMMAND codesign --force --sign - --options runtime
            --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/Resources/Helper.entitlements"
            "${helper_folder}/geometryview-import" "${helper_folder}/geometryview-occt-worker"
    COMMAND codesign --force --sign - --options runtime
            --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/HelperService/Helpers.entitlements"
            "$<TARGET_BUNDLE_CONTENT_DIR:GeometryView>/XPCServices/GeometryViewHelpers.xpc"
    # The network service, with entitlements of its own: the network, and reading ~/.geometryview.
    COMMAND rsync -a --delete "$<TARGET_BUNDLE_DIR:GeometryViewNetwork>"
            "$<TARGET_BUNDLE_CONTENT_DIR:GeometryView>/XPCServices/"
    COMMAND codesign --force --sign - --options runtime
            --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/NetworkService/Network.entitlements"
            "$<TARGET_BUNDLE_CONTENT_DIR:GeometryView>/XPCServices/GeometryViewNetwork.xpc"
    COMMAND codesign --force --sign - --options runtime
            --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/Resources/GeometryView.entitlements"
            "$<TARGET_BUNDLE_DIR:GeometryView>"
    COMMENT "Bundling resources and signing GeometryView.app"
    VERBATIM
)

# cmake --build --preset release --target install-app puts the app in /Applications, where
# Spotlight, Launchpad, the Dock and Finder's Open With find it, and registers it, so STEP and STL
# files open in it. A copy already there is mirrored: files a newer build dropped go too.
set(GEO_APP_INSTALL_DIR "/Applications" CACHE PATH "Where install-app puts GeometryView.app")
if(GEO_APP_INSTALL_DIR STREQUAL "")
    message(FATAL_ERROR "GEO_APP_INSTALL_DIR must name a folder")
endif()
add_custom_target(install-app
    COMMAND rsync -a --delete "$<TARGET_BUNDLE_DIR:GeometryView>/"
            "${GEO_APP_INSTALL_DIR}/GeometryView.app/"
    COMMAND /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
            -f "${GEO_APP_INSTALL_DIR}/GeometryView.app"
    COMMAND ${CMAKE_COMMAND} -E echo "Installed ${GEO_APP_INSTALL_DIR}/GeometryView.app"
    DEPENDS GeometryView
    VERBATIM
)

# Back and forward keep the web viewer's rules: both run Tests/data/navigation.json.
add_test(NAME navigation
    COMMAND sh -c "\"$<TARGET_FILE:GeometryView>\" --navigation-check < \"${CMAKE_SOURCE_DIR}/Tests/data/navigation.json\"")

# The layers beside a model are found as the web viewer finds them: both run Tests/data/beside-layers.json.
add_test(NAME beside-layers
    COMMAND sh -c "\"$<TARGET_FILE:GeometryView>\" --beside-check < \"${CMAKE_SOURCE_DIR}/Tests/data/beside-layers.json\"")

# The focus steps as the engine and the web viewer step it: all run Tests/data/focus-step.json.
add_test(NAME focus-step
    COMMAND sh -c "\"$<TARGET_FILE:GeometryView>\" --focus-step-check < \"${CMAKE_SOURCE_DIR}/Tests/data/focus-step.json\"")
