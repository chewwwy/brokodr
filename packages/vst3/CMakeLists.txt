cmake_minimum_required(VERSION 3.25)
project(BroKodrVST3 VERSION 0.5.0 LANGUAGES C CXX)

set(VST3_SDK_ROOT "" CACHE PATH "Steinberg VST3 SDK checkout with submodules")
if(NOT EXISTS "${VST3_SDK_ROOT}/public.sdk/source/vst/vstaudioeffect.h")
    message(FATAL_ERROR "Set VST3_SDK_ROOT to a recursive Steinberg VST3 SDK checkout; see README.md")
endif()
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)
add_subdirectory("${VST3_SDK_ROOT}" "${CMAKE_BINARY_DIR}/vst3-sdk")
list(APPEND CMAKE_MODULE_PATH "${VST3_SDK_ROOT}/cmake/modules")
include(SMTG_AddVST3Library)
set(SDK_ROOT "${VST3_SDK_ROOT}")
set(public_sdk_SOURCE_DIR "${SDK_ROOT}/public.sdk")

set(NATIVE "${CMAKE_CURRENT_SOURCE_DIR}/../native")
set(DSP "${NATIVE}/src/dsp")
add_library(brokodr_vst3_dsp STATIC
    "${DSP}/utils.c" "${DSP}/biquad.c" "${DSP}/chain.c" "${DSP}/eq.c"
    "${DSP}/delay-line.c" "${DSP}/fft.c" "${DSP}/effect-registry.c"
    "${DSP}/character.c" "${DSP}/drive.c" "${DSP}/dynamics.c" "${DSP}/modulation.c"
    "${DSP}/spectral.c" "${DSP}/talkbox.c" "${DSP}/time-fx.c" "${DSP}/vocoder.c")
set_target_properties(brokodr_vst3_dsp PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_include_directories(brokodr_vst3_dsp PUBLIC "${NATIVE}/include")
if(MSVC)
    target_compile_options(brokodr_vst3_dsp PRIVATE /fp:precise)
else()
    target_link_libraries(brokodr_vst3_dsp PUBLIC m)
endif()

smtg_add_vst3plugin(BroKodrVST3 PACKAGE_NAME "Bro.Kodr" SOURCES_LIST plugin.cpp)
target_compile_features(BroKodrVST3 PRIVATE cxx_std_17)
target_compile_definitions(BroKodrVST3 PRIVATE BROKODR_VERSION="${PROJECT_VERSION}")
target_link_libraries(BroKodrVST3 PRIVATE sdk brokodr_vst3_dsp)
if(WIN32)
    target_sources(BroKodrVST3 PRIVATE rack-editor-win.cpp)
    target_link_libraries(BroKodrVST3 PRIVATE comctl32 comdlg32 gdi32 user32)
    set(BROKODR_WEBVIEW2_SDK "" CACHE PATH "Extracted Microsoft.Web.WebView2 SDK package (optional)")
    set(BROKODR_WEBVIEW_DIST "" CACHE PATH "Built Vite WebView rack assets (optional)")
    if(BROKODR_WEBVIEW2_SDK OR BROKODR_WEBVIEW_DIST)
        set(WEBVIEW_NATIVE "${BROKODR_WEBVIEW2_SDK}/build/native")
        if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT SMTG_CREATE_BUNDLE_FOR_WINDOWS OR
           NOT EXISTS "${WEBVIEW_NATIVE}/x64/WebView2Loader.dll" OR NOT EXISTS "${WEBVIEW_NATIVE}/include/WebView2.h" OR
           NOT EXISTS "${BROKODR_WEBVIEW_DIST}/vst3.html")
            message(FATAL_ERROR "WebView2 requires the x64 Windows bundle, the SDK, and the built Vite rack")
        endif()
        target_compile_definitions(BroKodrVST3 PRIVATE BROKODR_WEBVIEW2=1)
        target_sources(BroKodrVST3 PRIVATE webview-win.cpp)
        target_include_directories(BroKodrVST3 SYSTEM PRIVATE "${WEBVIEW_NATIVE}/include")
        if(MINGW)
            target_include_directories(BroKodrVST3 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/compat/mingw")
        endif()
        target_link_libraries(BroKodrVST3 PRIVATE ole32 shell32 uuid)
        # This also updates the bundle after an assets-only rebuild.
        set(WEBVIEW_RESOURCES "$<TARGET_FILE_DIR:BroKodrVST3>/../Resources/webview")
        add_custom_target(brokodr_webview_assets ALL
            COMMAND ${CMAKE_COMMAND} -E rm -rf "${WEBVIEW_RESOURCES}"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${BROKODR_WEBVIEW_DIST}" "${WEBVIEW_RESOURCES}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${WEBVIEW_NATIVE}/x64/WebView2Loader.dll" "$<TARGET_FILE_DIR:BroKodrVST3>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${BROKODR_WEBVIEW2_SDK}/LICENSE.txt" "${WEBVIEW_RESOURCES}/Microsoft-WebView2-LICENSE.txt"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${BROKODR_WEBVIEW2_SDK}/NOTICE.txt" "${WEBVIEW_RESOURCES}/Microsoft-WebView2-NOTICE.txt"
            DEPENDS BroKodrVST3 VERBATIM)
    endif()
endif()

include(CTest)
if(BUILD_TESTING AND (WIN32 OR (UNIX AND NOT APPLE)))
    set(SDK_SOURCE "${public_sdk_SOURCE_DIR}/source")
    if(WIN32)
        set(HOST_MODULE module_win32.cpp)
    else()
        set(HOST_MODULE module_linux.cpp)
    endif()
    add_executable(brokodr_vst3_smoke tests/smoke.cpp
        "${SDK_SOURCE}/common/memorystream.cpp"
        "${SDK_SOURCE}/vst/hosting/plugprovider.cpp"
        "${SDK_SOURCE}/vst/hosting/${HOST_MODULE}")
    target_compile_features(brokodr_vst3_smoke PRIVATE cxx_std_17)
    target_link_libraries(brokodr_vst3_smoke PRIVATE sdk_hosting brokodr_vst3_dsp ${CMAKE_DL_LIBS})
    if(WIN32)
        target_sources(brokodr_vst3_smoke PRIVATE tests/editor-win.cpp)
        target_link_libraries(brokodr_vst3_smoke PRIVATE user32)
    endif()
    add_dependencies(brokodr_vst3_smoke BroKodrVST3)
    if(TARGET brokodr_webview_assets)
        add_dependencies(brokodr_vst3_smoke brokodr_webview_assets)
    endif()
    get_target_property(BROKODR_BUNDLE BroKodrVST3 SMTG_PLUGIN_PACKAGE_PATH)
    add_test(NAME vst3-smoke COMMAND brokodr_vst3_smoke "${BROKODR_BUNDLE}")
    add_test(NAME vst3-validator COMMAND validator "${BROKODR_BUNDLE}")
endif()
