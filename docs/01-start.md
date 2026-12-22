# Getting started

## Turning it on

A program that runs pages links `yurba-html-webrtc`, ships `yurba-html-webrtc.dll` next to its exe, and gives the script engine
a way to reach the WebRTC engine before any page starts:

```cpp
#include <yurba/html/js/engine.h>
#include <yurba/html/js/media.h>
#include <yurba/html/rtc/rtc.h>

auto video_codecs = yurba::html::js::media::video_codecs();   // H.264 through Media Foundation (YurbaHTML-JS)
yurba::html::js::set_video_codecs(video_codecs);
yurba::html::js::set_rtc_engine([video_codecs] { return yurba::html::rtc::engine(video_codecs); });
```

The function runs the first time a page constructs an `RTCPeerConnection` (or asks for codec capabilities or a
certificate), so a process that never uses WebRTC never loads the DLL. Without `set_rtc_engine`, or without the DLL,
pages still see every WebRTC interface, and `new RTCPeerConnection()` throws `NotSupportedError`.

## What a page does with it

The code written for Chrome runs as it is:

```js
const pc = new RTCPeerConnection({ iceServers: [{ urls: 'stun:stun.l.google.com:19302' }] });
const stream = await navigator.mediaDevices.getUserMedia({ audio: true, video: true });
for (const t of stream.getTracks()) pc.addTrack(t, stream);
pc.ontrack = (e) => { video.srcObject = e.streams[0]; };
pc.onicecandidate = (e) => signal({ candidate: e.candidate });
await pc.setLocalDescription();
signal({ description: pc.localDescription });
```

- Camera, microphone and screen permissions are asked through the program's usual prompt (`getUserMedia`).
- Peer connections need no permission, as in Chrome. A page with camera or microphone permission sees the machine's
  IP addresses in its ICE candidates; any other page sees mDNS names (`<uuid>.local`).
- `signal` is the page's own signalling channel (a WebSocket, a server): WebRTC leaves it to the page.

Next: [Building](02-building.md), then the [API](03-api.md).
