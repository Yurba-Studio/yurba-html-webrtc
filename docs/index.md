# YurbaHTML-WebRTC Documentation

- [Getting started](01-start.md): turning WebRTC on in a program, and what a page does with it
- [Building](02-building.md): requirements, `yurba-html-webrtc.dll` from `deps`, the loader library, using it from another
  CMake project
- [API](03-api.md): `yurba::html::rtc::engine`, the engine interface, what pages get: interfaces, errors, statistics, codecs,
  encoded transforms
- [Architecture](04-architecture.md): why libwebrtc, the source layout, threads, events, memory across the DLL, media,
  network and mDNS, the path of an encoded frame
- [Testing](05-testing.md): the browser tests, the webrtc.github.io samples against Chrome, fake devices, the log
- [Building libwebrtc](06-building-libwebrtc.md): the checkout, the scripts in `tools/webrtc`, the patches, the build
  arguments
