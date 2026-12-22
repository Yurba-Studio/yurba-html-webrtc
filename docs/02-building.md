# Building

YurbaHTML-WebRTC is two parts:

| Target | Header | What it has |
| --- | --- | --- |
| `yurba-html-webrtc` | `yurba/html/rtc/rtc.h` | The static loader library: `yurba::html::rtc::engine()`, built with CMake |
| `yurba-html-webrtc.dll` | | libwebrtc and the engine glue in `src/`, built with libwebrtc's own toolchain ([Building libwebrtc](06-building-libwebrtc.md)) |

The DLL changes rarely (a libwebrtc update, a change in `src/`), so it is built once and kept in `deps`; the loader is
built with every program build.

## Requirements

| Name | Version | Where |
| --- | --- | --- |
| Visual Studio | 2026 18.11 LTSC or 18.12+ with "Desktop development with C++" (MSVC v145; CMake and Ninja come with it) | https://visualstudio.microsoft.com/ |
| CMake | 3.28+ | with Visual Studio |
| YurbaHTML | the workspace's, or `YURBA_GIT_TAG` (`main` by default) when downloaded | the folder next to this one, or downloaded with `-DYURBA_GIT_BASE` |
| `yurba-html-webrtc.dll` | the build matching the loader (`k_abi` in `src/loader.cpp`) | `deps\webrtc\x64` |

## Building from source

From a "Developer PowerShell for VS 2026" (x64) in this folder:

```
cmake --preset x64-release
cmake --build --preset x64-release
```

The presets are those of every Yurba project ([Presets](https://github.com/Yurba-Studio/yurba-html/blob/main/docs/06-build-system.md#presets)). The output
is `build\<preset>\yurba-html-webrtc.lib` and `build\<preset>\YurbaHTML-WebRTCConfig.cmake`.

The configure step looks for the DLL in `YURBA_WEBRTC_DIR` (default `deps\webrtc` next to the projects), as
`<dir>\<cpu>\yurba-html-webrtc.dll`. When it is missing on x64, it downloads the released one (the `webrtc-x64` package of
[Getting deps](https://github.com/Yurba-Studio/yurba-html/blob/main/docs/06-build-system.md#getting-deps)), given `-DYURBA_GIT_BASE`;
`YurbaHTML/tools/deps/fetch-deps.ps1 -Only webrtc-x64` does the same by hand. Without the DLL the library still
builds, and pages get an `RTCPeerConnection` that fails to construct.

## Using it from another CMake project

```cmake
yurba_require(YurbaHTML-WebRTC)
target_link_libraries(my_app PRIVATE yurba-html-webrtc)
```

Outside the workspace, load `build\<preset>\YurbaHTML-WebRTCConfig.cmake` with
[`find_package`](https://cmake.org/cmake/help/latest/command/find_package.html):

```cmake
find_package(YurbaHTML-WebRTC CONFIG REQUIRED PATHS path/to/YurbaHTML-WebRTC/build/x64-release NO_DEFAULT_PATH)
```

The target brings `yurba-html` with it. Its property `YURBA_RUNTIME_DLL` is the path of `yurba-html-webrtc.dll` (exported with
the target); the program's build copies that file next to its exe. The loader opens `yurba-html-webrtc.dll` from the folder of
the module it is linked into.

Next: [API](03-api.md).
