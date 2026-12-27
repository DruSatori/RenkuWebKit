include(Headers.cmake)
include(Platform/Curl.cmake)

file(MAKE_DIRECTORY ${DERIVED_SOURCES_HAIKU_API_DIR})

configure_file(UIProcess/API/haiku/WebKitVersion.h.in ${DERIVED_SOURCES_HAIKU_API_DIR}/WebKitVersion.h)

# WebKitInfo reports the upstream WebKit version from Version.xcconfig.
include(WebKitVersion)
set_source_files_properties(UIProcess/API/haiku/WebKitInfo.cpp PROPERTIES
    COMPILE_DEFINITIONS "WEBKIT_VERSION_STRING=\"${WEBKIT_MAC_VERSION}\"")

# Public Haiku API, the same headers as WebKitLegacy's Haiku API so
# applications such as WebPositive build against either. WebPage.h sits in
# public/ in the tree because WebKit has its own WebPage.h on the include path.
# Installed into their own directory: develop/headers already holds the
# WebKitLegacy headers of the same names.
set(WebKit_HAIKU_API_HEADERS
    UIProcess/API/haiku/WebDownload.h
    UIProcess/API/haiku/WebKitInfo.h
    UIProcess/API/haiku/WebSettings.h
    UIProcess/API/haiku/WebView.h
    UIProcess/API/haiku/WebViewConstants.h
    UIProcess/API/haiku/WebWindow.h
    UIProcess/API/haiku/public/WebPage.h
)
install(FILES ${WebKit_HAIKU_API_HEADERS} DESTINATION "${CMAKE_INSTALL_PREFIX}/develop/headers/WebKit2")

# Web Inspector frontend: built with WebKit and installed where
# inspectorBaseDirectory() (Shared/haiku/WebInspectorResourcesHaiku.h) finds it,
# <prefix>/data/WebKit/inspector next to <prefix>/lib/libWebKit.so.
if (ENABLE_WEBINSPECTORUI)
    list(APPEND WebKit_DEPENDENCIES WebInspectorUI)
    install(DIRECTORY "${WebInspectorUI_DERIVED_SOURCES_DIR}/InspectorResources/WebInspectorUI/"
        DESTINATION "${CMAKE_INSTALL_PREFIX}/${DATA_INSTALL_DIR}/inspector")
endif ()


list(APPEND WebKit_SOURCES
    NetworkProcess/NetworkDataTaskDataURL.cpp
    NetworkProcess/Classifier/WebResourceLoadStatisticsStore.cpp
    NetworkProcess/haiku/NetworkProcessMainHaiku.cpp

    Platform/classifier/ResourceLoadStatisticsClassifier.cpp

    Platform/haiku/ModuleHaiku.cpp

    Platform/IPC/haiku/IPCSemaphoreHaiku.cpp
    Platform/IPC/unix/ArgumentCodersUnix.cpp
    Platform/IPC/unix/ConnectionUnix.cpp
    Platform/IPC/unix/IPCUtilitiesUnix.cpp

    Platform/unix/LoggingUnix.cpp

    Shared/haiku/NativeWebMouseEventHaiku.cpp
    Shared/haiku/NativeWebKeyboardEventHaiku.cpp
    Shared/haiku/NativeWebWheelEventHaiku.cpp
    Shared/haiku/ProcessExecutablePathHaiku.cpp
    Shared/haiku/WebEventFactory.cpp
    Shared/haiku/WebMemorySamplerHaiku.cpp
    Shared/unix/AuxiliaryProcessMain.cpp

    UIProcess/DefaultUndoController.cpp
    UIProcess/LegacySessionStateCodingNone.cpp
    UIProcess/API/haiku/APIContentRuleListStoreHaiku.cpp
    UIProcess/API/haiku/DownloadClientHaiku.cpp
    UIProcess/API/haiku/FindClientHaiku.cpp
    UIProcess/API/haiku/IconLoadingClientHaiku.cpp
    UIProcess/API/haiku/NavigationClient.cpp
    UIProcess/API/haiku/PageClientImplHaiku.cpp
    UIProcess/API/haiku/UIClientHaiku.cpp
    UIProcess/API/haiku/WebColorPickerHaiku.cpp
    UIProcess/API/haiku/WebDateTimePickerHaiku.cpp
    UIProcess/API/haiku/WebDownload.cpp
    UIProcess/API/haiku/WebKitInfo.cpp
    UIProcess/API/haiku/WebPage.cpp
    UIProcess/API/haiku/WebSettings.cpp
    UIProcess/API/haiku/WebView.cpp
    UIProcess/API/haiku/WebWindow.cpp
    UIProcess/haiku/BackingStoreHaiku.cpp
    UIProcess/haiku/TextCheckerHaiku.cpp
    UIProcess/haiku/WebContextMenuProxyHaiku.cpp
    UIProcess/haiku/WebPageProxyHaiku.cpp
    UIProcess/haiku/WebPopupMenuProxyHaiku.cpp
    UIProcess/haiku/WebProcessPoolHaiku.cpp
    UIProcess/Inspector/haiku/WebInspectorUIProxyHaiku.cpp
    UIProcess/Launcher/haiku/ProcessLauncherHaiku.cpp
    UIProcess/WebsiteData/haiku/WebsiteDataStoreHaiku.cpp

    WebProcess/haiku/WebProcessHaiku.cpp
    WebProcess/haiku/WebProcessMainHaiku.cpp
    WebProcess/InjectedBundle/haiku/InjectedBundleHaiku.cpp
    WebProcess/WebPage/haiku/WebInspectorHaiku.cpp
    WebProcess/WebPage/haiku/WebPageHaiku.cpp
    WebProcess/WebCoreSupport/haiku/WebEditorClientHaiku.cpp
)

if (USE_COORDINATED_GRAPHICS)
    list(APPEND WebKit_SOURCES
        WebProcess/WebPage/CoordinatedGraphics/AcceleratedSurfaceHaiku.cpp
        WebProcess/WebPage/CoordinatedGraphics/CompositingRunLoop.cpp
        WebProcess/WebPage/CoordinatedGraphics/CoordinatedSceneStatePlayStation.cpp
        WebProcess/WebPage/CoordinatedGraphics/LayerTreeHostHaiku.cpp
        WebProcess/WebPage/CoordinatedGraphics/ThreadedCompositorHaiku.cpp
        WebProcess/WebPage/CoordinatedGraphics/ThreadedDisplayRefreshMonitorPlayStation.cpp
    )
endif ()

if (USE_TEXTURE_MAPPER)
    list(APPEND WebKit_SOURCES
        UIProcess/CoordinatedGraphics/DrawingAreaProxyCoordinatedGraphics.cpp
        WebProcess/WebPage/CoordinatedGraphics/DrawingAreaCoordinatedGraphics.cpp
    )
endif ()

# TODO: It would be nice to use Haiku's networking stack. That way we don't
# have to depend on curl. It is largely unimplemented currently, however.
if (NOT USE_CURL)
    list(APPEND WebKit_SOURCES
        NetworkProcess/cache/NetworkCacheDataHaiku.cpp
        NetworkProcess/cache/NetworkCacheIOChannelHaiku.cpp
        NetworkProcess/haiku/NetworkDataTaskHaiku.cpp
        NetworkProcess/haiku/NetworkProcessHaiku.cpp
        NetworkProcess/haiku/NetworkSessionHaiku.cpp

        WebProcess/Cookies/haiku/WebCookieManagerHaiku.cpp
        WebProcess/WebCoreSupport/haiku/WebFrameNetworkingContext.cpp
    )
endif()

# TODO: It seems not all of these headers should be public. Currently, if a
# program such as MiniBrowser links against WebKit, all of these directories
# will be added to the include path of that program.
# See also https://github.com/webkit/webkit/commit/8da564110578
list(APPEND WebKit_INCLUDE_DIRECTORIES
    "${DERIVED_SOURCES_HAIKU_API_DIR}"
    "${WEBKIT_DIR}/NetworkProcess/curl"
    "${WEBKIT_DIR}/NetworkProcess/haiku"
    "${WEBKIT_DIR}/Platform"
    "${WEBKIT_DIR}/Platform/classifier"
    "${WEBKIT_DIR}/Platform/generic"
    "${WEBKIT_DIR}/Platform/IPC"
    "${WEBKIT_DIR}/Platform/IPC/haiku"
    "${WEBKIT_DIR}/Platform/IPC/unix"
    "${WEBKIT_DIR}/Shared"
    "${WEBKIT_DIR}/Shared/API"
    "${WEBKIT_DIR}/Shared/API/c"
    "${WEBKIT_DIR}/Shared/CoordinatedGraphics"
    "${WEBKIT_DIR}/Shared/CoordinatedGraphics/threadedcompositor"
    "${WEBKIT_DIR}/Shared/unix"
    "${WEBKIT_DIR}/Shared/haiku"
    "${WEBKIT_DIR}/UIProcess/API/C"
    "${WEBKIT_DIR}/UIProcess/API/C/CoordinatedGraphics"
    "${WEBKIT_DIR}/UIProcess/API/C/curl"
    "${WEBKIT_DIR}/UIProcess/API/C/haiku"
    "${WEBKIT_DIR}/UIProcess/API/haiku"
    "${WEBKIT_DIR}/UIProcess/haiku"
    "${WEBKIT_DIR}/UIProcess/Inspector"
    "${WEBKIT_DIR}/UIProcess/CoordinatedGraphics"
    "${WEBKIT_DIR}/WebProcess/InjectedBundle"
    "${WEBKIT_DIR}/WebProcess/InjectedBundle/API/c"
    "${WEBKIT_DIR}/WebProcess/unix"
    "${WEBKIT_DIR}/WebProcess/WebCoreSupport/curl"
    "${WEBKIT_DIR}/WebProcess/WebCoreSupport/haiku"
    "${WEBKIT_DIR}/WebProcess/WebPage/CoordinatedGraphics"
    ${LIBXML2_INCLUDE_DIR}
    ${LIBXSLT_INCLUDE_DIRS}
    ${SQLITE_INCLUDE_DIRS}
    "${DERIVED_SOURCES_WEBCORE_DIR}"
    "${DERIVED_SOURCES_WEBKIT_DIR}"
    "${WebKit_FRAMEWORK_HEADERS_DIR}"
)

list(APPEND WebKit_LIBRARIES
    ${CMAKE_DL_LIBS}
    ${FONTCONFIG_LIBRARIES}
    ${FREETYPE2_LIBRARIES}
    ${JPEG_LIBRARIES}
    ${LIBXML2_LIBRARIES}
    ${OPENGL_LIBRARIES}
    ${PNG_LIBRARIES}
    ${SQLITE_LIBRARIES}
    tracker # BFilePanel (file chooser); came in through libWebKitLegacy before
)

set(WebKitCommonIncludeDirectories ${WebKit_PRIVATE_INCLUDE_DIRECTORIES})
set(WebKitCommonSystemIncludeDirectories ${WebKit_SYSTEM_INCLUDE_DIRECTORIES})

list(APPEND WebProcess_SOURCES
    WebProcess/EntryPoint/unix/WebProcessMain.cpp
)

# Applied by CMakeLists.txt after linking: signature and B_BACKGROUND_APP,
# so WebProcess does not show up in the Deskbar.
set(WebProcess_RESOURCES ${WEBKIT_DIR}/WebProcess/haiku/WebProcess.rdef)

list(APPEND NetworkProcess_SOURCES
    NetworkProcess/EntryPoint/unix/NetworkProcessMain.cpp
)

list(APPEND WebProcess_LIBRARIES
    ${LIBXML2_LIBRARIES}
    ${LIBXSLT_LIBRARIES}
    ${OPENGL_LIBRARIES}
    ${SQLITE_LIBRARIES}
)

add_definitions(-DWEBKIT2_COMPILATION)

add_custom_target(forwarding-headerHaiku
    COMMAND ${PERL_EXECUTABLE} ${WEBKIT_DIR}/Scripts/generate-forwarding-headers.pl ${WEBKIT_DIR} ${DERIVED_SOURCES_WEBKIT_DIR}/include haiku
    COMMAND ${PERL_EXECUTABLE} ${WEBKIT_DIR}/Scripts/generate-forwarding-headers.pl ${WEBKIT_DIR} ${DERIVED_SOURCES_WEBKIT_DIR}/include CoordinatedGraphics
)

set(WEBKIT_EXTRA_DEPENDENCIES
    forwarding-headerHaiku
)

add_definitions(
    -DLIBEXECDIR=\"${EXEC_INSTALL_DIR}\"
    -DWEBPROCESSNAME=\"WebProcess\"
    -DPLUGINPROCESSNAME=\"PluginProcess\"
    -DNETWORKPROCESSNAME=\"NetworkProcess\"
)

set(WebKit_FORWARDING_HEADERS_DIRECTORIES
   Shared/API/c
   Shared/API/c/haiku

   UIProcess/API/C
   UIProcess/API/cpp

   Platform/IPC/unix
   WebProcess/InjectedBundle/API/c
)

list(APPEND WebKit_SERIALIZATION_IN_FILES
    Shared/haiku/WebCoreFontHaiku.serialization.in
)

list(APPEND WebKit_PUBLIC_FRAMEWORK_HEADERS
    UIProcess/API/C/haiku/WKView.h
)
