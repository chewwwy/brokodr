cmake_minimum_required(VERSION 3.25)
project(BroKodrVST3 VERSION 0.3.0 LANGUAGES C CXX)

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
target_link_libraries(BroKodrVST3 PRIVATE sdk brokodr_vst3_dsp)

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
    add_dependencies(brokodr_vst3_smoke BroKodrVST3)
    get_target_property(BROKODR_BUNDLE BroKodrVST3 SMTG_PLUGIN_PACKAGE_PATH)
    add_test(NAME vst3-smoke COMMAND brokodr_vst3_smoke "${BROKODR_BUNDLE}")
    add_test(NAME vst3-validator COMMAND validator "${BROKODR_BUNDLE}")
endif()
