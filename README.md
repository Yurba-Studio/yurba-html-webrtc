# YurbaHTML-WebRTC

WebRTC for YurbaHTML-JS pages: peer connections, data channels, and audio and video calls, on Chrome's WebRTC code
(libwebrtc M156) in a DLL loaded on first use

[Documentation](docs/index.md) ⋅ [Getting started](docs/01-start.md) ⋅ [Building](docs/02-building.md) ⋅ [API](docs/03-api.md)

```cpp
#include <yurba/html/js/engine.h>
#include <yurba/html/js/media.h>
#include <yurba/html/rtc/rtc.h>

auto video_codecs = yurba::html::js::media::video_codecs();   // H.264 through Media Foundation (YurbaHTML-JS)
yurba::html::js::set_video_codecs(video_codecs);
yurba::html::js::set_rtc_engine([video_codecs] { return yurba::html::rtc::engine(video_codecs); });
```

## What it has

- **Chrome's WebRTC API**: `RTCPeerConnection` with offers and answers (Unified Plan), transceivers,
  `addTrack`/`replaceTrack`, `getStats()`, `RTCDataChannel`, `RTCRtpSender`/`RTCRtpReceiver` with capabilities and
  parameters, DTMF, certificates, the events in Chrome's order, Chrome's error messages and prototype layout.
- **Calls**: the camera, microphone or a shared screen from `getUserMedia` and `getDisplayMedia` go to the remote
  peer; remote tracks play in `<video>` and `<audio>`, draw to a canvas and record like any `MediaStream`.
- **Chrome's media engine**: AEC3 echo cancellation, noise suppression, AGC2, NetEq, GoogCC bandwidth estimation,
  simulcast and SVC; VP8, VP9, AV1, Opus, G.711, G.722 from libwebrtc, H.264 through the program's Media Foundation
  codecs.
- **Encoded transforms**: `RTCRtpScriptTransform` in a worker and `createEncodedStreams()`, with Chrome's frame
  metadata.
- **mDNS host candidates**: pages without camera or microphone permission see `<uuid>.local` names instead of the
  machine's addresses, as in Chrome.
- **Loaded on demand**: `yurba-html-webrtc.dll` (16.3 MB, x64) is opened the first time a page uses WebRTC; a process that
  never does loads nothing.

A program links `yurba-html-webrtc`, a small static library with `yurba::html::rtc::engine()`, and ships `yurba-html-webrtc.dll` next to
its exe. The script engine only knows the interface in YurbaHTML's `yurba/html/rtc.h`.

## Build and test

```
cmake --preset x64-release
cmake --build --preset x64-release
node tools/tests/browser/webrtc.mjs dist/x64-release/YurbaBrowser.exe
```

The test runs from the YurbaBrowser folder. `yurba-html-webrtc.dll` comes from `deps` (downloaded with `-DYURBA_GIT_BASE`) or
from [libwebrtc's own build](docs/06-building-libwebrtc.md).
