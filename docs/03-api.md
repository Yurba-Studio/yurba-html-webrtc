# API

## `yurba::html::rtc::engine`

`yurba/html/rtc/rtc.h`:

```cpp
std::shared_ptr<yurba::html::rtc_engine> yurba::html::rtc::engine(std::shared_ptr<yurba::html::video_codecs> codecs);
```

The process's WebRTC engine. The first call (any thread) loads `yurba-html-webrtc.dll` from the folder of the module the
library is linked into, hands it the program's allocator and asks for the engine; later calls return the same one.
`codecs` carries H.264 (`yurba::html::js::media::video_codecs()` in YurbaHTML-JS); null leaves H.264 out. Returns
null when the DLL is missing or does not match the loader. The DLL and its threads stay loaded for the life of the
process.

Pass it to the script engine as a factory: `yurba::html::js::set_rtc_engine([codecs] { return yurba::html::rtc::engine(codecs); })`.

## The engine interface

`yurba/html/rtc.h` in YurbaHTML, namespace `yurba::html`. The script engine is its only caller; a program uses it only
to supply another WebRTC implementation.

| Member | What it does |
| --- | --- |
| `rtc_engine::create_peer(json, observer, error_name, error_message)` | Makes a peer connection from an `RTCConfiguration`, already checked, plus `exposeAddresses` (the page may see the machine's addresses) |
| `rtc_engine::capabilities(kind, sender)` | `RTCRtpSender`/`RTCRtpReceiver.getCapabilities(kind)` as JSON |
| `rtc_engine::generate_certificate(json)` | `RTCPeerConnection.generateCertificate` |
| `rtc_peer::call(op, method, json)` | Starts an asynchronous operation: `createOffer`, `createAnswer`, `setLocalDescription`, `setRemoteDescription`, `addIceCandidate`, `getStats`, `setParameters`; a `done` event with the same `op` answers it |
| `rtc_peer::query(method, json)` | Answers at once: the state, parameters, a transceiver's direction, `stop`, codec preferences, `restartIce`, `removeTrack`, `setConfiguration`, `transform`, DTMF |
| `rtc_peer::track_call(method, json, source)` | `addTrack`, `addTransceiver`, `replaceTrack` with the track's `capture_source` |
| `rtc_peer::receiver_source(transceiver)` | A transceiver's remote track as a `capture_source` |
| `rtc_peer::negotiation_still_needed(event_id)` | Whether a `negotiationneeded` event is still current |
| `rtc_peer::write_frame(transceiver, sender, frame, data)` | The page's answer to a `frame` event: the frame goes on with this payload |
| `rtc_peer::open_channel`, `send`, `close_channel` | Data channels; `send` returns false when the channel's queue is full |
| `rtc_peer::close()` | Stops everything; no event comes after it |
| `rtc_observer::rtc_notify(rtc_event&&)` | Events, on the engine's threads |

Peer methods are called on the page's thread and return quickly. Arguments and results with many fields are JSON in
the shapes of the W3C dictionaries; data channel messages and media are typed. Events (`rtc_event::type`): `done`,
`state`, `candidate`, `candidateerror`, `negotiationneeded`, `track`, `removetrack`, `unmute` (a remote track's first
media), `frame`, `datachannel`, `dcstate`, `dcmessage`, `dcbuffered`, `dcerror`.

## Interfaces

Every WebRTC interface Chrome 156 has, with its members in Chrome's order on the prototype, Chrome's
`Symbol.toStringTag`, and accessors where Chrome has accessors: `RTCPeerConnection`, `RTCSessionDescription`,
`RTCIceCandidate`, `RTCDataChannel`, `RTCRtpSender`, `RTCRtpReceiver`, `RTCRtpTransceiver`, `RTCDtlsTransport`,
`RTCIceTransport`, `RTCSctpTransport`, `RTCDTMFSender`, `RTCCertificate`, `RTCStatsReport`, `RTCError`, the event
classes (`RTCPeerConnectionIceEvent`, `RTCPeerConnectionIceErrorEvent`, `RTCTrackEvent`, `RTCDataChannelEvent`,
`RTCErrorEvent`, `RTCDTMFToneChangeEvent`), `RTCRtpScriptTransform`, `RTCEncodedVideoFrame`, `RTCEncodedAudioFrame`
and `webkitRTCPeerConnection`; in a dedicated worker `RTCRtpScriptTransformer`, `RTCTransformEvent` and
`onrtctransform`.

`RTCPeerConnection` called without `new` throws Chrome's `TypeError`. The legacy members are there too: the callback
forms of the methods, `addStream`, `getLocalStreams`, `getRemoteStreams`, `createDTMFSender` and the static logging
switches. Every method's `length` is Chrome's (`setLocalDescription.length` is 0, `setRemoteDescription.length` 1).

## Errors

The configuration is checked member by member in Chrome's order, with Chrome's messages: bad `iceServers` URLs
(`Failed to construct 'RTCPeerConnection': '...' is not a valid stun or turn URL.`), TURN without credentials, unknown
enum values, `iceCandidatePoolSize` out of range, expired certificates. Operations in the wrong state reject with
`InvalidStateError` and Chrome's message (`Failed to execute 'createOffer' on 'RTCPeerConnection': The
RTCPeerConnection's signalingState is 'closed'.`); SDP errors reject with `OperationError` and libwebrtc's text, which
is Chrome's. `RTCError` is a `DOMException` subclass with `errorDetail`, `sdpLineNumber`, `httpRequestStatusCode`,
`sctpCauseCode`, `receivedAlert` and `sentAlert`.

## Statistics

`getStats()` comes from libwebrtc's `RTCStatsCollector`, so the report types and their members are Chrome's. They are
shaped as Chrome's bindings shape them:

- members in the order `id`, `timestamp`, `type`, then the RTP stream base members, then the rest in alphabetical order;
- `timestamp` in milliseconds since the epoch, as a double;
- `address` and `ip` of a local candidate blank when the page sees host candidates by mDNS name.

Types a call produces: `certificate`, `codec`, `candidate-pair`, `local-candidate`, `remote-candidate`, `inbound-rtp`,
`outbound-rtp`, `remote-inbound-rtp`, `remote-outbound-rtp`, `media-source`, `media-playout`, `peer-connection`,
`transport`, and `data-channel` for each data channel. See the
[WebRTC statistics specification](https://www.w3.org/TR/webrtc-stats/).

## Codecs and SDP

`RTCRtpSender.getCapabilities()` and `RTCRtpReceiver.getCapabilities()` list the codecs and header extensions in
Chrome's order. Send: VP8, H.264, AV1, VP9; receive: VP8, VP9, H.264 baseline and main, AV1, H.264 high.

| Codec | Encoder | Decoder |
| --- | --- | --- |
| VP8 (with simulcast) | libvpx | libvpx |
| VP9 (profile 0, with k-SVC) | libvpx | libvpx |
| AV1 (with SVC) | libaom | dav1d |
| H.264 constrained baseline, baseline and main, packetization mode 1 and 0 | the program's `yurba::html::video_codecs` (Media Foundation) | the same |
| H.264 high | receive only, as Chrome without a hardware encoder | the program's `video_codecs` |
| Opus, G.722, G.711 (PCMU, PCMA), comfort noise, telephone events | libwebrtc | libwebrtc |

A program without Media Foundation codecs offers no H.264. `encodings[]` with several `rid`s works for every video
codec. The SDP is libwebrtc's, so the session lines, `a=extmap` ids, `a=rtcp-fb` lines and `a=fmtp` parameters are
those Chrome writes.

## Encoded transforms

Pages can see and change the encoded frames of a sender (between the encoder and the network) or a receiver (between
the network and the decoder), in both of Chrome's forms
([WebRTC Encoded Transform](https://www.w3.org/TR/webrtc-encoded-transform/)):

| Form | How a page uses it | Where the frames are handled |
| --- | --- | --- |
| `RTCRtpScriptTransform` | `sender.transform = new RTCRtpScriptTransform(worker, options)` | The worker: its `rtctransform` event hands it an `RTCRtpScriptTransformer` with `readable`, `writable` and `options` |
| `createEncodedStreams()` (Chrome's older form) | `const {readable, writable} = sender.createEncodedStreams()` | The page, or a worker the page transfers the two streams to |

A frame is an `RTCEncodedVideoFrame` or an `RTCEncodedAudioFrame`: `data` (an `ArrayBuffer` the page may replace),
`timestamp` (the RTP timestamp), `type` for video (`key`, `delta`, `empty`), `getMetadata()` and `toString()`, and a
copy constructor (`new RTCEncodedVideoFrame(frame)`). There is no `setMetadata()`, as in Chrome 156. A frame the page
never writes back is dropped: this is how a decrypting transform throws away what it cannot read. The engine gives up
on a frame after 3 seconds or when 240 frames wait, and the page side stops queueing frames for a stream that nobody
reads (60 frames). `generateKeyFrame()` resolves with the timestamp of the next key frame.

`getMetadata()` has Chrome's members in Chrome's order:

| Frame | Members |
| --- | --- |
| Video, sent | `contributingSources`, `mimeType`, `payloadType`, `rtpTimestamp`, `synchronizationSource`, `dependencies` and `frameId` (when the encoder gives a frame id), `height`, `spatialIndex`, `temporalIndex`, `width` |
| Video, received | The same with `receiveTime` after `payloadType` |
| Audio, sent | `captureTime`, `contributingSources`, `mimeType`, `payloadType`, `rtpTimestamp`, `synchronizationSource`, `audioLevel` |
| Audio, received | `contributingSources`, `mimeType`, `payloadType`, `receiveTime`, `rtpTimestamp`, `synchronizationSource`, `audioLevel`, `sequenceNumber` |

`captureTime` and `receiveTime` are on the `performance.now()` timeline of the context that reads them, so a frame
moved to a worker reads them on the worker's timeline. `audioLevel` is linear, as
`RTCRtpSynchronizationSource.audioLevel`.

Errors: a second `createEncodedStreams()` on the same sender or receiver throws `InvalidStateError` ("Encoded streams
already created"); `new RTCRtpScriptTransform(x)` with something that is not a `Worker` throws `TypeError`; one
transform on two senders or receivers throws `InvalidStateError` ("Transform is already in use");
`generateKeyFrame()` on a receiver's transformer and `sendKeyFrameRequest()` on a sender's reject with
`InvalidStateError`. `encodedInsertableStreams` in the configuration is kept and reported by `getConfiguration()`;
`createEncodedStreams()` works without it, as in Chrome.

## Environment variables

| Variable | Meaning |
| --- | --- |
| `YURBA_RTC_LOG=<file>` | Appends libwebrtc's own log (info level, with thread names) to the file, and each operation's time (`yurba op setRemoteDescription 2.1 ms`) and each state snapshot's time and size (`yurba state 0.1 ms, 7328 bytes`). A sandboxed process can write under `%LOCALAPPDATA%Low` |

Next: [Architecture](04-architecture.md).
