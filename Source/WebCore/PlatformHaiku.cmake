include(platform/Haiku.cmake)
include(platform/ImageDecoders.cmake)
include(platform/OpenSSL.cmake)

find_package(SQLite3 REQUIRED)
if (NOT TARGET SQLite3::SQLite3) # CMake < 4.3
    add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
endif ()

if (USE_TEXTURE_MAPPER)
include(platform/TextureMapper.cmake)
endif ()

if (USE_COORDINATED_GRAPHICS)
    include(platform/CoordinatedGraphics.cmake)
endif ()

# Enable all GNU and BSD extensions
add_definitions(-D_DEFAULT_SOURCE)

if (USE_CURL)
  include(platform/Curl.cmake)
  list(APPEND WebCore_SOURCES
    platform/network/haiku/CurlSSLHandleHaiku.cpp
  )
else ()
  list(APPEND WebCore_INCLUDE_DIRECTORIES
    "${WEBCORE_DIR}/platform/network/haiku"
  )

  list(APPEND WebCore_SOURCES
    platform/network/haiku/BUrlProtocolHandler.cpp
    platform/network/haiku/CertificateInfo.cpp
    platform/network/haiku/CookieJarHaiku.cpp
    platform/network/haiku/DNSHaiku.cpp
    platform/network/haiku/HaikuFormDataStream.cpp
    platform/network/haiku/ResourceHandleHaiku.cpp
    platform/network/haiku/ResourceRequestHaiku.cpp

    platform/network/haiku/CredentialStorageHaiku.cpp
    platform/network/haiku/NetworkStorageSessionHaiku.cpp
  )

  list(APPEND WebCore_LIBRARIES netservices shared)
  list(APPEND WebCore_PRIVATE_FRAMEWORK_HEADERS
    platform/network/haiku/AuthenticationChallenge.h
    platform/network/haiku/CertificateInfo.h
    platform/network/haiku/HaikuFormDataStream.h
    platform/network/haiku/ResourceError.h
    platform/network/haiku/ResourceRequest.h
    platform/network/haiku/ResourceResponse.h
  )

endif ()

list(APPEND WebCore_PRIVATE_INCLUDE_DIRECTORIES
    ${WEBCORE_DIR}/platform/video-codecs
    ${HAIKU_NETSERVICES_PRIVATE_INCLUDE_DIR}
)

list(APPEND WebCore_INCLUDE_DIRECTORIES
  "${THIRDPARTY_DIR}/ANGLE/"
  "${THIRDPARTY_DIR}/ANGLE/include/KHR"
  "${THIRDPARTY_DIR}/ANGLE/include/GLSLANG"
  "${WEBCORE_DIR}/page/scrolling/coordinated"
  "${WEBCORE_DIR}/platform/glib"
  "${WEBCORE_DIR}/platform/haiku"
  "${WEBCORE_DIR}/platform/graphics/egl"
  "${WEBCORE_DIR}/platform/graphics/opengl"
  "${WEBCORE_DIR}/platform/graphics/opentype"
  "${WEBCORE_DIR}/platform/graphics/coordinated"
  "${WEBCORE_DIR}/platform/graphics/texmap/coordinated"
  "${WEBCORE_DIR}/platform/mediacapabilities"
  "${WEBCORE_DIR}/platform/graphics/opengl"
  "${FORWARDING_HEADERS_DIR}/JavaScriptCore"
  "${CMAKE_SOURCE_DIR}/Source"
)

list(APPEND WebCore_SOURCES
  accessibility/playstation/AXObjectCachePlayStation.cpp
  accessibility/playstation/AccessibilityObjectPlayStation.cpp

  editing/glib/EditorGLib.cpp

  page/haiku/DragControllerHaiku.cpp
  page/haiku/QuirkTableHaiku.cpp
  page/haiku/ResourceUsageOverlayHaiku.cpp
  page/haiku/ResourceUsageThreadHaiku.cpp

  page/PointerLockController.cpp

  platform/Cursor.cpp

  platform/audio/FFTFrameStub.cpp

  platform/haiku/CursorHaiku.cpp
  platform/haiku/DragImageHaiku.cpp
  platform/haiku/DragDataHaiku.cpp
  platform/haiku/ErrorsHaiku.cpp
  platform/haiku/FileSystemHaiku.cpp
  platform/haiku/KeyedDecoderHaiku.cpp
  platform/haiku/KeyedEncoderHaiku.cpp
  platform/haiku/KURLHaiku.cpp
  platform/haiku/MIMETypeRegistryHaiku.cpp
  platform/haiku/MainThreadSharedTimerHaiku.cpp
  platform/haiku/PasteboardHaiku.cpp
  platform/haiku/PlatformKeyboardEventHaiku.cpp
  platform/haiku/PlatformMouseEventHaiku.cpp
  platform/haiku/PlatformScreenHaiku.cpp
  platform/haiku/PopupMenuHaiku.cpp
  platform/haiku/ScrollbarThemeHaiku.cpp
  platform/haiku/SearchPopupMenuHaiku.cpp
  platform/haiku/SharedTimerHaiku.cpp
  platform/haiku/SoundHaiku.cpp
  platform/haiku/TemporaryLinkStubs.cpp
  platform/haiku/ThemeHaiku.cpp
  platform/haiku/UserAgentHaiku.cpp
  platform/haiku/WidgetHaiku.cpp

  platform/image-decoders/haiku/ImageDecoderHaiku.cpp

  platform/graphics/PlatformDisplay.cpp
  platform/graphics/WOFFFileFormat.cpp

  platform/graphics/egl/BitmapTexture.cpp
  platform/graphics/egl/BitmapTexturePool.cpp

  platform/graphics/haiku/AffineTransformHaiku.cpp
  platform/graphics/haiku/BitmapImageHaiku.cpp
  platform/graphics/haiku/ColorHaiku.cpp
  platform/graphics/haiku/ComplexTextControllerHaiku.cpp
  platform/graphics/haiku/FontCacheHaiku.cpp
  platform/graphics/haiku/FontCustomPlatformData.cpp
  platform/graphics/haiku/FontDescriptionHaiku.cpp
  platform/graphics/haiku/FontPlatformDataHaiku.cpp
  platform/graphics/haiku/FloatPointHaiku.cpp
  platform/graphics/haiku/FloatRectHaiku.cpp
  platform/graphics/haiku/FloatSizeHaiku.cpp
  platform/graphics/haiku/FontHaiku.cpp
  platform/graphics/haiku/FontPlatformDataHaiku.cpp
  platform/graphics/haiku/GlyphPageTreeNodeHaiku.cpp
  platform/graphics/haiku/GradientHaiku.cpp
  platform/graphics/haiku/GraphicsContextHaiku.cpp
  platform/graphics/haiku/ImageBufferHaiku.cpp
  platform/graphics/haiku/ImageHaiku.cpp
  platform/graphics/haiku/IntPointHaiku.cpp
  platform/graphics/haiku/IntRectHaiku.cpp
  platform/graphics/haiku/IntSizeHaiku.cpp
  platform/graphics/haiku/MediaPlayerPrivateHaiku.cpp
  platform/graphics/haiku/PlatformMediaEngineConfigurationFactoryHaiku.cpp
  platform/graphics/haiku/NativeImageHaiku.cpp
  platform/graphics/haiku/PathHaiku.cpp
  platform/graphics/haiku/PlatformDisplayHaiku.cpp
  platform/graphics/haiku/ShareableBitmapHaiku.cpp
  platform/graphics/haiku/SimpleFontDataHaiku.cpp
  platform/graphics/haiku/SoundPlayerHaiku.cpp
  platform/graphics/haiku/SoundPlayerTeardownHaiku.cpp
  platform/graphics/haiku/SystemFontDatabaseHaiku.cpp
  platform/graphics/haiku/TileHaiku.cpp
  platform/graphics/haiku/TiledBackingStoreHaiku.cpp
  platform/graphics/haiku/GraphicsLayerHaiku.cpp

  platform/network/haiku/NetworkStateNotifierHaiku.cpp

  platform/mock/GeolocationClientMock.cpp

  platform/text/Hyphenation.cpp
  platform/text/LocaleICU.cpp

  platform/text/haiku/StringHaiku.cpp

  platform/unix/LoggingUnix.cpp
  platform/unix/SharedMemoryUnix.cpp

  rendering/haiku/RenderThemeHaiku.cpp

  inspector/LegacyWebSocketInspectorInstrumentation.cpp
)

if (USE_COORDINATED_GRAPHICS OR USE_TEXTURE_MAPPER)
    # I wouldn't be surprised if not all of these are necessary if only a
    # subset of the options above are enabled, but, it would be hard to figure
    # out which ones should be included under each combination.
    list(APPEND WebCore_SOURCES
        platform/graphics/PlatformDisplay.cpp
        platform/graphics/egl/GLContext.cpp
        platform/graphics/egl/GLContextWrapper.cpp
        platform/graphics/egl/GLDisplay.cpp
    )
endif ()

if (ENABLE_GRAPHICS_CONTEXT_3D)
    list(APPEND WebCore_SOURCES
        platform/graphics/GLContext.cpp
        platform/graphics/OpenGLShims.cpp
        platform/graphics/PlatformDisplay.cpp

        platform/graphics/haiku/GraphicsContext3DHaiku.cpp

        platform/graphics/opengl/Extensions3DOpenGL.cpp
        platform/graphics/opengl/Extensions3DOpenGLCommon.cpp
        platform/graphics/opengl/GraphicsContext3DOpenGLCommon.cpp
        platform/graphics/opengl/GraphicsContext3DOpenGL.cpp
        platform/graphics/opengl/TemporaryOpenGLSetting.cpp
    )
endif ()

if (ENABLE_WEB_AUDIO)
    list(APPEND WebCore_SOURCES
        platform/audio/haiku/AudioBusHaiku.cpp
        platform/audio/haiku/AudioDestinationHaiku.cpp
        platform/audio/haiku/AudioFileReaderHaiku.cpp
    )
endif ()

list(APPEND WebCore_USER_AGENT_STYLE_SHEETS
    ${WebCore_DERIVED_SOURCES_DIR}/ModernMediaControls.css
)

set(WebCore_USER_AGENT_SCRIPTS
    ${WebCore_DERIVED_SOURCES_DIR}/ModernMediaControls.js
)

set(WebCore_USER_AGENT_SCRIPTS_DEPENDENCIES ${WEBCORE_DIR}/rendering/haiku/RenderThemeHaiku.cpp)

list(APPEND WebCore_LIBRARIES
  be
  #bnetapi
  bsd
  execinfo
  #${LIBGCRYPT_LIBRARIES}
  ${JPEG_LIBRARY}
  network
  ${PNG_LIBRARY}
  psl
  shared
  #${LIBTASN1_LIBRARIES}
  textencoding
  translation
  ${WEBP_LIBRARIES}
  ${LIBXSLT_LIBRARIES}
)

list(APPEND WebCore_SYSTEM_INCLUDE_DIRECTORIES
  ${GNUTLS_INCLUDE_DIRS}
  ${ICU_INCLUDE_DIRS}
  ${LIBXML2_INCLUDE_DIR}
  ${LIBXSLT_INCLUDE_DIR}
  ${SQLITE_INCLUDE_DIR}
  ${WEBP_INCLUDE_DIRS}
  ${ZLIB_INCLUDE_DIRS}
  #/system/develop/headers/private/netservices
)

if (ENABLE_WEB_AUDIO)
    #    list(APPEND WebCore_INCLUDE_DIRECTORIES
    #    "${WEBCORE_DIR}/platform/graphics/gstreamer"
    #)

    list(APPEND WebCore_LIBRARIES
        media avcodec
    )
endif ()

if (ENABLE_VIDEO)
    list(APPEND WebCore_LIBRARIES
        media
    )
endif ()

# Media Source Extensions: FFmpeg (ffmpeg6_devel) demuxes the appended fMP4/WebM and decodes audio and video;
# see MediaSourceDemuxerHaiku.h, VideoDecoderHaiku.h and AudioRendererHaiku.h.
if (ENABLE_MEDIA_SOURCE)
    list(APPEND WebCore_SOURCES
        platform/graphics/haiku/AudioDecoderHaiku.cpp
        platform/graphics/haiku/AudioOutputSoundPlayerHaiku.cpp
        platform/graphics/haiku/AudioRendererHaiku.cpp
        platform/graphics/haiku/AudioTempoHaiku.cpp
        platform/graphics/haiku/ClearKeyDecryptorHaiku.cpp
        platform/graphics/haiku/EncryptionReaderHaiku.cpp
        platform/graphics/haiku/MediaPlayerPrivateHaikuMSE.cpp
        platform/graphics/haiku/MediaSourceDemuxerHaiku.cpp
        platform/graphics/haiku/MediaSourcePrivateHaiku.cpp
        platform/graphics/haiku/SourceBufferPrivateHaiku.cpp
        platform/graphics/haiku/VideoConverterHaiku.cpp
        platform/graphics/haiku/VideoDecoderHaiku.cpp
        platform/graphics/haiku/VideoPresenterBitmapHaiku.cpp
    )
    list(APPEND WebCore_LIBRARIES
        avfilter avformat avcodec avutil swresample swscale
    )
endif ()

if (ENABLE_ENCRYPTED_MEDIA)
    list(APPEND WebCore_SOURCES
        platform/graphics/haiku/CDMFactoryHaiku.cpp
        platform/graphics/haiku/CDMProxyHaiku.cpp
    )
endif ()

if (ENABLE_WEB_AUDIO)
    #list(APPEND WebCore_INCLUDE_DIRECTORIES
    #    "${WEBCORE_DIR}/platform/audio/gstreamer"
    #)
    set(WEB_AUDIO_DIR ${CMAKE_INSTALL_PREFIX}/${DATA_INSTALL_DIR}/webaudio/resources)
    file(GLOB WEB_AUDIO_DATA "${WEBCORE_DIR}/platform/audio/resources/*.wav")
    install(FILES ${WEB_AUDIO_DATA} DESTINATION ${WEB_AUDIO_DIR})
    add_definitions(-DUNINSTALLED_AUDIO_RESOURCES_DIR="${WEBCORE_DIR}/platform/audio/resources")
endif ()

# Directory listing template for FTP/file/gopher directory listings.
# QuirkTableHaiku.cpp reads <root>/data/WebKit/quirks/QuirkTable.json, <root> being
# the parent of the lib directory: the build tree, and the install prefix.
configure_file(page/QuirkTable.json ${CMAKE_BINARY_DIR}/${DATA_INSTALL_DIR}/quirks/QuirkTable.json COPYONLY)
install(FILES page/QuirkTable.json DESTINATION ${CMAKE_INSTALL_PREFIX}/${DATA_INSTALL_DIR}/quirks)

install(FILES "${WEBCORE_DIR}/platform/haiku/resources/Directory Listing Template.html"
    DESTINATION ${CMAKE_INSTALL_PREFIX}/${DATA_INSTALL_DIR})

if (ENABLE_SPELLCHECK)
    list(APPEND WebCore_INCLUDE_DIRECTORIES
        ${ENCHANT_INCLUDE_DIRS}
    )
    list(APPEND WebCore_LIBRARIES
        ${ENCHANT_LIBRARIES}
    )
endif ()

if (ENABLE_ACCESSIBILITY)
    list(APPEND WebCore_INCLUDE_DIRECTORIES
        "${WEBCORE_DIR}/accessibility/atk"
        ${ATK_INCLUDE_DIRS}
    )
    list(APPEND WebCore_LIBRARIES
        ${ATK_LIBRARIES}
    )
endif ()

list(APPEND WebCore_PRIVATE_FRAMEWORK_HEADERS
    platform/haiku/PopupMenuHaiku.h
    platform/haiku/SearchPopupMenuHaiku.h

    html/InputTypeNames.h
    platform/DateTimeChooser.h
    platform/DateTimeChooserClient.h
    platform/DateTimeChooserParameters.h

    platform/graphics/haiku/EncryptedMediaSwitchHaiku.h
    platform/graphics/haiku/GraphicsContextHaiku.h
    platform/graphics/haiku/ImageBufferDataHaiku.h
    platform/graphics/haiku/MediaSourceSwitchHaiku.h
    platform/graphics/haiku/PlatformDisplayHaiku.h
    platform/graphics/haiku/RoundedClipHaiku.h
    platform/graphics/Image.h

    inspector/LegacyWebSocketInspectorInstrumentation.h
)

set(CSS_VALUE_PLATFORM_DEFINES "HAVE_OS_DARK_MODE_SUPPORT=1")
