# WebRTC for the Yurba engine. yurba-html-webrtc.dll (the engine glue in src/ linked with libwebrtc) is built by libwebrtc's own
# toolchain (tools/webrtc/build.cmd) and copied to deps/webrtc by tools/webrtc/export.ps1; this build makes the small
# static library that loads it (yurba-html-webrtc) and tells the programs using it where the DLL is.
cmake_minimum_required(VERSION 3.28)
project(YurbaHTML-WebRTC LANGUAGES C CXX)
if(NOT COMMAND yurba_require)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../YurbaHTML/cmake/YurbaCommon.cmake)
        include(${CMAKE_CURRENT_SOURCE_DIR}/../YurbaHTML/cmake/YurbaCommon.cmake)
    else()
        set(YURBA_GIT_BASE https://github.com/Yurba-Studio CACHE STRING "Where the Yurba projects not in YURBA_WORKSPACE are downloaded from")
        set(YURBA_GIT_TAG main CACHE STRING "The branch or tag of a downloaded Yurba project whose yurba_require names no TAG")
        include(FetchContent)
        FetchContent_Declare(YurbaHTML GIT_REPOSITORY ${YURBA_GIT_BASE}/yurba-html.git GIT_TAG ${YURBA_GIT_TAG}
            GIT_SHALLOW TRUE SOURCE_SUBDIR _none)
        FetchContent_MakeAvailable(YurbaHTML)
        include(${yurbahtml_SOURCE_DIR}/cmake/YurbaCommon.cmake)
    endif()
endif()
yurba_require(YurbaHTML)

set(YURBA_WEBRTC_DIR ${YURBA_WORKSPACE}/deps/webrtc CACHE PATH "yurba-html-webrtc.dll per CPU: <dir>/x64/yurba-html-webrtc.dll (tools/webrtc/export.ps1)")
if(NOT EXISTS ${YURBA_WEBRTC_DIR}/${YURBA_CPU}/yurba-html-webrtc.dll AND YURBA_CPU STREQUAL x64
   AND "${YURBA_WEBRTC_DIR}" STREQUAL "${YURBA_WORKSPACE}/deps/webrtc")
    yurba_fetch_deps(webrtc-x64)
endif()
if(NOT EXISTS ${YURBA_WEBRTC_DIR}/${YURBA_CPU}/yurba-html-webrtc.dll)
    message(STATUS "YurbaHTML-WebRTC: no ${YURBA_WEBRTC_DIR}/${YURBA_CPU}/yurba-html-webrtc.dll yet: until it is there, pages get an "
        "RTCPeerConnection that fails to construct (docs/02-building.md)")
endif()

add_library(yurba-html-webrtc STATIC src/loader.cpp)
target_include_directories(yurba-html-webrtc PUBLIC include)
target_compile_definitions(yurba-html-webrtc PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(yurba-html-webrtc PUBLIC yurba-html)
# where the DLL that goes next to the program is; the program's build copies it when it is there (YurbaBrowser:
# yurba_webrtc_runtime)
set_target_properties(yurba-html-webrtc PROPERTIES YURBA_RUNTIME_DLL "${YURBA_WEBRTC_DIR}/${YURBA_CPU}/yurba-html-webrtc.dll"
    EXPORT_PROPERTIES YURBA_RUNTIME_DLL)
yurba_standard(yurba-html-webrtc 23)

yurba_export(yurba-html-webrtc)
