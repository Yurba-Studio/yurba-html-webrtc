# Architecture

## The pieces

| Layer | Where | What it does |
| --- | --- | --- |
| The page's objects | YurbaHTML-JS `src/dom/17-webrtc.js` | `RTCPeerConnection` and everything around it, in Chrome's shapes; checks arguments, throws Chrome's errors, keeps the state the page reads |
| The bridge | YurbaHTML-JS `src/engine/js_engine_media.cpp` (`lh.rtc*` natives, the `rtc` event) | Moves calls to the engine and the engine's events into the page's task queue |
| The loader | `yurba-html-webrtc` (`src/loader.cpp`) | Loads `yurba-html-webrtc.dll` on first use and returns its engine |
| The engine | `yurba-html-webrtc.dll` | One `webrtc::PeerConnectionFactory` per process, one `webrtc::PeerConnection` per page object |

The script engine knows only `yurba/html/rtc.h` ([API](03-api.md#the-engine-interface)), so it builds without any
WebRTC library.

## Source layout

```
include/yurba/html/rtc/rtc.h   yurba::html::rtc::engine()
src/loader.cpp         the loader, linked into the program
src/rtc_engine.cpp     the DLL: the factory, peer connections, snapshots, the yurba_html_webrtc_engine export, the log
src/rtc_media.cpp      local and remote tracks, the audio device
src/rtc_codecs.cpp     the codec factories
src/rtc_mdns.cpp       the mDNS responder
src/rtc_transform.cpp  frame_route: encoded transforms
src/alloc.cpp          the allocator hand-over
src/json.h             yurba::html::rtc::json = YurbaHTML's yurba/html/json.h
tools/webrtc/          the libwebrtc checkout and build (Building libwebrtc)
```

## Why libwebrtc

libwebrtc is Chrome's own WebRTC: ICE, DTLS, SRTP, SCTP, RTP/RTCP, jitter buffers, audio processing, congestion
control and codecs. Call services (Google Meet, Discord, Telegram Web, Jitsi, WhatsApp Web) are written against
Chrome's WebRTC: its SDP, codec list and order, `getStats()` report types, RTP header extensions, bandwidth estimation,
simulcast and SVC. With libwebrtc all of these come from the code Chrome runs, and only the JavaScript layer is ours.

| | libwebrtc | libdatachannel + libsrtp + own media engine |
| --- | --- | --- |
| What it has | Everything a call needs, as above | ICE (libjuice), DTLS, SRTP, SCTP and SDP; media is only packetized |
| Licence | BSD-3 with a patent grant; the libraries it links are BSD, ISC, Apache-2.0 | MPL-2.0 plus BSD |
| Size (x64) | 16.3 MB DLL: VP8, VP9, AV1 encode and decode, Opus, AEC3, DTLS, SCTP | ≈1 MB, plus Opus, libvpx and an AEC library (≈3 MB) |
| Audio processing | AEC3, noise suppression, AGC2, high-pass: what Chrome runs | To add |
| Bandwidth estimation | GoogCC with transport-wide congestion control, the feedback Meet's servers expect | To write |
| Jitter buffer, NACK, RTX, FEC, PLI/FIR | NetEq (audio), the video jitter buffer and frame buffer | To write |
| Simulcast and SVC | As Chrome: `scalabilityMode`, `rid`, `encodings[]` | To write |
| Build | gn and ninja with depot_tools, ≈8 GB checkout, ≈1-2 h | CMake, minutes |

GStreamer's `webrtcbin` (LGPL, very large) and Pion (Go) were the other candidates.

Size and memory are kept down by:

- **A small build**: no tests, examples, protobuf event logs, H.264 software codecs (OpenH264, FFmpeg), Android or iOS
  code, the built-in Windows audio device module or desktop capture: the engine already has capture and audio output.
- **Loading on demand**: the loader opens the DLL with `LoadLibrary` on the first `RTCPeerConnection` (or
  `getCapabilities()`, or a certificate).
- **Private copies**: libwebrtc carries its own BoringSSL and Abseil, as do the network library and V8. The DLL's only
  exports are C functions (`yurba_html_webrtc_engine`, `yurba_html_webrtc_set_allocator`), so no symbol of one version binds to code
  built against another.
- **One set of threads per process** (below), made on first use and kept; they sleep while no peer connection exists.

## Threads

libwebrtc runs two threads per process, as Chrome does:

| Thread | What runs there |
| --- | --- |
| `WebRTC signaling` | The `PeerConnection` objects; observers and every event the engine sends |
| `WebRTC worker and network` | Media (encoders, decoders, the audio mixer, statistics), sockets, ICE, DTLS, SCTP |

With a network thread of its own, two connections of one page connected in the middle of `setRemoteDescription`,
before the video stream existed, and the video then started at half the start bitrate and at 320x240.

The glue adds:

- one *audio device* thread, which plays out every 10 ms (see [Media](#media));
- one *pump* thread per local track, which moves camera, screen or microphone data into libwebrtc.

Page threads only call the interface, and every call returns at once. libwebrtc's proxies move the work to the
signalling thread and back where a result is needed at once (the state, parameters).

## Events and snapshots

The engine reports through `rtc_observer::rtc_notify` on its own threads. The bridge queues each event in the page's
inbox (`net_event::k_rtc`), and the page's thread hands it to the `rtc` hook, `lh.rtcEvent` in `17-webrtc.js`.

Every event that changes state carries a snapshot of the whole connection: the four states, the four descriptions,
`canTrickleIceCandidates`, every transceiver (`mid`, direction, current direction, stopped, its sender's and
receiver's track ids and DTLS transports), the DTLS and ICE transports' states and remote certificates, and the SCTP
transport. The page applies the snapshot first and then fires the events for what changed, in Chrome's order
(transports, `signalingstatechange`, `icegatheringstatechange`, `iceconnectionstatechange`,
`connectionstatechange`), so a handler reads the attributes of that moment. Operation answers (`done`) carry a
snapshot too, so a promise resolves after the events of the change it made, as in Chrome.

`negotiationneeded` carries libwebrtc's event id, checked again with `negotiation_still_needed` when the page's queue
is empty.

## The operations chain

`createOffer`, `createAnswer`, `setLocalDescription`, `setRemoteDescription`, `addIceCandidate` and
`RTCRtpSender.replaceTrack` run one at a time per connection, in the order the page called them, as the
specification's operations chain says. The page side keeps the queue: the next operation goes to the engine when the
last one's `done` has been handled. A `negotiationneeded` that arrives while the queue is busy waits for it to empty.

## Lifetime

A connection lives until the page calls `close()` or the document goes away (the engine closes every connection of a
document when it tears the document down). After `close()` no event reaches the page, as in Chrome. The DLL, the
factory and its threads stay for the life of the process: libwebrtc's threads cannot be stopped safely at exit.

## Memory across the DLL

Strings, vectors and shared objects cross the interface in both directions, and the program may replace
`operator new` (with mimalloc, say). The DLL therefore allocates its C++ objects from the program's heap: the loader
hands it the program's `operator new` and `operator delete` right after `LoadLibrary` (`yurba_html_webrtc_set_allocator`). What
static initializers allocate before that comes from a private heap and is recognized when freed. C code inside
libwebrtc (`malloc`) uses the CRT heap of `ucrtbase.dll`, shared with the program because both use the DLL CRT; none
of it crosses.

The interface has a version (`k_abi` in `src/loader.cpp`, checked by `yurba_html_webrtc_engine`; 2 added `write_frame`). A DLL
of another version returns no engine, and pages get `NotSupportedError`.

## Media

Local and remote tracks are the engine's `yurba::html::capture_source` objects: the camera, the microphone and a shared
screen are capture sources already (YurbaHTML-Render), and a remote track is one more kind. So a remote track plays
in `<video>` and `<audio>`, is drawn to a canvas, recorded or sent on to another peer by the same code that handles a
camera.

**Local tracks**: `addTrack`, `addTransceiver` and `replaceTrack` give the engine the track's capture source. The
engine makes one libwebrtc track per page track (kept by the track's id, so a track sent on two connections is read
once) with a pump thread:

- **Video** (`local_video` in `rtc_media.cpp`): each new BGRA frame of the source is converted to I420 with libyuv at
  an even size and given to libwebrtc's `AdaptedVideoTrackSource`, which scales and drops frames as the encoder and
  the bandwidth estimate ask. A screen source is marked as a screencast, so libwebrtc keeps resolution and lowers the
  frame rate first, as Chrome does for `getDisplayMedia`.
- **Audio** (`local_audio`): the source's float samples are read in 10 ms chunks, converted to 16-bit and, unless the
  page turned off `echoCancellation`, `noiseSuppression` and `autoGainControl` all three, run through libwebrtc's
  audio processing before they reach the senders. The processed sound is mono, as Chrome's.

**Audio processing**: one `AudioProcessing` per process runs AEC3 echo cancellation, noise suppression (high), the
adaptive digital gain controller (AGC2) and the high-pass filter: Chrome's defaults for a microphone. The echo
canceller's reference is the remote audio libwebrtc mixes for playout, so every remote voice in the process is
cancelled out of every microphone.

**Remote tracks**: `rtc_peer::receiver_source` wraps a transceiver's remote track as a capture source (`remote_video`,
`remote_audio`). The page's `RTCRtpReceiver.track` is that source as a `MediaStreamTrack`: muted until its first media
arrives (`unmute`), ended when the transceiver stops or the connection closes.

- **Video**: decoded frames (any buffer type) are converted to BGRA and kept as the source's latest frame; the frame
  rate is measured for `getSettings()`.
- **Audio**: a process-wide audio device (`audio_device`, libwebrtc's `AudioDeviceModule`) runs a thread that asks
  libwebrtc every 10 ms for the mixed playout (`NeedMorePlayData`). That one call drives NetEq for every receiving
  stream and feeds the echo canceller. The device writes nothing itself: each remote audio track is a sink on its
  libwebrtc track, gets its own decoded samples, and keeps the newest second as 48 kHz stereo floats for the reader
  that the page's `<audio>` or Web Audio graph opens. Output then goes through the engine's normal audio output, so
  muting a tab or choosing an output device works as for any other sound. The device also counts what it pulled, for
  the `media-playout` stats.

**Codecs**: libwebrtc's codec factories are replaced by ours (`rtc_codecs.cpp`). They return libwebrtc's own codecs
for VP8, VP9 and AV1 and wrap the program's `yurba::html::video_codecs` for H.264 (the codec Chrome builds with OpenH264
and FFmpeg), through the same interface WebCodecs uses. Every encoder sits behind libwebrtc's simulcast adapter, as in
libwebrtc's built-in factory.

## Network

ICE, STUN, TURN, DTLS and SCTP run on the worker-and-network thread. The sockets come from libwebrtc's
`BasicPacketSocketFactory` on that thread's socket server (Winsock), and the interfaces from `BasicNetworkManager`.
Each peer connection gets a `BasicPortAllocator` with shared sockets and IPv6 (Wi-Fi included), as Chrome's
`P2PPortAllocator` is set up. TURN over UDP, TCP and TLS works through the same factory; TURN over TLS uses
libwebrtc's own BoringSSL. The program's proxy settings, DNS over HTTPS and content filter do not apply to WebRTC
traffic, as in Chrome.

libwebrtc runs in the process that runs the page and opens its sockets there. A sandboxed process whose fetches go
through another process has never started Winsock, so `yurba_html_webrtc_engine` calls `WSAStartup` itself. Moving the sockets
out of that process would follow Chrome's P2P socket model: a `PacketSocketFactory` and a `NetworkManager` whose
sockets and interface list are messages to a socket host in another process, which checks each send against the peer
addresses ICE has learned; media and DTLS stay with the page and only datagrams cross. The engine interface would not
change.

**Input held while a description is applied**: while `setLocalDescription` or `setRemoteDescription` runs, the network
thread reads no socket, for at most 50 ms (`holding_sockets` in `rtc_engine.cpp`); it still runs its tasks and still
sends. libwebrtc applies a description in stages, transports (ICE, DTLS) first and media streams after. In Chrome the
sockets are in another process, so a call between two connections of one page cannot come up between those stages;
over loopback on our own thread it did, the audio stream started before the video stream existed, and the video got
half the 300 kbps start bitrate and dropped to 320x240 for seconds. Chrome sends 640x480 from the first frame.

**mDNS host candidates**: Chrome hides a page's local addresses behind mDNS names unless the page has camera or
microphone permission, and so does the engine:

- A page with that permission (`exposeAddresses`, which the script engine sets) uses a network manager that gives the
  real addresses.
- Any other page uses one whose mDNS responder (`rtc_mdns.cpp`) replaces each host address with a random
  `<uuid>.local` name, registers it, and answers queries for it on `224.0.0.251:5353` and `[ff02::fb]:5353`.
- Remote `.local` candidates are resolved by the same responder first (names this process made, so two pages on one
  machine connect without the network) and then by an mDNS query.

## Matching Chrome

Call services and bot checks read more than the SDP: which interfaces exist, how their prototypes are laid out, what
an error says, what `getStats()` returns. The page side is written so that each of these reads as Chrome 156 does
([API](03-api.md#interfaces)). YurbaHTML-JS's generated tables (`src/dom/28-stubs.js` and the others, made by the
generators in `YurbaBrowser/tools/compat`) put native-looking functions, property order and descriptors in place, as
for every other interface. The engine's WebIDL wrapper takes a method's `length` as its required argument count, so
optional arguments in `17-webrtc.js` are written with defaults (`desc = undefined`).

## Encoded frames

1. The first time a sender or receiver gets a transform or encoded streams, the page side calls
   `rtc_peer::query("transform", {"transceiver","sender","on":true})`. The engine puts a `frame_route`
   (`src/rtc_transform.cpp`, a `webrtc::FrameTransformerInterface`) on the libwebrtc sender or receiver with
   `SetFrameTransformer`. It stays for the life of the connection: libwebrtc rebuilds a video send stream each time its
   transformer changes, so taking a transform off only switches the route off, and frames then pass straight through.
2. libwebrtc calls `Transform()` on its encoder or receive thread. A route that is on keeps the frame under a number
   and posts a `frame` event: the payload, and a JSON description with the kind, type, timestamp and metadata (times
   as milliseconds before the event).
3. The event reaches the page's thread like every other engine event. The page side makes a frame object and puts it
   in the route's `ReadableStream`.
4. The page (or the worker) writes the frame to the `WritableStream`; `lh.rtcFrame` reaches
   `rtc_peer::write_frame(transceiver, sender, number, payload)`, and the engine hands the waiting frame with the new
   payload to libwebrtc's callback, which carries on to the packetizer or the decoder on its own thread.

The worker of an `RTCRtpScriptTransform` gets its frames through transferred streams (YurbaHTML-JS `02-window.js`):
the readable and writable stay on the page's thread and the worker reads and writes them through a message channel,
frame by frame. A frame crosses as its state (the engine's number, the payload, the metadata), so a frame the worker
writes goes back to the same waiting frame in the engine. The constructor posts the streams, the options and a control
port to the worker as one message, which `06-worker.js` turns into the `rtctransform` event; `generateKeyFrame()` and
`sendKeyFrameRequest()` travel over the control port. The frames pass the page's thread on their way to the worker,
where Chrome hands them to the worker directly: a page whose main thread is busy for a long time delays its media.

Next: [Testing](05-testing.md).
