add_custom_target(forwarding-headersHaikuForWebKitTestRunner
    COMMAND ${PERL_EXECUTABLE} ${WEBKIT2_DIR}/Scripts/generate-forwarding-headers.pl ${WEBKIT_TESTRUNNER_DIR} ${DERIVED_SOURCES_WEBKIT2_DIR}/include haiku
)
set(ForwardingHeadersForWebKitTestRunner_NAME forwarding-headersHaikuForWebKitTestRunner)

list(APPEND WebKitTestRunner_SOURCES
    haiku/EventSenderProxyHaiku.cpp
    haiku/PlatformWebViewHaiku.cpp
    haiku/TestControllerHaiku.cpp
    haiku/TestInvocationHaiku.cpp
    haiku/UIScriptControllerHaiku.cpp
    haiku/main.cpp
)

list(APPEND WebKitTestRunner_INCLUDE_DIRECTORIES
    ${DERIVED_SOURCES_WEBCORE_DIR}
    ${DERIVED_SOURCES_WEBCORE_DIR}/include
    ${DERIVED_SOURCES_WEBKIT2_DIR}/include

    ${WEBKIT2_DIR}/UIProcess/API/cpp
    ${WEBKIT2_DIR}/UIProcess/API/haiku
    ${WEBKIT2_DIR}/UIProcess/API/C/haiku
)

list(APPEND TestRunnerInjectedBundle_SOURCES
	InjectedBundle/haiku/AccessibilityControllerHaiku.cpp
    InjectedBundle/haiku/AccessibilityUIElementHaiku.cpp
    InjectedBundle/haiku/ActivateFontsHaiku.cpp
    InjectedBundle/haiku/FontManagement.cpp
    InjectedBundle/haiku/InjectedBundleHaiku.cpp
    InjectedBundle/haiku/TestRunnerHaiku.cpp
)
