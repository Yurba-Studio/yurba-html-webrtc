# Building libwebrtc

`yurba-html-webrtc.dll` is libwebrtc `branch-heads/8078` (the branch Chrome 156 ships) with the glue in `src/`, built by
libwebrtc's own toolchain ([gn](https://gn.googlesource.com/gn/), [depot_tools](https://commondatastorage.googleapis.com/chrome-infra-docs/flat/depot_tools/docs/html/depot_tools_tutorial.html)).
It is needed only after a libwebrtc update or a change in `src/`; otherwise the released DLL in `deps` is enough
([Building](02-building.md)).

## Requirements

| Name | Version | Where |
| --- | --- | --- |
| Visual Studio | 2026 with MSVC v145 and the Windows SDK 10.0.26100 or newer | https://visualstudio.microsoft.com/ |
| Git | any recent version, with Git Bash (`trim.sh`) | `%ProgramFiles%\Git` |
| Disk | ≈20 GB for the checkout and the build, under 25 GB with the build folder kept | the work folder |
| YurbaHTML | the workspace's | the folder next to this one: the glue includes `yurba/html/rtc.h` and the capture and codec headers |

depot_tools, Python, clang, gn and ninja are fetched into the work folder, `webrtcbuild` next to the projects (or
`YURBA_RTCBUILD`); its temporary files and caches stay there too, and nothing is installed or written to the user
profile.

## Building

From a command prompt in `tools\webrtc`:

```
fetch.cmd
build.cmd x64.release 6
powershell -File export.ps1
```

| Script | What it does |
| --- | --- |
| `fetch.cmd` | Once (≈8 GB): depot_tools, then libwebrtc with its dependencies for Windows only (`gclient.txt`: no Android, iOS or Fuchsia), through `sync.cmd`, then the patches |
| `sync.cmd` | Updates the checkout to the branch's newest commit and runs `trim.sh`; a sync undoes the patches, which the next `build.cmd` applies again |
| `trim.sh` | Cuts every repository of the checkout to its checked-out commit and removes the Rust toolchain's debug symbols, downloaded archives, download caches, the test data (`resources/`), `examples/` and the Android and iOS trees |
| `build.cmd <variant> [jobs]` | Applies the patches (`apply-patches.ps1`), writes `out\<variant>\args.gn` from `args\<variant>.gn` plus `yurba_workspace`, runs gn and builds the `yurba-html-webrtc` target; prints `BUILD_DONE`. `YURBA_NINJA_FLAGS` passes more ninja flags (`-k 0` shows every failing file) |
| `export.ps1 [-Out <variant>] [-KeepBuild]` | Copies `yurba-html-webrtc.dll` and its `.pdb` to `deps\webrtc\x64` and the licences of everything in it to `deps\webrtc\licenses`, then deletes the build folder unless `-KeepBuild` |
| `env.cmd` | Called by the others: the work folder, `PATH`, the caches, Visual Studio for gn |

The first build compiles ≈3,300 files: about an hour and a half with 3 jobs. Lower the job count on a machine with
little free memory. The DLL is 16.3 MB (x64), its `.pdb` 63 MB. Keep the build folder (`-KeepBuild`) while you change
the glue: a changed glue file then rebuilds in seconds, and without the folder the next `build.cmd` compiles everything
again. After a new build, `YurbaHTML/tools/deps/pack-deps.ps1` packs the DLL for the next deps release
([Getting deps](https://github.com/Yurba-Studio/yurba-html/blob/main/docs/06-build-system.md#getting-deps)).

## The yurba-html-webrtc target

The glue is compiled inside libwebrtc's build as the gn target `//yurba-html-webrtc:yurba-html-webrtc` (`tools/webrtc/yurba-html-webrtc/BUILD.gn`,
which `apply-patches.ps1` copies into the checkout and adds to the default group). It uses libwebrtc's clang, defines
and settings and links libwebrtc's targets directly, with no static library to export and no header mismatch between
two compilers. Its source paths point back into this project through the gn argument `yurba_workspace`, which
`build.cmd` sets.

The arguments that matter for the interface (`tools/webrtc/args/x64.release.gn`):

- the MSVC standard library (`use_custom_libcxx = false`) and RTTI, because `std::string`, `std::vector`,
  `std::shared_ptr` and the engine's interfaces cross between the DLL and the program;
- the DLL CRT ([`/MD`](https://learn.microsoft.com/en-us/cpp/build/reference/md-mt-ld-use-run-time-library)), as the
  programs, so both sides share one CRT;
- no exceptions (libwebrtc's default): out of memory ends the process;
- no tests, examples, tools or protobuf (`rtc_include_tests`, `rtc_build_examples`, `rtc_build_tools`,
  `rtc_enable_protobuf`); no internal audio device and no H.264 software codecs (`rtc_include_internal_audio_device`,
  `rtc_use_h264`);
- VP9 (`rtc_libvpx_build_vp9`), AV1 encoding with libaom (`enable_libaom`) and decoding with dav1d
  (`rtc_include_dav1d_in_internal_decoder_factory`).

## Patches

`apply-patches.ps1` changes build files, and a few lines of libwebrtc that the MSVC standard library does not compile.
It runs again safely on a patched checkout.

| File | Change |
| --- | --- |
| `build/toolchain/win/setup_toolchain.py`, `build/vs_toolchain.py` | The Windows SDK version: the newest one installed, instead of the one Chromium pins |
| `build/config/win/BUILD.gn` | `NTDDI_VERSION` to what that SDK knows; the DLL CRT (`dynamic_crt`) instead of the static one |
| `BUILD.gn` (root) | The default group also builds `//yurba-html-webrtc` |
| `yurba-html-webrtc/BUILD.gn` | Copied from `tools/webrtc/yurba-html-webrtc` |
| `call/rtp_config.cc` and the others in the `$fixes` list | `optional<T>::emplace()` without arguments, for a nested `T` with member initializers, becomes `emplace(T())`: MSVC's `is_default_constructible` answers no for such a `T` |
