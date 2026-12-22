# Testing

The library is tested through YurbaBrowser, which uses it. From the YurbaBrowser folder, after building its
`x64-release` preset:

```
node tools/tests/browser/webrtc.mjs dist/x64-release/YurbaBrowser.exe
node tools/tests/browser/webrtc-transform.mjs dist/x64-release/YurbaBrowser.exe
```

YurbaBrowser's workspace check (`tools/scripts/check.sh`) runs both with every other browser test.

`webrtc.mjs` checks, with two peer connections on one local page:

- data channel messages both ways, text and bytes;
- an audio and a video track arriving;
- the remote video shown in a `<video>` (checked in a capture of the window) and the remote audio heard through Web
  Audio;
- the `getStats()` report types and members;
- mDNS host candidates;
- Chrome's error for a bad ICE server.

`webrtc-transform.mjs` checks encoded transforms:

- a sender's frames through `createEncodedStreams()` on the page (payload bytes flipped) and a receiver's through an
  `RTCRtpScriptTransform` in a worker (flipped back), with the remote video still decoding and playing;
- the frames' `toString()`, `type` and `getMetadata()` members;
- the worker's `rtctransform` event and Chrome's errors.

The tests make their media without a camera or microphone: a canvas through `canvas.captureStream()` and an oscillator
through a `MediaStreamAudioDestinationNode`. Their one click (an `AudioContext` needs a user gesture) is sent through
the debugging protocol, so no input reaches the system.

## The samples against Chrome

```
node tools/compat/webrtc-samples.mjs ours|chrome|both [filter] [out.json]
```

Runs the 50 pages of [webrtc.github.io/samples](https://webrtc.github.io/samples/) with their buttons pressed, in
YurbaBrowser and in Chrome with fake devices on both sides, and records script errors, each `<video>` and `<audio>`
(size, ready state, playing, moving), connection and ICE states and data channels. Two result files are compared by
signature, sample by sample. Run the Chrome side with `SAMPLES_VIEWPORT` set to YurbaBrowser's `innerWidth`x`innerHeight`:
pages scroll the pressed buttons into view, and a muted autoplay video scrolled out of view pauses in both browsers.
Comparisons mask random ids and measured times (`peerconnection/create-offer`, `peerconnection/negotiate-timing`).

In the run of 2026-12-10, 49 of the 50 pages match Chrome, the `insertable-streams/` ones included. The one difference
is `capture/canvas-record`: the recording is H.264 (Media Foundation), which needs even sizes, so it is 300x224 where
Chrome's VP8 keeps 300x225. Media Foundation's encoder ignores a display aperture.

## By hand

Calls with real services need accounts, cameras and a second device; YurbaBrowser's documentation lists what to try
("Calls (WebRTC)").

| Variable | Meaning |
| --- | --- |
| `YURBA_FAKE_CAPTURE=1` | (YurbaHTML-Render) cameras and microphones become a drawn picture and a 440 Hz tone, like Chrome's `--use-fake-device-for-media-stream` |
| `YURBA_BROWSER_FAKE_UI=1` | Camera and microphone prompts answer "allow" and the screen picker takes the first screen, like Chrome's `--use-fake-ui-for-media-stream` |
| `YURBA_RTC_LOG=<file>` | libwebrtc's log and the engine's timings ([API](03-api.md#environment-variables)) |

## When something fails

- `new RTCPeerConnection()` throws `NotSupportedError`: `yurba-html-webrtc.dll` is not next to the exe, or does not match the
  loader (`k_abi` in `src/loader.cpp`).
- Candidates but no pairs, with `Socket creation failed` in `YURBA_RTC_LOG`: the worker-and-network thread could not
  open sockets. Two connections on one machine need no network: their mDNS names are resolved inside the process.
- Media flows (`getStats()` counts packets) but nothing shows: look at the remote track's capture source
  (`remote_video` in `rtc_media.cpp`) and the `<video>`'s attachment.
