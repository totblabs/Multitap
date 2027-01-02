# Remote session protocol

The wire contract between the Multitap client, the broker/relay and the Host
for streaming sessions (Multitap Streaming): Host enrollment and its control
channel, connecting, the session sockets, control JSON, binary media and the
optional features the peers negotiate. The component overview is in
[ARCHITECTURE.md](../ARCHITECTURE.md), the engine in
[multitap-streaming.md](multitap-streaming.md). The broker side is `server/src/relay.mjs`
and the modules it imports, the Host side `apps/windows_host/src/`, the client
side `apps/windows_client/lib/data/` and `apps/windows_client/windows/runner/`.

## Conventions

- Every session authenticates through the broker on its configured public HTTPS
  origin. Clients authenticate with `Authorization: Bearer <session token>`,
  Hosts with `Authorization: Host <host token>`. No credential is ever put in a
  URL, and the user never supplies a Host destination address or port. Negotiated
  UDP peer candidates are scoped to that authorized session.
- Messages are validated field by field. Unknown or missing fields, values out
  of range, or a message of a feature the session did not negotiate end the
  session (from the client: `invalid_input`) or drop the Host channel
  (`invalid_control`, `invalid_media`, ...). The relay rebuilds what it forwards.
- Optional features share one negotiation pattern:
  1. The Host advertises an exact marker in its capabilities (for example
     `cursorProtocol:'cursor-v1'`). The broker passes exactly that value to
     clients in the desktop list; anything else is omitted and never
     invalidates the other capabilities.
  2. A client sends the matching connect field only when its inventory shows
     the capability (a broker that does not know a field refuses the request).
     A malformed value is 400 with the feature's own code.
  3. The broker grants the feature (the marker in the connect response and in
     `session.start`) only when the Host advertised it and, where a permission
     applies, the assignment allows it. Not granting is not a failure unless
     stated otherwise: the session simply runs without the feature.
  4. A client rejects a grant it did not request, or with another value.

  In the compatibility tables "released" means a peer that does not know the
  feature.
- Most input and cursor features apply to ordinary single-output streams.
  Independent outputs (`tracks-v1`, 모든 모니터 사용) get a feature only
  through its own tracks marker, as noted per feature.

## Host enrollment and control channel

- Host settings ask to enrol: `POST /api/v1/hosts/requests`
  `{requestKey, hostname, machineUuid, version}` -> 201
  `{requestId, status:'pending', expiresAt, retryAfterSeconds:3}`. A Host whose
  settings window shows the verification code sends
  `X-Multitap-Host-Request-Code: v1`. The request key stays protected on the
  machine; the broker stores only its hash.
- The Host service polls `POST /api/v1/hosts/requests/status`
  `{requestId, requestKey}` and may withdraw with `.../cancel`. A request
  expires after 10 minutes. A pending request never receives a credential.
- The server may refuse to take a request: 428 `proxmox_setup_required`,
  429 (`too_many_host_requests`, `host_request_capacity`), 409
  `host_request_pending` (four live requests already claim the machine) or
  another 4xx. Host settings say why and show no verification code (the
  console has nothing to compare it with); the Host sends the same request
  again until the server takes it or ten minutes pass.
- The Host never compares the server's `expiresAt` with its own clock (a new
  Windows may be hours off until it synchronises): the server ends a request
  (`expired`, or 404), and the Host stops asking only after ten minutes
  without an answer. Host settings show the deadline on the Windows clock, ten
  minutes from the server taking the request.
- The administrator sees each pending request with a verification code
  derived from the request key (the same code Host settings show) and the
  Proxmox VM whose SMBIOS UUID matches the claimed `machineUuid`. Approval
  reads that UUID from Proxmox again; several live requests for one machine
  must be resolved explicitly before one can be approved.
- After approval the status answer carries `credentials` (including `hostId`,
  `hostToken` and `desktopId`). The Host keeps the token in protected machine
  storage; the broker stores its hash.
- The older single-use code API (`POST /api/v1/admin/desktops/:id/enrollment`,
  then `POST /api/v1/hosts/enroll` `{code, hostname, machineUuid, version}`)
  remains for Hosts that predate the request flow.
- The Host service keeps one outbound WSS `/api/v1/hosts/channel` with its
  Host token and `X-Multitap-Host-Protocol: capabilities-v1` (one channel per VM;
  a second is 409). It sends `host.capabilities` (acknowledged with
  `host.capabilities.ack`), heartbeats and operation results; single-output
  session control (`session.start`, `session.stop`, `input.reset`, input)
  reaches it on this channel. Independent outputs and the redirection channels
  use their own per-session sockets under `/api/v1/hosts/sessions/:id/`.
- A Host that dials while the broker still holds its earlier channel (host-redial-v1,
  broker 1.2.94): the Host dials again only after its own end of that channel is
  gone, but a path that broke tells the broker nothing, and its heartbeat needs 10
  to 30 s to notice. A dial with `X-Multitap-Host-Machine` equal to the machine
  the Host was approved on, with the token the held channel came with, is still
  answered 409, and the broker pings the held channel at once. A channel that
  answers or sends anything stays, and later dials ask it again. A dial that comes
  700 ms or more after the ping, with nothing heard since, takes the channel: the
  held one is closed as `host_disconnected` with the detail `host_redial`, and its
  sessions wait for the new channel like after any lost connection
  (host-resume-v1). The Host's dials come about 0.25, 0.75 and 1.75 s after it
  lost the channel, so the third is the one admitted. A dial that names no machine
  is refused until the heartbeat ends the held channel, as before.
- Sound before the capabilities: on a `capabilities-v1` channel a kind-2 packet of
  any length is a valid envelope until the Host's first capabilities arrive (it
  reaches no session). A Host that streamed through a lost channel can send an
  Opus packet on the new one before it says that it sends Opus; brokers up to
  1.2.93 dropped the new channel for it (`invalid_media`) and the Host dialled
  once more.

### Host capabilities

`host.capabilities` reports readiness and features. Required booleans:
`service`, `interactiveSession`, `streaming` and `virtualDisplayReady`.
Optional: `monitors`
(1-16 `{id, width, height, primary, modes?}`, ids `'0'`-`'15'`),
`dynamicResolution`, `viewportProvisioning`, `resizeProtocol`,
`virtualMonitorControl`, `clipboard`, `clipboardSync`, a fixed
`viewportFailureReason`, and the feature markers in the
[capability index](#capability-index).

A running service is not streaming readiness: the worker in the user's
session must find and validate the owned virtual outputs before `streaming` is
true. Without an interactive user, an owned output or while in maintenance
the Host reports `streaming:false` and connects are refused with 409
`stream_unavailable`. One exception: a Windows that is locked with
somebody signed in, on a Host that streams the lock screen
([lock screen in the stream](#lock-screen-in-the-stream-lock-stream-v1)).

### Stand-still records (host-held-v1)

The display part of `host.capabilities` is read from the service's own
publication of its virtual outputs. The service loop refreshes that
publication every 1.9 s and its readers accept it for 5 s, so a loop held up
for more than about three seconds leaves it too old. While the service relays
a stream's video the report accepts an older refresh (what the publication
says is checked as always): the video proves that the outputs are there, and
the display of a running stream is not reported as pending. The broker closes
a session's clipboard on a report without `clipboard`.

A Host that stood still records where, as hostAction 277 with `ok:false`,
`stale` the milliseconds, and `items` how many more of the same stage were
left out since the last row (one row a minute for each stage, with the longest
of them):

| `stage` | What stood still | `expected`, `cause` |
| --- | --- | --- |
| 1 | The publication was older than 5 s under a relayed stream, and was accepted | |
| 2 | One pass of the service loop took 1.5 s or more | `cause` the slowest part of the pass (1 run marker, 2 automatic sign-in, 3 virtual display, 4 private diagnostics, 5 session change, 6 broker connection, 7 maintenance, 8 profile recovery, 9 display recovery, 10 display adapters, 11 render observation, 12 capabilities, 13 boot record), `expected` that part's milliseconds |
| 3 | The service loop woke 1.5 s or more after the time it had asked for | |
| 4 | Nothing came from the stream worker for 2 s or more while video was being relayed (a resize and the stream's end are not counted) | `expected` the milliseconds the service spent passing the packet before it on |
| 5 | The stream worker left a command (input, a bitrate, a request for a whole picture) untaken for 1.5 s or more. The commands wait on a thread of their own, so the video goes on; after 15 s the stream ends | `expected` the commands that stood behind it |
| 6 | One message of the client kept the session's lock for 1.5 s or more | `cause` 1 sign-in, 2 a resize, 3 input, 4 a game controller, 5 anything else |

The UDP leg writes its own record (hostAction 271 stage 3 `error` 10, see
[UDP media](#udp-media-udp-media-v1)).

The stream worker takes its commands one after the other. What kept it for
half a second or more is hostAction 200 with `ok:true`: stage 256 is one
command (`error` = code << 24 | milliseconds; 1 input, 2 input reset,
3 clipboard, 4 display scale, 5 lossless tiles, 6 bitrate, 7 a request for a
picture, 8 text cursor, 9 pointer, 10 anything else), and stage 255 is a change
of the Windows display scale (`error` = milliseconds), which runs beside them
and holds none of them up.

## Connecting

`POST /api/v1/desktops/:id/connect` with the Bearer token. An empty body is a
default stream; otherwise:

```json
{"mode":"stream","options":{"maxWidth":1920,"maxHeight":1080,"fps":60,"bitrate":12000000,"audio":true,"monitor":"0"}}
```

plus the connect fields of the features the client wants.

- `mode` is `stream` (the default), the only connection mode. Another value is
  refused with 400 `invalid_connection_mode` (`rdp`: 409 `rdp_not_supported`).
- `options` (the values above are the defaults): `maxWidth`/`maxHeight` even,
  128-3840 by 128-2160 (larger with [stream sizes](#stream-sizes)); `fps` 30 or
  60; `bitrate` 4-20 Mbps, or up to 100 Mbps and `bitrateMode:'auto'` with a
  [`bitrate-adaptive-v1`](#adaptive-bitrate) Host; `audio`; `monitor` an id the
  Host lists (`'0'`-`'15'`) or `all`, a composite of the owned outputs.
  Anything else is 400 `invalid_stream_options`; a monitor the Host does not
  list is 409 `monitor_unavailable`.
- The broker checks the account, the assignment, the Host's channel (409
  `host_not_registered`), its readiness (409 `stream_unavailable` with a
  reason), pending display, console or cleanup work on the VM (409, for example
  `session_cleanup_pending`) and that nobody else uses the VM: one controller
  per VM, otherwise 409 `desktop_busy` with
  `details:{reason:'controller_in_use', takeover}`.
  `POST /api/v1/desktops/:id/takeover` lets an account the VM is assigned to
  end the other session.
- Same PC (`same-pc-v1`): every desktop of `GET /api/v1/desktops` and
  `GET /api/v1/desktops/:id` carries `hostMachineTag`, the lowercase hex
  SHA-256 of `multitap-same-pc-v1
<desktop id>
<SMBIOS system UUID of its
  Host, lowercase>`. The UUID itself is not listed. The Windows app derives
  the same value from the SMBIOS UUID of the PC it runs on; where the two are
  equal the desktop's Host runs on that PC, and the app shows that on the card
  and sends no connect request (the Host would move every window, the app
  included, onto its virtual display). An app that cannot read the UUID, a
  list without the field and the Android app connect normally. The broker
  itself refuses nothing here.
- The response is `{sessionId, webSocketUrl, mode, transport, options,
  clipboardPolicy, sessionCancellationProtocol:'session-cancel-v1', ...}` plus
  the granted markers and channel URLs (`clipboardWebSocketUrl`,
  `printWebSocketUrl`, `driveWebSocketUrl`, `usbWebSocketUrl`). `transport` is
  `media-v1`, `media-epoch-v1` (resizable, see
  [display size](#display-size-and-resize)) or `media-tracks-v1`
  ([independent outputs](#independent-outputs-tracks-v1)).
- The client opens `webSocketUrl` (`wss://<origin>/api/v1/sessions/<id>`,
  Bearer) within 30 seconds; one socket per session. A session the client no
  longer wants is released with `DELETE /api/v1/sessions/:id` ->
  `{sessionId, released:true}` (404 `session_not_found` when it is already
  gone).
- When the client attaches, the broker sends the Host `session.start`.
  During the session the relay re-checks account, assignment and permissions
  every 250 ms and on every assignment change. Any end sends the Host
  `input.reset` and `session.stop {sessionId, reason}` and the client
  `{type:'session.ended', reason, detail?}`; a revoked grant ends as
  `authorization_revoked`.

Media uses WSS, the broker's [UDP relay](#udp-media-udp-media-v1), or an
authenticated direct UDP path when `udp-direct-v1` is negotiated. LAN
reachability is never required. Failed direct discovery retains the relay.

## Control JSON

Broker -> Host when the client attaches (ordinary stream):

```json
{"type":"session.start","sessionId":"<uuid>","mode":"stream","width":1920,"height":1080,"fps":60,"bitrate":12000000,"audio":true,"monitor":"0","clipboardPolicy":{"textToRemote":false,"textToLocal":false,"filesToRemote":false,"filesToLocal":false}}
```

plus the session's grants (feature markers, channel URLs such as `clipboardUrl`,
`printUrl`, `driveUrl` and `usbUrl`, and `resizeProtocol:'epoch-v1', epoch:0`
for a resizable stream). The Host captures only Multitap-owned virtual
outputs, never the Proxmox console or another product's display; `width` and
`height` are encoding ceilings, never an upscale. It answers:

```json
{"type":"stream.info","codec":"h264","width":1920,"height":1080,"sourceWidth":1920,"sourceHeight":1080,"fpsTarget":60,"audio":{"sampleRate":48000,"channels":2,"format":"s16le","available":true}}
```

`audio.available` is false when Windows had no sound device as the stream
began; the client says so. The Host keeps looking for one, and the sound of a
device that comes during the stream is sent all the same.

Source and encoded geometry are separate. Input coordinates are normalised to
the selected source rectangle, including negative origins and the `all`
composite. A Host that cannot stream sends
`stream.unavailable {sessionId, reason}` (`no_interactive_session`,
`virtual_display_required`, `worker_failed`, `capture_failed`,
`encoder_failed`, `host_maintenance`) and keeps its channel.
An app that has shown a picture of the session answers `capture_failed` and
`encoder_failed` (the desktop's graphics driver was reset or replaced) with
one new connection of its own, at most once a minute; before a first picture
it shows the reason.
A Host whose streaming process stops without having been asked to says so
too (`worker_failed`), also while a resize is pending: the Broker does not
wait out that resize, and also when a client's control on independent outputs
is the first to find the process gone. When Windows ended that process with
the user's session (exit code `DBG_TERMINATE_PROCESS`: a restart, a shut
down or a sign-out), the Host waits up to 10 s first. A restart or a shut down stops the Host
service, and its channel's close ends the session as a Host loss
(`host_disconnected`), so the client waits for the desktop and connects
again. A sign-out leaves the service running; the Host then says
`no_interactive_session` (or `worker_failed` when someone is signed in
again). A stop of the session meanwhile is not answered.

Host -> client once per second:
`{"type":"stream.stats","capturedFps":0,"encodedFps":0,"bitrateKbps":0}`, with
measured values only; features below add their own members.

Client -> Host (the relay adds `sessionId`):

```json
{"type":"input","event":"key","vk":91,"scan":0,"down":true,"extended":true}
{"type":"input","event":"move","x":0.5,"y":0.5}
{"type":"input","event":"button","button":"left","down":true,"x":0.5,"y":0.5}
{"type":"input","event":"wheel","delta":120,"x":0.5,"y":0.5}
{"type":"input","event":"wheel","delta":120,"horizontal":true,"x":0.5,"y":0.5}
{"type":"input.reset"}
{"type":"ping","id":"nonce"}
{"type":"session.stop"}
```

The optional `horizontal: true` field requires both coordinates and a stream
connection response with `horizontalWheelProtocol: "horizontal-wheel-v1"`.
The broker grants it only when the Host advertises that capability. It checks
the grant and current Host on each horizontal wheel event. On independent
outputs the usual track ID still selects the target. Positive deltas scroll
right horizontally or up vertically. One wheel detent is 120 units. Smaller
integer deltas support precision touchpads. Omit the field for vertical scroll
and drop horizontal scroll entirely without a grant.

`vk` 1-255, `scan` 0-65535, `button` `left`, `right`, `middle`, `x1` or `x2`,
`delta` at most ±12000, coordinates 0..1. Client messages are text only, at
most 8 KiB each and 2000 messages (32 MiB) per second. A `ping` makes the full
trip to the Host and back as `{"type":"pong","id":...}`; the client shows it as
round-trip time, not as one-way video latency. Input that arrives while the
output is being prepared or resized is dropped, not queued.

While the remote view has focus, the Windows client captures ordinary Windows
shortcuts, including the Windows key and Alt+Tab, and gives them back on
focus loss with `input.reset`, so the Host releases every pressed key and
button. Ctrl+Alt+Shift+F12 releases the local capture; Ctrl+Alt+Del stays with
the local PC. The Android app gets every key Android gives it from a real
keyboard; those Android acts on itself (Alt+Tab, combinations with the Windows
key) it asks for while the desktop has the keyboard and gives back with the
capture (system-keys-v1, `AndroidSystemKeys.kt`): with
`WindowManager.LayoutParams.setKeyboardCaptureEnabled` and the permission
`CAPTURE_KEYBOARD` from Android 16 QPR2 (API 36.1) on, and on Samsung devices
of any version the Windows key with Samsung's
`SemWindowManager.requestMetaKeyEvent`, too. The diagnostics field `systemKeys`
says which were taken (0 none, 1 Android, 2 Samsung, 3 both). Android keeps
the combination Win+H, its way home, even then (36.1 and 37.0). The Host's worker injects with the signed-in user's token (for
an administrator, the linked elevated token), so elevated windows such as Task
Manager accept input; the secure desktop (UAC prompt, Ctrl+Alt+Del screen) is
never a target of ordinary injected input.

A picture without the capture (its window is not in front, or its input was
given back) still sends the wheel turned over it, as Windows scrolls its own
windows: one `wheel` with its position and output, with nothing before or after
it and no claim to the keyboard. Nothing goes out while something covers the
picture, while a size changes, before the first picture, or with the mouse lock
on, where the desktop owns the pointer's place.

## Binary media

A 12-byte little-endian header followed by the payload:

| Bytes | Meaning |
|---|---|
| 0 | kind: 1 = H.264 Annex B video, 2 = audio, 3 = cursor record ([cursor-v1](#cursor-separation-cursor-v1)) |
| 1 | flags: bit 0 = key frame (video); zero otherwise |
| 2-3 | `media-epoch-v1`: uint16 epoch; `media-v1`: zero |
| 4-11 | uint64 presentation time in microseconds since the capture session began |

- Video carries SPS/PPS before the first IDR of every stream. The Host
  encodes with x264 on the CPU, with NVENC or AMF when the VM has a supported
  GPU, and with the Microsoft software encoder as fallback; clients decode with
  Media Foundation (Windows) or MediaCodec (Android). Re-encoding a cached
  frame is not a new desktop update; fresh captures, encoding and decoding are
  measured separately.
- Audio is WASAPI loopback at 48 kHz stereo: s16le PCM in whole 4-byte frames,
  or, with `audio-opus-v1`, one 10 ms Opus packet per message preceded by a
  little-endian u16 sequence number. `session.start` then carries
  `audioCodec:'opus'` and `stream.info` states the format actually sent.
  Independent outputs get Opus only with `audio-opus-tracks-v1`. The Host
  captures the default render endpoint (console role); after any capture
  error or a change of that default it opens the capture again with a backoff
  for the life of the stream, so the sound pauses instead of ending. A packet's
  PTS is its first sample on the stream clock, taken from the capture's own
  position, so consecutive packets are exactly their length apart; a silence
  or a reopened capture starts the stamps over (a gap in PTS, no sequence gap).
- A message is at most 4 MiB; each relay socket queue is bounded at 8 MiB.
  When a client's backlog passes half of that, a Host that advertises
  `keyFrameProtocol:'keyframe-v1'` receives `{type:'stream.keyframe', sessionId}`;
  the client's video stops until that IDR and audio is dropped while the
  backlog stays above the bound. Without keyframe-v1 a full queue disconnects
  the client (`client_backpressure`). Nothing is queued without bound and no
  frame rate or latency figure is invented.

## Capability index

Markers that appear in the Host capabilities, the desktop list, the connect
request and the grant. Sections below give the details.

| Marker | Host capability | Connect field | What it adds |
|---|---|---|---|
| `epoch-v1` | `resizeProtocol`, `dynamicResolution`, `viewportProvisioning` | `resizeProtocol` | the owned output follows the client's viewport ([display size](#display-size-and-resize)) |
| `resize-accept-v1` | `resizeAcceptProtocol` | - (the broker adds `resizeAcceptProtocol` to `stream.resize`) | a change the Host cannot make now (a UAC prompt on the secure desktop) is refused before anything stops, and the session goes on ([display size](#display-size-and-resize)) |
| `epoch-v1` (initial) | `initialViewportProtocol` | `initialViewportProtocol`, `initialViewport` | the output is prepared at the window's size before the first frame |
| `separate-v1` | `viewportEncoderLimitsProtocol` | same | encoding ceilings independent of the source size |
| `stream-size-v1`, `stream-size-v2` | `streamSizeProtocol`, `streamSizeProtocols` | `streamSizeProtocol`, `decoderLimits` | source-size pictures within the decoder's limits ([stream sizes](#stream-sizes)) |
| `tracks-v1` | `videoTrackProtocol`, `trackViewportProvisioning` | `mediaProtocol`, `tracks` | one video track per owned output ([independent outputs](#independent-outputs-tracks-v1)) |
| `console-profile-v1`, `group-v1` | `streamProfileProtocol`, `streamProfileViewportProtocol`, `streamProfileTracksProtocol` | `streamProfileTracksProtocol` (tracks only) | every display other than the owned outputs (the Proxmox console, a vGPU head, a physical monitor) is switched off for the stream and restored afterwards ([display-manager-v2.md](display-manager-v2.md)). The broker adds the private `consoleProfile` proof only when Proxmox shows standard VGA for the registered VM; any other display, or a Proxmox read that fails or takes over 10 s, starts the same stream without it (and without the `group-v1` marker), recorded as `stream_console_unverified`. A VM that Proxmox reports with another SMBIOS UUID ends with `host_machine_mismatch`, a changed registration with `desktop_changed` |
| `bitrate-adaptive-v1` | `bitrateProtocol`, `maxBitrate` | `options.bitrateMode`, `options.bitrate` | [adaptive bitrate](#adaptive-bitrate) |
| `audio-opus-v1`, `audio-opus-tracks-v1` | `audioCodecProtocol`, `audioCodecTracksProtocol` | `audioCodecProtocol` | Opus audio ([binary media](#binary-media)) |
| `udp-media-v1` | `udpMediaProtocol` | `udpMediaProtocol` | media over the broker's UDP relay ([UDP media](#udp-media-udp-media-v1)) |
| `udp-direct-v1` | `udpDirectHostProtocol` (broker shows `udpDirectProtocol`) | `udpDirectProtocol` | authenticated direct UDP, retaining UDP relay and WSS fallback |
| `keyframe-v1` | `keyFrameProtocol` | - | `stream.keyframe` asks the Host for an IDR |
| `session-resume-v1`, `host-resume-v1`, `tracks-resume-v1` | `keyFrameProtocol`, `hostResumeProtocol`, `trackResumeProtocol` | `sessionResumeProtocol` | a short transport loss does not end the session ([resume](#resume)) |
| `stop-v1` | `sessionStopProtocol` | - | a confirmed Host stop before the VM takes the next session ([ending a session](#ending-a-session-stop-v1)) |
| `stream-observability-v1` | `observabilityProtocol` | `observabilityProtocol` | passive queue and timing snapshots ([stream-observability.md](stream-observability.md)) |
| `input-latency-v1`, `frame-timing-v1` | `inputLatencyProtocol` | `inputLatencyProtocol` | [input latency measurement](#input-latency-measurement-input-latency-v1) |
| `cursor-v1`, `cursor-tracks-v1`, `cursor-echo-v1`, `cursor-compose-v1` | `cursorProtocol`, `cursorTracksProtocol`, `cursorEchoProtocol`, `cursorComposeProtocol` | the same names | [cursor](#cursor-separation-cursor-v1) outside the video |
| `background-video-v1` | `backgroundVideoProtocol` | `backgroundVideoProtocol` | [one picture a second](#background-video-background-video-v1) while the client's view is hidden |
| `gamepad-v1` | `gamepadProtocol` | `gamepadProtocol` | [the client's gamepads](#gamepads-gamepad-v1) as virtual Xbox 360 controllers |
| `relative-mouse-v1`, `relative-mouse-tracks-v1` | `relativeMouseProtocol`, `relativeMouseTracksProtocol` | `relativeMouseProtocol` | [relative mouse](#relative-mouse-relative-mouse-v1) for 마우스 잠금 |
| `pointer-hold-v1` | `pointerHoldProtocol` | `pointerHoldProtocol` | [held pointer](#held-pointer-pointer-hold-v1): 마우스 잠금 with the client's own pointer |
| `text-input-v1` | `textInputProtocol` | `textInputProtocol` | [committed Unicode text](#text-input-text-input-v1) |
| `touch-input-v1` | `touchInputProtocol` | `touchInputProtocol` | [Windows touch contacts](#touch-input-touch-input-v1) |
| `pen-input-v1` | `penInputProtocol` | `penInputProtocol` | [a Windows pen](#pen-input-pen-input-v1) |
| `edge-grab-v1` | `edgeGrabProtocol` | `edgeGrabProtocol` | [edges by finger](#edges-by-finger-edge-grab-v1): the line between two panes and the border of a window, with touch-input-v1 |
| `caret-v1` | `caretProtocol` | `caretProtocol` | [text caret position](#caret-follow-caret-v1) |
| `start-primary-v1` | `startPrimaryProtocol` | - (broker admission only) | a physical PC's [initial viewport](#initial-viewport-epoch-v1) with `'0'` not primary at rest |
| `lock-stream-v1` | `lockStreamProtocol` (broker shows it, with `windowsLocked` while locked) | `lockStreamProtocol` | [Windows' lock screen in the stream](#lock-screen-in-the-stream-lock-stream-v1) |
| `speaker-mute-v1` | `speakerMuteProtocol` | - (the broker adds `speakerMuteProtocol` to a physical PC's `session.start`) | [a physical PC's speakers are silent](#speaker-mute-speaker-mute-v1) while it is streamed |
| `virtual-speaker-v1` | `virtualSpeakerProtocol` | - (in `stream.stats`: `soundDevice`) | [a desktop without a sound device is heard](#virtual-speaker-virtual-speaker-v1) |
| `display-scale-v1`, `display-scale-outputs-v1` | `displayScaleProtocol`, `displayScaleOutputsProtocol` | `displayScaleProtocol`, `displayScale`, `displayScaleOutputsProtocol` | [Windows display scale](#display-scale-display-scale-v1) of the owned output |
| `tiles-v1` | in band | `lt1-` ping nonces | [lossless tiles](#lossless-tiles-tiles-v1) |
| `clipboard-v1`, `clipboard-sync-v1` | `clipboard`, `clipboardSync` | `clipboardProtocol` | [clipboard](#clipboard) channel and automatic sharing |
| `print-v1` | `printProtocol` (or `printUnavailableReason`) | `printProtocol` | [printing](#printing-print-v1) |
| `drive-v1` | `driveProtocol`, `driveFs` (or `driveUnavailableReason`) | `driveProtocol`, `driveFs` | [shared PC folders](#drives-and-usb-devices) |
| `usb-v1`, `usb-tracks-v1` | `usbProtocol` | `usbProtocol` | [USB devices](#drives-and-usb-devices) |

## Display size and resize

### Resizable streams (epoch-v1)

A Host that advertises `dynamicResolution:true`, `resizeProtocol:'epoch-v1'`
and monitor modes can be asked for `resizeProtocol:'epoch-v1'`. The response
uses `transport:'media-epoch-v1'`: header bytes 2-3 carry the epoch, starting
at 0. With `viewportProvisioning:true` (which also needs owned outputs and an
interactive session) the owned output is set to any even size from 320x180 to
3840x2160 (more with stream sizes); without it only an advertised mode is
accepted. The client debounces window, fullscreen and DPI changes (650 ms) and
keeps only its latest wish, with one change in flight.

1. Client: `{type:'stream.resize', requestId, width, height, fps, monitor}`
   for its current single monitor (`all` is refused).
2. The broker allows two requests per second and refuses a second change
   while a provisioning change is in flight. It assigns a `resizeId` and a new
   epoch (1-65535), sends the Host `input.reset` and `stream.resize`, and tells
   the client `stream.resizing` with `timeoutMs` (90 s when provisioning, 15 s
   otherwise). Input is blocked; heartbeat and stop stay available; media of
   the old epoch is dropped. With a Host that advertises
   `resizeAcceptProtocol:'resize-accept-v1'` the broker marks `stream.resize`
   with it and sends `stream.resizing` (with the time left) only when the
   Host answers `stream.resize.accepted` with the same IDs; until then the
   old epoch's media goes on (input stays blocked).
3. Such a Host first checks what refuses the change without changing
   anything: a desktop it cannot change now (a UAC prompt on the secure
   desktop, a lock) or a size the virtual display refuses. It answers those
   with `stream.resize.failed`, `unchanged:true` and the reason
   `desktop_unavailable` or `unsupported_display_mode` before its capture
   stops; anything else it accepts.
4. The Host applies the real display mode, restarts capture and encoder and
   answers with a fresh `stream.info` that echoes the session, request and
   resize IDs, the epoch, the FPS and the exact source and encoded geometry. A
   scaled picture of another source cannot satisfy a resize.
5. The broker forwards new media only from the new epoch's key frame; the
   client restarts its decoder at the new size and keeps mapping input against
   the real source.

The sound goes on over a change of the size as far as the connection carries
it. The Host's capture of the sound stays open: until right before the new
`stream.info` it sends with the old epoch, then the same capture goes on with
the new one, on the new stream's clock and with a new Opus stream and its
numbers from 0, and nothing is captured twice or left out. What is captured
between that `stream.info` and the new epoch's first key frame, the newest
40 ms of it, leaves right behind that key frame. So the first packet a client
gets is rarely number 0, and for the first half second of every stream each
Opus packet can be decoded without the ones before it. Over UDP the old epoch's sound
reaches the client until the new `stream.info`; over the WebSocket the broker
drops it from the Host's acceptance on. A client keeps its player over the
change: it plays what came of the old epoch to its end and goes on with the
new one, as after a short gap. A Host whose capture ends with the picture, or
a client that opens its player anew, only makes the silence longer. No
capability tells them apart. Independent outputs (`tracks-v1`) begin their
sound anew with every topology (silent for about 0.6 seconds).

A rejection before dispatch, and a Host refusal with `unchanged:true` before
its acceptance, reach the client as `stream.resize.failed` with
`unchanged:true` and no `resizeId` (the old decoder continues; after a
Host refusal the broker asks a `keyframe-v1` Host for an IDR, since the
client skipped the pictures that came while it waited). Any other failure
reports `unchanged:false` and ends the session; the Host's display transaction
restores the saved configuration or reports that recovery is needed. A stream
that cannot start at the new size after the display has changed is such a
failure, reported at once. A
superseded request cannot complete its successor; revocation, timeout and
disconnect end a pending change.

### Initial viewport (epoch-v1)

`initialViewportProtocol:'epoch-v1'` with
`initialViewport:{monitor:'0', width, height, fps}` asks the Host to prepare
the output at the window's size before the encoder starts. It needs
`resizeProtocol:'epoch-v1'`, `options.monitor:'0'` and the same `fps`, and is
not combined with tracks (otherwise 400 `invalid_initial_viewport`). The Host
must advertise `initialViewportProtocol:'epoch-v1'` with viewport
provisioning, virtual monitor control and the single owned output `'0'`
(otherwise 409 `initial_viewport_unavailable`). For a physical PC (desktop
kind `pc`, which never uses the console profile) `'0'` must also be the
Windows primary at rest, unless the Host advertises
`startPrimaryProtocol:'start-primary-v1'`: its stream start makes `'0'`
primary itself ([display-manager-v2.md](display-manager-v2.md)), so the layout
at rest does not matter. The broker does not show that capability to clients.
The response and
`session.start` carry the prepared `initialViewport` (with its own request and
resize IDs and epoch 1); the first `stream.info` must echo them. Input waits
for that picture.

### Encoder ceilings (separate-v1)

`viewportEncoderLimitsProtocol:'separate-v1'` is additive to the initial
viewport (400 `invalid_viewport_encoder_limits` without one; 409
`viewport_encoder_limits_unavailable` when the Host does not advertise it).
The Host advertises it only with a single owned output `'0'`; it is not used
with tracks-v1. Resize `width`/`height` then describe the actual Windows
source, while the original `options.maxWidth`/`maxHeight` stay encoding
ceilings. The correlated `stream.info` must show the requested source and FPS
and an even encoded size within the ceilings; the Host checks the same limits
itself. A quality change reconnects and keeps automatic viewport sizing.

### Stream sizes

`stream-size-v1` is optional for single-output viewport streams (an initial
viewport with separate-v1). It removes the fixed encode budget (4,194,304
pixels at 60 fps) and the 2160-row limit: the picture is the source's own size
and is reduced only for what cannot keep up.

**Negotiation.** The Host advertises `streamSizeProtocol:'stream-size-v1'`
together with separate-v1. A client sends `streamSizeProtocol` and
`decoderLimits:{maxWidth, maxHeight, maxPixels, maxPixelRate}` (exactly these
integers: sides 320/180 to 3840, frame 57,600 to 8,294,400 pixels, rate 0 or
1,728,000 to 497,664,000 pixels/s) only with an initial viewport,
separate-v1 and no tracks; anything else is 400 `invalid_stream_size`. Such a
request may use a portrait initial viewport (up to 2160x3840: even sides,
longer side at most 3840, at most 8,294,400 pixels) and a box of two per-side
ceilings up to 3840x3840. The broker grants it (connect response
`streamSizeProtocol`; `session.start` adds the marker and `decoderLimits`) only
for a Host that advertises it; not granting is not a failure, but a request
whose viewport or box needs the grant is 409 `stream_size_unavailable`.

| Client | Host | Broker | Picture |
|---|---|---|---|
| released | any | any | separate-v1 budget, at most 3840x2160 |
| stream-size-v1 | released | any | the same (never granted; portrait refused with 409) |
| stream-size-v1 | stream-size-v1 | released | the same (capability stripped, never asked) |
| stream-size-v1 | stream-size-v1 | stream-size-v1 | source size within the limits below; portrait up to 2160x3840 |

**stream-size-v2.** A Host that also advertises
`streamSizeProtocols:['stream-size-v1','stream-size-v2']` accepts
`streamSizeProtocol:'stream-size-v2'`. Sizes are then bounded only by the
declared decoder limits (sides of at least 16, frames of at least 256 pixels)
and the wire integers, owned outputs by at least 320x180, and the grant also
applies to independent outputs (tracks-v1). A v2 request that cannot be
granted is always 409 `stream_size_unavailable`. `stream.resize` and
`stream.tracks.resize` may carry new `decoderLimits`, and the Host may end the
stream with the additional reasons `frame_layout_unsupported`,
`frame_memory_unavailable`, `frame_memory_insufficient`,
`encoder_format_unsupported` and `unsupported_display_mode`.

**Decoder limits.** The Windows client decodes with the Microsoft H.264 MFT
(no D3D11 hardware decoder). It declares the largest sizes its decoder
interface takes with a pixel rate of 0 (not declared) and checks each planned
stream size against the decoder before asking for it; its throughput is
measured live.
Android declares what `MediaCodecInfo.VideoCapabilities` of the AVC decoder it
creates reports. An engine that cannot say declares the safe default
`{3840,2160,8294400,251658240}`.

**Host.** The picture is the largest scale of the source (aspect kept, even
sides, whole 16x16 macroblocks) within the box, the declared sides, pixels per
frame and pixels per second at the session's fps, and an optional
`settings.json` `videoPixelBudget` administrator cap (unset: no cap). A decoder
without a declared rate starts at the safe budget and goes above it only while
the client's decode reports show headroom. The Host then gives way on measured
overload: two consecutive ~1 s windows in which its capture thread was at least
90 % busy, took less than 92 % of the frames asked for and spent at least 90 %
of a frame interval per encoded frame, or in which the client reported a
decoder busy share of at least 900 per mille or a backlog of at least four
frame intervals (100 ms minimum). A frame it took and found unchanged counts as
taken. The frame rate goes down first, to 30 at the lowest; the scale only
after it. The Host's own overload steps the scale down only where the GPU makes
the whole picture: the CPU shrinks a picture more slowly than it encodes the
whole one, so a desktop without a GPU (a software encoder, or an encoder the CPU
feeds) keeps its size and gives up frames. A step targets 75 % of a frame interval
(conversion and encoding scale with the picture's pixels, capture does not) or
750 per mille busy, between 10 % and 50 % per step, never below a quarter of
the source and at most every 3 s. It steps back up after two calm windows, 2 s
after any change and 10 s after the last step down, as far as the measured
projection allows (70 % / 700 per mille). Each change restarts capture and
encoder in place: a new `stream.info` of the same epoch (same `sessionId`,
`epoch`, source and fps; new `width`/`height`), then an IDR. What a session
learned carries over its resize restarts. `stream.info` and `stream.stats` of
a granted session add `encodeScale` (picture width per source width, per
mille) and `encodeLimit` (`none`, `decoder_size`, `decoder_rate`,
`decoder_load`, `host_cpu`, `admin_cap`).

**Wire.** Client -> relay -> Host
`{"type":"stream.decoder","busy":N,"backlogMs":M}` once per statistics tick
(exactly these fields; `busy` -1..1000 per mille, -1 not measured;
`backlogMs` 0..60000; the relay adds `sessionId`, forwards at most one per
400 ms and ends an ungranted or malformed one with `invalid_input`). The relay
checks every granted picture against the declared limits (initial and resize
metadata fail the change; a mid-epoch picture larger than its source, the box
or the limits drops the Host) and accepts portrait resizes only in a granted
session. The client restarts only its decoder at the new size (input capture
is kept) and drops video until the IDR.

**Owned outputs.** The native display provider (libvirtualdisplay) creates
temporary displays of the requested size and makes it the preferred target
mode with identity rotation, so a portrait size is a native mode, not a
rotated landscape one. The Host's validators share one rule
(`owned_output_size.hpp`) and the EDID physical size follows the orientation.
Lossless tiles accept portrait frames under the same rule (at most 2040
tiles).

### Virtual output count

`POST /api/v1/desktops/:id/display` with `{count:1|2}` starts one bounded
operation (202); the user polls
`GET /api/v1/desktops/:id/display/operations/:operationId` with the same
account. A concurrent controller, power action or display operation prevents
it. The Host receives `host.display.configure {operationId, nonce, count}`,
changes only its owned outputs and answers `host.display.result` with a fresh
topology. A replaced Host, a revoked assignment, a wrong nonce or a timeout
cannot complete it. This changes the active outputs; choosing `monitor:'all'`
only selects what is viewed.

## Independent outputs (tracks-v1)

모든 모니터 사용 with two local monitors streams each owned output as its own
video track to its own local monitor, instead of one wide composite
(`native/windows_video/track_media.hpp`, `server/src/track-media.mjs`).

**Negotiation.** The connect body asks with `mediaProtocol:'tracks-v1'` and
`tracks:[{id, width, height, x, y}]` plus the stream `options`; it cannot be
combined with `resizeProtocol` or an initial viewport. Track sizes are even,
320-3840 by 180-2160, within `maxWidth`/`maxHeight`, at most 8,294,400 pixels
together (stream-size-v2 lifts these bounds), placed without overlap within
±32,768. Two tracks need `options.monitor:'all'`; a single track names its
actual id. Malformed requests are 400 `invalid_media_protocol` /
`invalid_track_request`. The Host must advertise fresh
`videoTrackProtocol:'tracks-v1'`, `trackViewportProvisioning:true`, readiness
and every requested monitor (otherwise 409 `track_streaming_unavailable`). A
Host with the console profile additionally needs
`streamProfileTracksProtocol:'group-v1'`, which the client then requests. The
response uses `transport:'media-tracks-v1'` and echoes the tracks. The
tracks keep a fixed total rate, or with `bitrate-adaptive-tracks-v1` (a Host
advertising it, shown to the client as `bitrateTracksProtocol`) the automatic
rate of [adaptive-bitrate.md](adaptive-bitrate.md#independent-outputs-bitrate-adaptive-tracks-v1)
(`bitrateMode:'auto'` is 400 `invalid_stream_options` otherwise); input latency, text, touch, caret and UDP media are
not granted, and cursor, display scale, relative mouse, Opus audio and resume
need their tracks markers.

**Session.** One assigned user session authorises every track. `session.start`
carries `mediaProtocol`, topology epoch 1, each track with epoch 1 and
`tunnelUrl` (`/api/v1/hosts/sessions/:id/tracks`). The Host service opens that
WSS with its Host token before it starts the interactive worker; the socket
must match the current registered Host, client and assignment. A fault on it
ends the media session, never the Host's control channel. Old sockets and
session IDs cannot reach a successor whose epochs restart at 1.

**TVT1 messages.** A 28-byte little-endian header, never confused with the
12-byte media header:

| Bytes | Meaning |
|---|---|
| 0-3 | ASCII `TVT1` |
| 4 | kind: 1 = H.264 Annex B video, 2 = shared audio, 3 = cursor record (cursor-tracks-v1) |
| 5 | video: bit 0 key frame; other bits and audio zero |
| 6 | video connector id 0/1; audio and cursor 255 |
| 7 | zero |
| 8-11 | nonzero uint32 topology epoch |
| 12-15 | nonzero uint32 video track epoch; audio and cursor zero |
| 16-23 | presentation microseconds, 0 to 2^53 - 1 |
| 24-27 | payload length, exactly the remaining bytes |

A message is at most 4 MiB. PCM payloads are whole 4-byte frames (Opus
payloads with audio-opus-tracks-v1: sequence and packet, any length).

**Metadata.** The Host sends `stream.tracks.info` with `sessionId`, `codec`
`h264`, `topologyEpoch`, the exact `fpsTarget`, the total `bitrateTarget`,
`audio` and `tracks:[{id, epoch, width, height, sourceWidth, sourceHeight,
left, top, primary, bitrateTarget}]`, after a resize also `requestId` and
`resizeId`. Each source size must equal its requested viewport (scaling a
different source is not an applied resize), the actual positions keep the
requested relative placement through one common translation, track bitrates
add up to the total within the budget, and at most one owned output is
primary (a preserved console output may be the Windows primary). New topology
metadata resets every decoder and key-frame state; identical metadata is
idempotent. `audio.available` is true for every stream that asked for sound and
whose capture runs, also while Windows has no sound device: the relay and the
client take no audio message of a stream whose metadata says false, and a device
may come during the stream.

**Media and readiness.** Each video track starts with a key frame carrying
SPS, PPS and IDR NAL units; per-track and audio PTS increase; old topology or
track epochs are dropped, future ones are rejected. The relay unlocks input
and audio only after every configured track's key frame and the client's
`stream.tracks.ready {topologyEpoch, tracks:[{id, epoch}]}`, which the client
sends only after its decoders produced real frames for every output.
Preparation may take 90 s and client readiness 15 s; after that each video
output must deliver a new packet within 10 s (audio or the other output cannot
hide a stalled one). Pointer input carries `topologyEpoch`, `track` and the
track `epoch` with normalised x/y; keys carry `topologyEpoch`. The Host's
track socket is bounded at 1000 messages and 32 MiB per second and 8 KiB per
text message.

**Resize.** The client sends `stream.tracks.resize {requestId,
topologyEpoch, tracks:[{id, width, height, x, y}], fps}` with the current
topology epoch, at most one per 500 ms. The broker rejects stale requests
before dispatch (`stream.tracks.resize.failed`, `unchanged:true`), resets
input, announces `stream.tracks.resizing` with a new `resizeId` and topology
epoch, and advances the epoch of each track whose size or FPS changes. The
Host stops the source, applies all owned modes in one Windows transaction,
verifies the result and answers with correlated `stream.tracks.info` and fresh
key frames on every track. A failure after dispatch
(`stream.tracks.resize.failed`) ends the session with `unchanged:false`; in a
`group-v1` session the Host may instead report `stream.tracks.resize.restored`, after
which the previous sizes come back under the new topology epoch with fresh
metadata and key frames. Track statistics arrive as
`stream.tracks.stats {topologyEpoch, measuredMs, tracks:[{id, epoch,
capturedFps, encodedFps, bitrateKbps}]}`.

## Adaptive bitrate

A Host advertises `{bitrateProtocol:'bitrate-adaptive-v1', maxBitrate}`
(see [adaptive-bitrate.md](adaptive-bitrate.md)). Only for such a Host does
the broker accept `options.bitrateMode:'auto'|'fixed'` and a fixed `bitrate`
up to `maxBitrate` (otherwise: 400 `invalid_stream_options` above 20 Mbps, 409
`stream_bitrate_unavailable` for auto). In auto mode `options.bitrate` is the
ceiling, the response adds `bitrateProtocol`, and `session.start` carries
`bitrate` = min(20 Mbps, ceiling), `bitrateMode:'auto'` and `bitrateMax`.
That session's client sends
`{type:'stream.feedback', epoch, frames:[[pts, arrivalUs], ...], bytes,
intervalUs}` (at most 64 frames) every 100 ms; the relay forwards it with
`sessionId` and its own unsent bytes toward the client (`relayQueuedBytes`).
The Host's controller passes the new rate to its worker over the private pipe,
never during a resize. `stream.stats` then adds `bitrateTarget`,
`bitrateMode`, `bitrateMax`, `networkDelayMs` and `deliveredKbps`.
Independent outputs keep a fixed rate.

## UDP media (udp-media-v1)

Only when the broker runs its UDP relay (`MULTITAP_UDP_PORT`), for a
single-output session whose Host advertises `udpMediaProtocol:'udp-media-v1'`
and whose client asked for it. Each leg (client and Host) receives over its
own channel `{type:'udp.grant', protocol, relays, id, ticket, expiresAt,
keys?}`; the ticket is that leg's secret and proves its bind at the UDP relay.
The legs exchange X25519 public keys with `{type:'udp.key', protocol,
publicKey}`, which the broker passes on unread, and only for desktops the
server sends over UDP: all of them by the switch under Server access, or those
`MULTITAP_UDP_MEDIA` names (`on`, or a list of desktop IDs). Media datagrams are
then sealed with AES-256-GCM under the agreed keys. The broker relays the
keys, so this protects each session but is not end-to-end against the
broker. Framing, fragmentation, NACK and key-frame recovery are in
`native/windows_video/udp_media.hpp` (keys in `udp_media_crypto.hpp`). Anything
uncertain keeps or puts the session back on WSS; UDP is never a reason to
refuse or end a session.

A client's leg binds at the relay and pings the Host's leg 25 times, 200 ms
apart. Three answers show that the path carries datagrams both ways, and the
client then sends its `udp.key`; the rest of the burst runs beside the media
and fills the diagnostics (round trip, loss). Where only one or two answers
come back, the key goes out when the burst ends. The Host moves video to UDP
only after the client's first sealed FEEDBACK and from a key frame.

A client that comes back to its session (session-resume-v1) may do so over
another network, a phone that left Wi-Fi for one, and the relay knows a leg
only by the address it bound from. So the broker sends the client its
`udp.grant` once more after each resume (udp-rebind-v1): the same leg `id`, a
new `ticket`, the relay list as it is now. A client that has the leg looks
the relay's names up again (another network may give the server another
address) and sends a bind proof made with the new ticket every 200 ms, for up
to 10 s, until the relay answers it with that ticket's ack; the relay then
takes the leg from there and refuses the address it had. The new ticket works
once and for 30 s, like the first. The keys, the sequences and the Host's leg
stay, and the Host hears nothing of it. Until the proof comes the binding is
as it was, so a client that ignores a second grant, as clients before the
Windows app 1.1.103 and the Android app 1.1.68 do, loses nothing. When the
address did change, the broker asks the Host for a key frame: the one the
resume asked for went to the address the client had left. This holds after a
restart of the server too (restart-resume-v1), which carries no ticket over.
`udpRebindProtocol` beside each resume token says that the broker does this. An
Android app whose network goes takes up its session over the next one only
then, or without UDP; otherwise it connects again, and gets its UDP with that.
A leg whose key never went out has nothing to keep, and where the network
before let no UDP through it is over: the client starts a new one with the
second grant, which binds a leg that never was as the first would have.

A leg asks for only a few seconds, and what kept it from the other one may be
over a moment later. So while no `udp.key` of the client has passed, the
broker grants both legs anew (udp-again-v1), with new leg `id`s and new
tickets: first when the tickets before are over (30 s), then after twice as
long each time, without an end. Where no UDP passes that is ten grants in
eight hours, each two messages and at most some 25 datagrams of 41 bytes a
side. Nothing is granted while a side is away, and a resume starts the wait
anew. A restart of the server carries over whether a key had passed. Where no
key can come there is one grant only: at a fixed bitrate, and on a desktop
the server does not send over UDP. The relay forgets the legs before: the Host
starts a new leg with every grant, and the client with one for another leg
`id`, whatever its own had sent. A client that ignores a second grant stays on
WSS as it was. `udpProbe` in the stream statistics tells how it went: a
session with 4 (no answer from the relay) or 5 (none from the Host) and then 1
got its UDP from a later grant.

Sound on UDP is not asked for again. Where `stream.info` says the sound is
Opus, the Host sends each sound message (one datagram) again, unchanged and
under its own message ID, right before each of the next two. A client plays
a packet number once and drops one it already had, so a lost packet arrives
as its repeat one packet late and in order. PCM sound is sent once.

Lost video is repaired without asking where that works (parity-v1). A client
that takes parity says so once a second (ABILITIES, kind 8: bits, bit 0 =
parity; then the count of lost fragments parity has repaired for it). To such
a client the Host may send, right behind a video message, parity datagrams
(PARITY, kind 7): a message of `count` fragments has ceil(count / 16) of
them, at most 16, and parity `slot` is the XOR of the fragments whose index
is `slot` modulo that number, each padded with zeros to a full payload. The
datagram carries the message's class and ID, the slot, the fragment count
and the size of the last fragment. A client rebuilds the one missing
fragment of a class from its parity and the others; two missing of one class
are asked for with NACK as before. The Host sends parity only where it
works: a NACK starts a trial of 10 s (one a minute at most), and parity stays
on for a minute after each report that it repaired a loss. It stops at once,
for 15 s, when the client gives a frame up (KEYFRAME or LOSS), when the rate
controller lowers the target by more than 3 %, or when more than 4 % of the
datagrams of a second did not arrive: those are a full queue or a blackout,
where parity is only load. A Host or client that does not know these kinds
ignores them, and a Host never sends parity to a client that did not ask.

How long a client waits before a NACK is its own choice (quick-nack-v1). Every
datagram carries the sealer's sequence, one per datagram and a new one for a
repair, so a client sees which sequences were skipped and which of those came
after all, and how late. Until 500 datagrams have come in order it waits a
quarter of the round trip, at least 10 ms. After that it waits half again the
longest lateness it saw in the last 15 to 30 s and a millisecond, at least
2 ms and never longer than the first rule. The Android client takes parity
and asks for a key frame again sooner after a loss (three round trips and
60 ms, then a quarter second, then every half second), but sends no LOSS.

A Host's pacer lets a picture's datagrams leave at once (three times the target
for 6 ms: 135 KB at 60 Mbps), but the wire takes them a clump at a time: at
most 40 datagrams back to back, the next ones half a millisecond later. A PC
sends as fast as its network card goes, and where the path steps down to a
slower link a longer burst overflows that device's queue: of the pictures of
more than 160 datagrams, 17 to 19 % was lost between a 2.5 Gbps Host and the
relay, and nothing of those of up to 100. Its socket's send buffer
is 1 MB. With the 64 KB Windows gives by default, the socket refused the end
of such a burst whenever the network card was not taken at once, and those
datagrams were lost on that PC with their sequences used. What a Host's socket
still refuses is counted: `udpSendRefused` in `stream.stats`, and hostAction
271 stage 4 in the Host's records (`error` how many since the last such row,
at most one every 10 s, `cause` the socket error).

A Host leaves UDP for WebSocket when no newer video was made whole for a
second (hostAction 271 stage 2, `error` 3; `cause` 1 no report came, 2 reports
came but what was sent did not arrive, 3 it arrived but no picture was made
whole, and then the Host first asks for a key frame on UDP twice, stage 3).
It tries UDP again after 30 s, and after each further departure twice as long,
five minutes at most; ten minutes on UDP bring that back to 30 s.
A pause of the client's network is not that. The client reports on UDP every
100 ms, and with `stream.feedback` every 100 ms while media arrives: once both
are unheard for 0.3 s the Host takes no such verdict. When a UDP report is
heard again the video gets a second from then, once per silence; when only
`stream.feedback` is heard again, UDP has half a second to follow before the
verdict stands. UDP that carries nothing either way under a client whose
network works is quiet on both as well, since nothing arrives to report. The
client's `ping` tells the two apart: it is sent every second whatever
arrives, and a network that is away sends none. A ping heard a second or more
after the last UDP report gives UDP the same half second, then the verdict
stands, so such a stream is on WebSocket 1.5 to 2.5 s after UDP died. A ping
heard sooner than that may have been written before the pause. The Host's records: stage 3 `error` 3 `cause` 1 once for a
pause that has lasted a second, and stage 3 `error` 9 when a pause of 0.7 s
or more ended with a UDP report, `cause` the milliseconds without one.

Nor are reports that only come late (`return-late-v1`,
`udp_return_late.hpp`). The way to the client can work while everything the
client sends reaches the Host seconds late. The client writes a report every
100 ms with its count of what arrived, so the Host learns it when they come: at
least 90 % of the datagrams sent during a silence of 0.5 s or more arrived, and
the count grew in at least two of five reports (a network that held both ways
gives reports that stand still). For ten minutes after that a silence on UDP
alone, or one the client's ping is heard in, gets four seconds instead of half
a second before the verdict stands; a departure with that patience used up
ends the memory. If media had already left for the silence so judged, it goes
back to UDP with the next key frame instead of after the backoff, at most once
in ten minutes. The Host's records: stage 3 `error` 11 when a silence of 0.7 s
or more was held through by this rule, `cause` its milliseconds, and stage 1
`error` 11 for such a return, `cause` the milliseconds media was away.

Such a pause says how long nothing was heard, not where it was held. The Host
reads the counters of the network card that leads to the relay every 200 ms
while its UDP leg runs, and writes them for a pause that ended (hostAction 284,
`card_watch.hpp`, one row every 10 s a leg at most). The counts are of the time
inside the pause only (`expected` ms):

| Field | Meaning |
| --- | --- |
| `items`, `kib` | packets and KiB the card received |
| `stale`, `format` | packets and KiB it sent |
| `missingOwned`, `missing` | datagrams this stream read, and handed to Windows |
| `dropped` | packets the card discarded or counted as errors |
| `cause` | the card's type (6 Ethernet, 71 wireless, 131 and 53 a tunnel) |

Packets that went on arriving at the card while the stream read none were held
between the two, on that PC (a firewall, a security program). A card that sent
the stream's datagrams and received next to nothing points beyond it. A card
that did not send what it was given points at that PC's sending side, and
hundreds of megabits that are not this stream's at a full link.

The Host's UDP leg sends from its own thread, every millisecond or so while
media is on UDP. With nothing to send it sleeps, 5 ms at a time at most and
never past its next TAIL or verdict; new media, a datagram and a change of
the path wake it at once. Two rounds 0.5 s or more apart are recorded as
stage 3 `error` 10 (host-held-v1), at most one row every 10 s: `cause` holds
the gap in milliseconds in its low 16 bits (65535 at most) and above them how
much of it the thread did not spend waiting for its timer, its socket or new
media. All of the gap: the leg was held inside its own work. None of it: its
thread was not woken.

### Direct UDP (udp-direct-v1)

This is a bounded IPv4 hole-punching extension to the existing encrypted UDP
socket, not a general ICE/WebRTC implementation. It requires the existing UDP
relay grant and successful bind. It applies to ordinary single-output,
automatic-bitrate streams on Windows and Android; independent-output tracks
and fixed-bitrate streams retain their existing WSS path. Older peers never
receive the direct marker. Clipboard, files and device redirection stay on
their existing authenticated broker channels.

- A Host advertises `udpDirectHostProtocol:'udp-direct-v1'`. A supporting broker
  translates it to the visible `udpDirectProtocol` capability; old brokers that
  merely forward unknown Host fields cannot trigger a new connect field. The
  client requests it only after seeing the broker's marker. With encrypted UDP the grant
  gains `directProtocol:'udp-direct-v1'` and optional `stun:[{host,port}]`.
- The broker sends `{type:'udp.peer',protocol:'udp-direct-v1',sessionId,
  candidates:[{address,port}]}` containing only the opposite leg of this live
  session. It combines the bound UDP source, one RFC1918 candidate from
  `udp.local`, and one public `udp.local` with `candidateType:'srflx'`.
  Replaced leg IDs and retired sessions cannot offer candidates.
- Public discovery uses RFC 8489 Binding on the same socket. The default is
  `stun.cloudflare.com:3478`; `MULTITAP_STUN_SERVERS=off` disables it, or supply
  at most two `host:port` entries. STUN sees the socket's public address and a
  random transaction, without login tokens, keys or media. An exact source,
  transaction and bounded response parser are required. STUN is only a hint.
- Both peers send 53-byte proofs: `TVD`, version byte 1, kind 1 (ping) or 2
  (pong), 16 random nonce bytes, then HMAC-SHA256 of the preceding 21 bytes.
  Each direction's proof key is HMAC-SHA256(media direction key,
  `multitap-udp-direct-v1`). Only a fresh reply to that source's outstanding
  challenge selects it; an incoming authenticated ping alone does not.
  There are at most five peer candidates, 250 ms probes, 1.5 s proof freshness
  and 32 ping replies per second. Relay proofs use the existing DATA wrapper.
  Freshness without a wire change: an address learned from a
  ping takes at most two of the five slots, leaves after 3 s without a
  fresh reply to our challenge (or 10 s of silence after one), and a broker
  candidate displaces it; a ping whose nonce was already seen from another
  address (64 recent nonces, 10 s) is a replay and is neither answered nor
  learned. No peer is probed at 0.0.0.0/8, multicast, 240/4 or broadcast,
  nor at loopback unless the relay itself is loopback.
- A fresh direct path is selected if its RTT is no more than 2 ms above a
  fresh relay proof. Media keeps its existing AES-GCM, replay protection,
  fragmentation, repair and IDR recovery. Expired direct proof immediately
  selects the relay on the next send. If proofs work but media stalls with a
  healthy broker/relay, the Host backs off direct for 30 s and requests an IDR
  through UDP relay before the existing WSS fallback. Broker feedback older
  than 2 s disables direct media/input; losing the control channel pauses
  fast input. Existing session/permission revocation remains authoritative.
- Basic keys, absolute/negotiated relative mouse and input reset can travel
  directly. Their encrypted plaintext is byte `0x30`, sequence (BE uint32),
  epoch (BE uint16), UTF-8 JSON length (BE uint16), then at most 1,158 JSON
  bytes. The same event always has a reliable WSS copy:
  `{type:'input.direct',protocol:'udp-direct-v1',sequence,epoch,input}`.
  The broker validates the original input and adds the exact session ID for
  the Host. A bounded Host dispatcher deduplicates both copies and never
  skips a sequence using UDP alone. WSS can advance past denied/lost input.
  Text/touch and larger messages stay on WSS. WSS-only `input.fence` barriers
  preserve ordering around mode/resize controls; focus reset, stop and worker
  retirement discard old queued input. Resize also holds direct input until
  the next actual media epoch. No new input or redirection permission is added.
- `udpDirectPath` reports the last decrypted UDP source (1 relay, 2 direct),
  gated by the actual active video path in the UI. `udpDirectRttMs` and
  `udpRelayRttMs` are proof RTTs. The existing application RTT is still WSS
  RTT. Early real worker timing reports may wait at the broker for their WSS
  sample registration (64 reports, 2 s); no synthetic injection is reported.

The broker is trusted for session authorization and public-key exchange; this
does not provide end-to-end authentication against a malicious broker. No
UPnP, port forwarding, router setting or firewall/security-policy change is
made on the endpoints. Symmetric NAT and restricted networks may use relay.

## Resume

A short loss of the client's or the Host's transport does not end a granted
stream that already shows pictures (`server/src/session-resume.mjs`).

- `session-resume-v1` (client <-> broker): the desktop list shows
  `sessionResumeProtocol` for a Host with keyframe-v1; a client sends it back
  in the connect body and the grant adds `resumeGraceMs` (35 s from server
  1.2.116: the broker keeps the session for 15 s once it has noticed the loss,
  and a path that breaks without a word is noticed only with the second
  heartbeat after it, up to 20 s later; before, 15 s). Each attach
  gives the client `{type:'session.resume.token', token, graceMs}`. A socket
  that ends without a close frame (or by a transport error, the heartbeat or
  the send bound) leaves the session waiting; the client returns by opening
  the same session URL with its Bearer token and `X-Multitap-Resume: <token>`
  and receives `{type:'session.resumed', token, graceMs}`. Tokens are bound to
  the account, the desktop and the session; only their hash is kept. A close
  frame is a deliberate end.
- `resume-retry-v1` (server 1.2.80): a token is spent once the next one is
  known to have arrived: the broker sends a WebSocket ping behind it, and the
  pong names what was sent before it. (What the client says proves nothing:
  it speaks before it has heard.) An answer lost on the way (the path failed
  again) leaves the session waiting, and the same token is taken again. A
  late copy of a spent token is refused and changes nothing; before, it ended
  the session, as any second use did. `retry: true` beside the token tells
  the client so: it then waits at most 4 s for the answer once the connection
  stands (it waited 12), and replaces a new socket that brings nothing for
  4 s, for as long as the window lasts. The same proof decides what a resume
  sends again: the cursor shapes and the last cursor state, and the
  `stream.info` of a picture size that changed within the epoch
  ([stream sizes](#stream-sizes)), until a pong says they arrived (asked for
  with every shown shape and by the heartbeat). A state goes again without
  its position, and the client keeps records that come before the key frame
  of their decoder until it is there. A udp-tracks-v1 grant is given anew with
  every resume, and the client's leg of a udp-media-v1 stream gets a new
  ticket ([UDP media](#udp-media-udp-media-v1), udp-rebind-v1).
- `host-resume-v1`: a Host that keeps its worker through a lost channel
  advertises `hostResumeProtocol`; its first message on the new channel is
  `{type:'host.session.resume', sessions:[id]}`, answered with
  `host.session.resumed` or `session.stop`. The grace is 30 s; meanwhile the
  client hears `session.resuming` and then `session.resumed`. A stream that
  ended on the Host while the channel was away (its `stream.unavailable`
  reached nobody, or its start was refused as the channel went) is not taken
  up: the Host answers `host.session.resumed` with that same
  `stream.unavailable` and waits for the `session.stop` (held-end-v1, Host
  1.1.96; hostAction 300). Earlier Hosts went on, and the client kept a still
  picture.
- `tracks-resume-v1`: for independent outputs, only from a Host that
  advertises `trackResumeProtocol`. Its track socket accepts
  `{type:'stream.keyframe', sessionId}` (an IDR on every output, and after
  them the cursor again, its shape and its state: Host 1.1.87), and a lost
  track socket is dialled again. A cursor state that names a shape the broker
  never saw is passed on: the shape went with the lost socket, the client shows
  its ordinary arrow until the next one, and the stream goes on. A send queue that stays full (128 packets or
  8 MiB: the path stalled) counts as a lost socket (Host 1.1.32; hostAction
  262), where it used to end the stream as `worker_failed`. A track socket
  that the broker closes with status 1000 is the broker's stop: its
  `session.stop` travels on the Host channel and may arrive after the close.
  The Host waits up to 3 s for it, drops the media meanwhile and reports no
  failure (peer-stop-v1, Host 1.1.96).
- Any resume restarts the picture at an IDR; the display is not prepared
  again. Resizes in flight and streams without a first picture still end.
- `restart-resume-v1` (`server/src/session-carry.mjs`, server only): a broker
  that is told to stop (an update, the console's restart, `SIGTERM`) writes
  the streams that can go on to `restart-sessions.json` in its data folder and
  ends their client and Host sockets without a close frame. Both peers take
  that for a short loss and come back as above. The next broker reads the file
  once, deletes it before it uses it, ignores one that is older than 60 s, and
  starts with those sessions: both sides away, the client with what is left of
  its grace since the stop (a start that took longer takes up nothing), and
  the UDP relay bound to the two addresses each stream had. The stopping
  broker answers an upgrade it still reads with 503, and ends requests that
  are still running (downloads) after 5 s. Every
  check of a resume applies, against the accounts and assignments as they are
  then. The file holds hashes and negotiated settings, never a token or a
  ticket. Not carried, and ended with `server_stopping` (1012) as before: a
  ticket or a stream without a first picture, a picture size being changed,
  two screens, a sign-in stream, a peer without session-resume-v1 or
  host-resume-v1, a session with a side channel whose peers cannot pair again
  (channel-resume-v1), and a session with a field the list does not know.
- `channel-resume-v1` (`server/src/channel-resume.mjs`): the side channels
  (clipboard, print-v1, drive-v1, usb-v1) of a resumed stream pair again in
  the same session. A Host that redials advertises
  `hostChannelResumeProtocol`; a client that redials sends
  `X-Multitap-Channel-Resume: channel-resume-v1` on its session socket. Where
  both did and the session resumes, the client reads `channelResumeProtocol`
  in `session.resume.token` / `session.resumed` and the Host in
  `session.start`. Then: while the client or the Host is away the pairs end
  with `<channel>_stream_away` and a dial is answered 503 (not 401); the Host
  hears `{type:'session.channels', sessionId, state:'away'|'back'}` when the
  client leaves and returns (a returning Host before its
  `host.session.resumed`); a pair that ended for a transport reason
  (`_transport_closed`, `_pair_timeout`, `_stream_away`, `_timeout`) may be
  dialled again and passes every check of a first pair (the same session and
  tokens, the stored permissions of that moment); any other end, or a
  permission taken away while the channel had no pair, is final for the
  session; a new dial of a role the broker still holds replaces that pair; new
  pairs are bounded per channel and session (6 per minute while the stream
  stays; the count starts over when it goes away). Nothing of an
  ended pair is kept by the broker or the Host: the client offers its folders
  and USB devices again on the new pair. For print, drive and USB both peers
  try three times (after 1, 2 and 4 s), spend nothing while the stream is away
  and get one fresh set when it continues or after a pair that worked (the
  Host: one that lived 60 s). The clipboard is dialled for as long as the
  session lives ([clipboard-redial-v1](#channel)). Every other mix of peers
  keeps the earlier behaviour: an ended print, drive or USB pair stays ended
  for the session.

## Background video (background-video-v1)

While the client's picture cannot be seen (the Android app in the background
or with the screen off, the Windows app minimised) every frame would still be
captured, encoded, sent and decoded: on 2026-11-14 an Android app three
minutes in the background received 14-17 Mbps at 60 fps. With this grant the
client tells the Host, and the Host sends what an idle screen sends.

**Negotiation.** The Host advertises
`backgroundVideoProtocol:'background-video-v1'`; a client asks with the same
connect field only where the desktop list shows it (a released broker rejects
the field and strips the marker). The broker grants it for an ordinary stream
session (never independent outputs) and adds it to the response and to
`session.start`. A malformed field is 400 `invalid_background_video`.

**Request.** `{"type":"stream.background","on":true|false}`, exactly these
fields; forwarded as `{type:'stream.background', sessionId, on}` only in a
granted session (otherwise the session ends with `invalid_input`). `on:true`:
the view is hidden; `on:false`: it is shown again.

**Host.** While hidden, the worker's capture loop captures and encodes one
tick every 1.1 s (`BackgroundPace` in `background_video.hpp`); the other ticks
only wait 50 ms. (Every second exactly fell a few milliseconds short of the
still picture's one-second refresh, so pictures came two seconds apart and the
service noted a Host that had stopped: Host 1.1.83.) The encoder, its rate and the stream are unchanged, so every
watchdog sees what it sees for an idle screen (at least a picture a second,
`stream.stats` each second). Sound, input, the cursor channel and the side
channels go on. `on:false` takes effect at the next tick with an IDR. The
request is kept across a restart of the same session (a resize) and dropped
with the session.

**Client.** Android sends `on:true` when the app is hidden or paused and
`on:false` when it is visible again (also while merely inactive, e.g. under
the notification shade); the Windows app likewise when minimised and
restored. A session that ever hid sends where it stands again at its first
picture (a hide before the socket opened was never sent), after its socket was
replaced (session-resume-v1) and when the Host is back after a hold (the
broker drops what the client sends meanwhile), since the last request may have
been lost.

## Gamepads (gamepad-v1)

The gamepads of the client's PC or phone drive the desktop as Xbox 360
controllers, the way Moonlight and Sunshine do it, but without a new driver on
the Host: it plugs in a virtual wired Xbox 360 controller (045E:028E) per pad
through the pinned usbip-win2 controller it already ships, and Windows' own
Xbox controller driver takes it, so every XInput game sees an ordinary
controller (`apps/windows_host/src/gamepad_device.hpp`).

**Negotiation.** The Host advertises `gamepadProtocol:'gamepad-v1'` where the
USB controller can be used (a workstation Windows with the pinned package); a
client asks with the same connect field only where the desktop list shows it.
The broker grants it for an ordinary stream session (never independent
outputs) and adds it to the response and to `session.start`. A malformed
field is 400 `invalid_gamepad_protocol`.

**Client to Host.** `{"type":"gamepad.state","pad":0..3,"buttons","lt","rt",
"lx","ly","rx","ry"}`: one pad's whole state in XInput's ranges and button
bits (`buttons` 0..0xFFFF without 0x0800, triggers 0..255, sticks
-32768..32767), and `{"type":"gamepad.remove","pad"}`. Exactly these fields;
forwarded with `sessionId` only in a granted session (otherwise the session
ends with `invalid_input`). A resize does not hold them: a dropped release
would leave a button pressed. The client sends a state only when it changed;
the first state of a pad (also a neutral one) plugs it in; while its view is
not focused or in front, every pad is sent neutral once, and its state again
when it is.

**When the stream takes pads.** The client sends pad messages only from the
stream's first picture (the Host takes pads once its session runs), never
while its socket is replaced or while the Host is away (the broker drops what
comes then). At the first picture, after a replaced socket and when the Host
is back (`session.resumed` after `session.resuming`) it sends every pad's
state again, and every removal the session could not take: a pad that is
idle sends nothing by itself, so without this a pad connected before the
connection appeared only on its first press, and a release lost in a gap
left a button held. Android also sends a neutral state for a controller
already connected when the session starts or connected during it.

**While a side is away.** `input.reset` does not reach the Host's virtual
pads (its own devices, not the worker's input). The broker keeps the pads a
client gave a state for and sends a neutral `gamepad.state` for each after the
`input.reset` of a client that went away or whose socket was replaced; the
Host sets its pads neutral itself while its own channel or the client is away
(both without unplugging them).

**Host to client.** `{"type":"gamepad.rumble","sessionId","pad","low",
"high"}` (each motor 0..255) when the VM's game changes it; the relay passes it
to the client without the `sessionId`, and drops a Host that sends it
ungranted. The client sets the local pad's motors (Android: the controller's
one vibrator at the stronger of the two, held until the next level). A rumble
changed while a side was away would never come again (only changes are sent):
the broker keeps each pad's latest level and sends it to a client that resumes
while the Host is there, and the Host sends its pads' latest levels again once
both sides are back. A client stops the motors while a resume runs. Only the
view in front drives the motors: an inactive view keeps the Host's level and
applies it when it is active again, and a view stops only the motors it set
(the PC's pads are shared by every session window).

**Host.** The service owns the pads (no worker is involved): plugging in and
unplugging run in order on one thread, coalesced per pad (a client that plugs
and unplugs without end queues at most four jobs), a state never waits for
them, a pad that could not be plugged in is not tried again in that session
(a removal does not change that), and every pad goes when the session ends.
Pad messages are ordered against the session's start and end, so a state that
races the end never plugs a pad in again. The controller is the device as it describes
itself (four vendor interfaces, the 20-byte input report on 0x81, the 8-byte
rumble report on 0x01; the facts were cross-checked with VIIPER's
device/xbox360, GPL-3.0, no code used), with Multitap's own strings. A read of
0x81 is answered with the newest state, or waits for the next; the driver's
capability request (C1 01 0100) is answered; other vendor requests stall
(Windows' driver asks C0 01 three times and works without it). Records:
hostAction 250 stages 36-38.

**Clients.** Windows: XInput (`xinput1_4`, loaded at run time), the connected
slots every 4 ms on a high-resolution timer and an absent slot once a second
(`windows/runner/gamepad_input.h`); a button, a trigger past XInput's
threshold or a stick outside its dead zone counts as input for the idle
sign-out, as a key or the mouse. Android: the key and motion events of a game
controller (sticks, or the gamepad A button: a TV remote or a keyboard that
Android also lists as a gamepad keeps steering the app), taken while a
granted session runs so B is not Back; an analog trigger is its axis (L2/R2
keys count only without one); when the window loses focus every pad is
released (`AndroidGamepad.kt`). Both: `lib/data/session_gamepads.dart`. The
Windows app reads only XInput pads: a pad in DirectInput mode (an 8BitDo
switched to D, for one) or a PlayStation controller is not seen there. Android
16 gives an app only the press of a Back key and makes its release the app's
Back, unless the activity asks for both (`enableOnBackInvokedCallback="false"`,
app 1.1.79): before, a controller button that is Android's Back and a mouse's
side button asked there to disconnect.

**Records.** Each `streamStats` row of a client carries `gamepad` (granted)
and, in a granted session, `gamepadPads` (pads the Host was asked to hold at
the window's end), `gamepadStates` (states sent), `gamepadRefused` (states the
session could not take: not connected yet, resuming) and `gamepadRumbles`
(rumbles received) in that window (`GamepadTally` in `lib/data/gamepad.dart`;
counts only, never a button, an axis or a controller's name). A granted
session with no state sent means no pad was read on that device. Brokers
before 1.1.12 drop these fields and keep the row.

## Ending a session (stop-v1)

With `sessionStopProtocol:'stop-v1'` the broker keeps a stop record for every
ended session the Host had started: `session.stop` carries a
`stopRequestId`, and the VM accepts no new session (409
`session_cleanup_pending`) until the Host reports
`host.session.stopped {sessionId, sessionStopProtocol, stopRequestId,
workerQuiescent, profileRequired, profileRestored}` and a fresh capability
update follows. A closed socket or a timeout is never taken as a clean stop.
A start that the Host refused is a session that did not run there: its
`session.stop` is answered with `profileRequired:false` and with
`workerQuiescent` as the Host finds it at that moment. Up to Host 1.1.95 the
earliest refusals (a console that was still closing, a private diagnostic, a
sign-in start not taken) were answered as an unknown session, which is never
quiescent, and the barrier stayed until the Host's channel was replaced
(refused-stop-v1, Host 1.1.96).

## Relative mouse (relative-mouse-v1)

For 마우스 잠금 (called "game mouse" in code and diagnostics): while the client
holds the mouse it sends movement instead of positions, so the VM's own
pointer speed and acceleration apply. Where
[pointer-hold-v1](#held-pointer-pointer-hold-v1) is granted this is only the
part for applications that take movement; the rest of the time positions go on.

- Host capability and connect field `relativeMouseProtocol:'relative-mouse-v1'`;
  a malformed value is 400 `invalid_relative_mouse_protocol`.
- Granted for a single output only when the Host has one monitor (with two,
  movement could leave the streamed output). Independent outputs get it only
  when every monitor is a streamed track, the Host advertises
  `relativeMouseTracksProtocol:'relative-mouse-tracks-v1'` and cursor-compose-v1
  is granted.
- Messages (exact fields; `sample` allowed as on `move`):
  `{type:'input', event:'moveRelative', dx, dy}` with integers of at most
  16,384 in magnitude, not both zero; `button` and `wheel` without `x`/`y`
  act at the current remote cursor. In a tracks session they carry
  `topologyEpoch` and never `sample`. Sessions without the grant end on them
  (`invalid_input`).
- The Windows client can instead lend a virtual USB HID mouse through the USB
  channel when that permission is granted
  ([usb-redirection.md](usb-redirection.md)).

## Held pointer (pointer-hold-v1)

For 마우스 잠금 on a single output, and for every mouse of the Android app
there. With movement alone (above) the desktop's
cursor has to be shown by the desktop, so it is as late as the picture, and it
goes at the desktop's speed. With this grant the client keeps its own pointer,
which is never late, and only holds it inside the picture. The Host brings the
desktop's pointer to the place the client names with a USB mouse of its own
([usb-redirection.md](usb-redirection.md)), which games take where they ignore
injected input. Movement travels only while the application takes nothing else.

**Negotiation.** Host capability and connect field
`pointerHoldProtocol:'pointer-hold-v1'` (stream; malformed: 400
`invalid_pointer_hold_protocol`). Granted only together with cursor-v1 and
relative-mouse-v1, never for tracks. The Windows and Android clients ask for it
only with cursor-compose-v1 as well, which they use while movement travels.
Missing on any side, 마우스 잠금 works by relative-mouse-v1 alone, as before.

**Request.** Client -> broker `{"type":"pointer.hold","on":true|false}`, exactly
these fields; forwarded as `{type:'pointer.hold', sessionId, on}` in a granted
session (otherwise the session ends with `invalid_input`). While it is on the
client goes on sending `move`, `button` and `wheel` with their places as
without the lock. It says so again after `session.resumed` and when the Host is
back: neither the broker nor the Host keeps it over a break, and a break lets go
of every button.

**The Host's word.** `{type:'pointer.held', sessionId, device, movement, x, y,
left, top, right, bottom}`; the client gets it without `sessionId`. Every
`on:true` is answered with one, and each change is told once.

| Field | Meaning |
|---|---|
| `device` | the Host's USB mouse carries the pointer; false: places are injected, which some games ignore |
| `movement` | the application takes movement and no place: it hides the cursor, keeps it on a spot (a room narrower than 48 pixels), puts it back after every movement, or has a pointer of its own (below) |
| `x`, `y` | where the desktop's pointer is |
| `left`, `top`, `right`, `bottom` | the room the application leaves it |

All six numbers are shares of the picture from 0 (its first pixel) to 1 (its
last one), `left < right` and `top < bottom`. A malformed word, or one in a
session without the grant, drops the Host channel (`invalid_control`).

**Host.** One pointer, moved by one relative mouse. For each place the SYSTEM
injector ([system-input.md](system-input.md)) works out the counts that bring the
pointer there under the user's own pointer options (the curve of "Enhance pointer
precision", or the plain factor of the speed), sends them as one report, looks
where Windows really put the pointer and sends what is missing as the next one.
Whether a report has come is counted, not guessed: Windows' own history of the
pointer (`GetMouseMovePointsEx`) has every one with movement, also where it moves
no pixel, so nothing is sent twice. A button or the wheel waits until the pointer
is at its place. Only a report that is late is not waited for (more than 8 ms:
other programs use up the processor and the controller's driver waits for its
turn). The button then goes right behind it, with the movement that is still
missing in its own report, and is pressed at its place or a pixel beside it (two
after a long way with pointer precision on, which one report cannot say exactly).
No click and no turn of the wheel is left out, however long the processor is taken:
they come late then, in their order. Only what still waits at the mouse when another
lock begins, or when the mouse is given up (below), is forgotten. A game's movement is
left out once it is 0.3 s old. A wheel's fine steps (a touchpad's) are smaller than the
USB mouse can say: they are injected where it has brought the pointer, and added up to
whole ones while movement travels.

The USB mouse is asked first, with a movement of a few counts once Windows lists it
among its own mice (what it says before that is thrown away). It is used, and
`device:true` told, when Windows' history has that movement. From then on it carries
the whole pointer. Some games drop injected input without a word, so injection is no way
out where only the history fails: when the pointer goes where a report was to bring it
and nothing of that is in the history, the pointer's place tells instead, until
something new is in there.

Places are injected until the mouse has answered, and again when nothing at all has come
from it for three seconds in which this PC was running. What still waits at the mouse is
forgotten then, so that no old click is pressed later, and the mouse is asked anew each
second; in its first three seconds sooner, after 60 ms and then twice as long each time,
where something else has moved the pointer since it was asked and may have hidden the
answer. (On a PC whose history says nothing the pointer's place alone has to tell: a
mouse that has moved the pointer is given up after 1 s, one that has not yet after 30 ms,
and places are injected for 0.1 s, each further time twice as long, at most 32 s.) A
report that comes after all moves the pointer, and that is brought back. Where the history
has nothing of an injected place a moment later, a program has dropped it, and the reports
on their way are counted from where the pointer still is. While movement travels it goes to
the mouse alone as long as that is there, answered or not.

**A pointer of the application's own.** Some games move a pointer by what the mouse
says, at a speed of their own, and put Windows' pointer there at every frame. No place
can be kept there. It is known by what happens to the pointer and not by the game's
name: it is taken from the place the mouse has just brought it to six times, without
having obeyed for 0.1 s in between; or it is put back on a spot again right after that
had ended; or, whatever holds it, it stands still more than 4 pixels from the hand's place
for half a second while the hand moves and no report is on its way (a hand that rests
trembles by a pixel, which one count of the mouse may not be able to say). While a button is down only this last sign counts: many a program
moves the pointer then to turn its view. `movement:true` is told then, and holds while that
window is in front, until three strokes of the hand in a row (200 pixels or more, from one
rest to the next) end where Windows takes the pointer by those counts. One that an edge of
the screen would cut does not count. If the pointer leaves its places again within a minute
after that, four times as many strokes have to say so the next time, 192 at most. A new
lock begins afresh, with places: the application is known again as before.

**Two hands on one pointer.** A program can put the pointer elsewhere at the very moment a
report moves it. Windows' history may then end otherwise than the pointer does, and a report
may never be found in it. Such a report is waited for no longer than 30 ms after it was
sent, and the next place goes to the mouse all the same. Nothing is learned then of how far
a report goes on this PC.

A hidden cursor is told after 30 ms, a cursor that is shown again after 6 ms.
A cursor that Windows has put away for a pen or a finger is not hidden. Windows 11
and Windows Server 2025 keep no picture of it then, and have none for a moment
when the mouse follows: a few milliseconds as a rule, and for as long as Windows
shows that a program is starting (up to seven seconds). That reads as an
application's hiding does, so after a pen a cursor without a picture is no
hiding until it has been without one for 5 s, unless it was hidden as the pen
came. An application that begins to hide its cursor while the pen is used is
told that much later. The Host starts its own helpers without that sign of a
starting program. A
button that is down when the lock ends stays down until the client lets go of it.
Where no injector can be started the answer is `device:false, movement:true`: the
lock then works as relative-mouse-v1 alone does.

**Client.** On the lock's key the pointer stays where it is, shown with the
desktop's cursor shape as ever, and `ClipCursor` holds it in exactly the
picture, so that the outermost pixels, where games scroll, can be reached.
`movement:true` turns to the capture of relative-mouse-v1 (raw input, parked,
hidden, cursor-compose-v1 on), `movement:false` back to places from where the
desktop's pointer is. A desktop that shows no cursor and takes places (a PC
without a mouse) gets the client's arrow after 100 ms. The lock ends as it always
does (the key, another window in front, a pen or a finger, the end of the
session), and then the pointer stays where it is. That a game may get nothing
(`device:false` for 6 s) is told to the user once in a session.

**Client on Android.** Nothing is turned on there: the app is the whole screen,
so there is nothing to keep the pointer inside, and a granted session has no
마우스 잠금 row and no key for it. The app says `pointer.hold on:true` at the
first event of a mouse or a touchpad on the picture and leaves it on to the end
of the session. While the Host says `movement:false` the mouse is an
ordinary pointer (the app's own one, "The edges of the screen" below) and its
places go as without the grant. On `movement:true` the
app takes Android's pointer by itself (`requestPointerCapture`,
cursor-compose-v1 on) and sends `moveRelative`, and `wheel` and `button` without
a place; on `movement:false` it gives the pointer back, and places go again from
the pointer's next movement, which begins at the place in that word (`x`, `y`):
where the application shows its cursor now, not where the pointer was before. Not on the word alone: an application that only
hides its cursor while it is typed in (Windows' "hide pointer while typing"), a
film or a slide show shows it again at the mouse's first movement. So the app
takes the pointer when the Host still says `movement:true` 100 ms after the
mouse's first event that follows the word (on a slow network the round trip and
30 ms, 300 ms at most: the next word could not be here before); until then the mouse's places go on,
which the Host gives the application as movement. A captured mouse is still a
mouse for the app although Android lists it as a relative one meanwhile
(`SOURCE_MOUSE_RELATIVE`, a touchpad as `SOURCE_TOUCHPAD`). A captured touchpad says where its fingers are in
its own units: one finger is turned into movement, two going the same way into
the wheel, a short touch into a click; one that does not say how large it is
cannot be read and is left an ordinary pointer. A button that is down over
either change is neither let go of nor pressed again by it; one let go of while
Android hands the pointer over is let go of with the mouse's next event.

What ends a capture while the Host still says `movement:true`, and when it comes
back: Back, until the next press on the picture; a finger or a pen on the
picture, until the mouse is used again; a menu or a dialog of the app, a resize,
a break or another app in front, as soon as the session has its input again;
Android taking the pointer away, 250 ms later. After a break nothing is taken
before the Host has said how the pointer stands again. Where Android does not
give the pointer the mouse goes on with places, the user is told once in the
session, and the app asks again after 1 s, each further time twice as long, at
most 30 s, and at once with a press on the picture. The app's record has it as
connection steps (`brokerRequest`): 38 the Host was asked, 39 each new word of
the Host (`error` 1: `device`, plus 2: `movement`; the first twelve of a
session), 40 Android's answer (`ok` once it was given; `error` 1 not given, 2 a
touchpad that cannot be read; each once).

The edges of the screen (pointer-keep-v1, Android app 1.1.77; the app alone, no
message, in every session with or without the grant): Android brings its bars
when a mouse rests half a second at the outermost pixels, makers add panels of
their own there, and an app cannot refuse it. So from the first picture to the
end of the session the app keeps Android's pointer captured and moves one of its
own, as fast as Android's would go (`KeptPointer.kt`), and gives the mouse's
events to itself as those of an ordinary mouse: places, buttons and wheel go to
the desktop as before, and the app's own buttons and menus take the mouse too.
A touchpad the same from Android 17 on (app 1.1.87): there Android goes on
reading it for an app that has the pointer, and says its movement, clicks, taps,
drags and scrolling as a mouse's, without its own acceleration, which the app
adds. A pinch and three or four fingers say nothing then and do nothing. Before
Android 17 a captured touchpad says only where its fingers are, so its pointer
stays Android's. So does a mouse's while Android's on-screen keyboard is open,
in a split screen or a window of its own, on a TV, before Android 12 and where
Android does not give the pointer. A finger from the edge brings the bars as
before; bars, notifications and other windows over the app are touched with a
finger, as the app's pointer is not theirs.

The wheel is not accelerated, in either state: a notch of the mouse is a notch
(120) on the desktop, however fast it is turned. (Android's own pointer makes up
to four of one; a captured mouse says its own from Android 13 on, before that
Android's acceleration is in what it says, movement and wheel.) While a game has
the mouse the app reads every report as it comes and not once for each picture
of the screen (`requestUnbufferedDispatch`, Android 11 on). Several mice are
one: what one of them holds down is let go of by that one, or by its leaving
(`MiceButtons`), and not by the movement of another.

The pointer goes as far as the screen without its camera cutout does. Where the
picture ends before that (a letterbox, a cutout), a mouse or a touchpad beside
it, whoever moves its pointer, is at the picture's nearest edge: places, presses
and the wheel go there, and no other cursor shows over the strip. So the
desktop's cursor reaches its first and last row and column on every side. One
gesture at a time, the mouse's first: a finger or a pen that comes down while a
button of the app's pointer is down is not given to anybody until it is lifted,
and a press of the mouse cancels what one of them draws, as Android does it
(`OneGesture`).

**Places.** Over a picture of the desktop's own size every pixel of the picture
is that pixel of the desktop: the client sends `p / (size - 1)` and the Host
takes `round(share * (size - 1))`, with and without the lock.

**A real keyboard on Android (keys-first-v1, Android app 1.1.79; the app alone,
no message).** Android gives the keys of a connected keyboard to the phone's
keyboard app before it gives them to the app in front, and a keyboard app that
composes text (Hangul, Japanese) keeps the letters: a game got W, A, S and D as
text or not at all, and without a down and an up. While a session has the input,
a key of a real keyboard goes to the desktop before any keyboard app hears of it
(`AndroidKeysFirst`, `dispatchKeyEventPreIme`). The on-screen keyboard is not a
real one and works as before, and so is a television's remote. A key goes by its
virtual key; where Android's name for it does not say which key it is, by its
place (`AndroidKeyMap.BY_PLACE`): right Alt and right Ctrl, which are 한/영 and
한자 on a Korean desktop, NumLock, the key beside the left Shift of European
keyboards, the Japanese keys and the keypad's comma; F13 to F24 by their Linux
number. Shift, Ctrl, Alt and Windows belong to the keyboard they are held on:
another device's key does not let go of them. A key of a real keyboard ends what
is being composed on the on-screen one first, as on the PC. Volume, media keys,
Back and Home stay with Android. What it did is in
the app's record: `boardKeys` keys of a real keyboard that went to the desktop
this way, `boardKeysLeft` those that were left to Android.

## Text input (text-input-v1)

For single-output streams. A client whose keyboard commits composed text (the
Android app: Korean IMEs, other scripts, emoji) sends that text instead of
emulating key positions. Key emulation types Korean only while the remote IME
is already in Hangul mode and cannot type emoji; Unicode text arrives exactly
as committed whatever the remote layout or IME mode.

**Negotiation.** Host capability and connect field
`textInputProtocol:'text-input-v1'` (stream, no tracks; malformed: 400
`invalid_text_input_protocol`). The Windows client also requests it for
ordinary streams so a phone or another remote client can type through a
Windows client into a different VM. Physical keys remain key events. Windows
native Unicode capture stays disabled for independent tracks and sign-in
streams; existing Android phase-bound text behavior is unchanged.

| Client | Host | Broker | Text |
|---|---|---|---|
| Windows, ordinary stream | text-input-v1 | text-input-v1 | keys plus negotiated committed Unicode |
| Android with text-input-v1 | released | any | keys (US layout, Hangul as 2-set keys) |
| Android with text-input-v1 | text-input-v1 | released | keys (capability stripped) |
| Android with text-input-v1 | text-input-v1 | text-input-v1 | committed text as Unicode |

**Wire.** `{"type":"input","event":"text","text":"안녕"}`, exactly these three
fields: 1-256 UTF-16 code units of well-formed text without control
characters (C0, DEL, C1). The relay ends the session with `invalid_input` for
text in an ungranted session or any malformed message, drops it like other
injection while the output is changing, and never adds a latency `sample`.
Enter, Tab, Backspace, Delete and arrows remain `key` events; the client
splits longer commits without splitting a surrogate pair.

**Host.** Only a `session.start` carrying the marker accepts text. The worker
validates the whole message first (nothing of a refused message is injected),
then injects one `KEYEVENTF_UNICODE` key down and up per UTF-16 unit, `wVk` 0.
Unicode key events hold nothing, so `input.reset` and release-on-stop are
unchanged.

**Composition (Android).** Only committed text is sent: what the phone
keyboard is still composing stays local (shown above the key row) until the
keyboard commits it, or until a click, a key-row key or closing the keyboard
sends it first. Deleting committed text is Backspace keys.

## Touch input (touch-input-v1)

For single-output streams (one monitor or the `all` composite). A client with
a touch screen (the Android app's direct touch mode) sends the contacts of
each touch frame instead of emulating a mouse; the Host injects them as
Windows touch input, so applications get real pans, pinch-zoom,
press-and-hold and touch-aware behaviour, like RDP multitouch. Mouse and key
input stay available.

**Negotiation.** Host capability and connect field
`touchInputProtocol:'touch-input-v1'` (stream, no tracks; malformed: 400
`invalid_touch_input_protocol`).

| Client | Host | Broker | Touch |
|---|---|---|---|
| released / Windows | any | any | mouse emulation or none (never requested) |
| Android with touch-input-v1 | released | any | mouse emulation (not granted) |
| Android with touch-input-v1 | touch-input-v1 | released | mouse emulation (capability stripped) |
| Android with touch-input-v1 | touch-input-v1 | touch-input-v1 | Windows touch contacts |

**Wire.** Exactly three fields:

```json
{"type":"input","event":"touch","contacts":[
  {"id":3,"phase":"down","x":0.25,"y":0.5,"pressure":0.6,"w":0.01,"h":0.012},
  {"id":4,"phase":"move","x":0.75,"y":0.5}]}
```

`contacts` holds 1-10 contacts with distinct `id`s. Each has exactly `id`
(integer 0..2^31-1, the client's pointer id), `phase` (`down`, `move`, `up`,
`cancel`), `x`/`y` (0..1 over the streamed source rectangle, the space of mouse
input), optionally `pressure` (0..1) and optionally the contact size `w`/`h`
(both or neither, fractions of the source width/height, > 0 and <= 1). The
relay ends the session with `invalid_input` for touch in an ungranted session
or any malformed frame, never adds a latency `sample`, drops frames like other
injection while the output changes, and counts them in the input rate limit.
A frame lists the contacts that changed (`down` once when a finger lands,
`move` while it moves or to say it is still there, `up` when it lifts,
`cancel` when the gesture is abandoned); unlisted contacts stay where they
were. Nothing comes back from the Host.

**Host.** Only a `session.start` carrying the marker accepts touch. The
worker validates the whole frame first, maps each position onto the session's
capture rectangle (with the `all` composite, onto the output it names) and
injects with `InitializeTouchInjection(10, TOUCH_FEEDBACK_DEFAULT)` /
`InjectTouchInput`. That call takes ordinary screen coordinates and documents
its frame, flag, cancel and timing rules, while a
`CreateSyntheticPointerDevice` device positions relative to the virtual
screen's top left, which differs whenever an owned output sits left of or
above the primary. Each injection lists every held contact: new ones
`DOWN|INRANGE|INCONTACT`, held ones `UPDATE|INRANGE|INCONTACT`, ending ones
`UP` (cancel: `UP|CANCELED` at the previous position); an `up` at a new
position is preceded by an UPDATE there. A mixed frame is injected as updates,
then ends, then new contacts. Contacts map to pointer ids 0-9; a `down` of a
held id or an eleventh contact refuses the frame; `move`/`up`/`cancel` of a
contact the worker no longer holds are skipped. Held contacts are refreshed
every 50 ms without client frames (Windows cancels a press-and-hold that is
not refreshed) and cancelled after 30 s without any frame. `ERROR_NOT_READY`
is retried; any other failure cancels every contact, as do `input.reset`,
session stop, disconnect, capture failure and worker stop. Elevated windows
accept touch like the mouse; the secure desktop is never targeted.

**Client API** (`lib/data/touch_input.dart`, `RemoteSession`). An Android
client constructs `HttpBrokerApi(requestTouchInput: true)`.
`RemoteSession.touchInput` is true when granted;
`RemoteSession.sendTouch(List<RemoteTouchContact>)` sends one frame in order
with other input and returns false (nothing sent) when not granted, invalid or
when input is not accepted now. Diagnostics rows may carry `touchInput`,
`touchFrames` and `touchContacts`; never positions.

## Pen input (pen-input-v1)

For single-output streams (one monitor or the `all` composite). A client whose
screen has a pen (the Android app's S Pen) sends what the pen does instead of
emulating a mouse; the Host injects it as a Windows pen. Windows then decides
what a stroke means, as it does for a pen on a PC and for RDP's pen remoting:
a drag pans, a drag after a rest selects and drags, a tap clicks, a tap with
the barrel button is a right click, and ink follows pressure and tilt. Only a
drag with the barrel button is the Host's own (pen-button-drag-v1, below): it
selects and drags as the left mouse button does. Mouse, key and touch input stay available.

**Negotiation.** Host capability and connect field
`penInputProtocol:'pen-input-v1'` (stream, no tracks; malformed: 400
`invalid_pen_input_protocol`). A Host advertises it only on a Windows that has
the pen injection calls (Windows 10 1809 and later).

| Client | Host | Broker | Pen |
|---|---|---|---|
| released / Windows | any | any | never requested |
| Android with pen-input-v1 | released | any | mouse emulation (not granted) |
| Android with pen-input-v1 | pen-input-v1 | released | mouse emulation (capability stripped) |
| Android with pen-input-v1 | pen-input-v1 | pen-input-v1 | a Windows pen |

**Wire.** One pen, one message for each thing it does:

```json
{"type":"input","event":"pen","phase":"move","x":0.25,"y":0.5,
 "pressure":0.6,"tiltX":12,"tiltY":-30,"barrel":true}
```

`phase` is `hover` (in range, not touching), `down`, `move`, `up` (a stroke;
after `up` the pen is still in range), `out` (it left the range) or `cancel`
(the stroke is abandoned and the pen is gone). `x`/`y` are 0..1 over the
streamed source rectangle, the space of mouse input. Optional: `pressure`
(0..1), `tiltX` and `tiltY` (both or neither, degrees -90..90, the lean to the
right and towards the user as Windows counts it), `barrel` and `eraser`
(true or false; left out means false). No other field. The relay ends the
session with `invalid_input` for a pen frame in an ungranted session or any
malformed frame, never adds a latency `sample`, drops frames like other
injection while the output changes, and counts them in the input rate limit.
Nothing comes back from the Host.

A client may send `down` without a `hover` before it. While the pen stays in
range and nothing changes, it says so again (`hover`, or `move` while down) at
least every 30 s; the Android app does every 5 s.

A pen stays in range from its hovering to its touch and from one tap to the
next, as a pen on a PC does. Android ends the hover right before every contact
(`ACTION_HOVER_EXIT`, then `ACTION_DOWN` at the same time), so the Android app
sends the `out` of a hovering pen 40 ms after the pen left, and not at all
when the same pen is back by then. A finger or a mouse button that begins in
those 40 ms sends the `out` first. The Android app sends `tiltX`/`tiltY` from
Android 14 on only: on Android 12 a pen that leans to the right came as one
that leans to the left (test phones, 12-30), and 13 was not looked at.

**Host.** Only a `session.start` carrying the marker accepts pen frames. The
worker, or the stream's SYSTEM injector when it has the input
([system-input.md](system-input.md)), validates the frame, maps the position
onto the session's capture rectangle (pixel = round(x * (width - 1))) and
injects through one synthetic pointer device
(`CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT)`,
`InjectSyntheticPointerInput`), made at the first pen frame. That device counts
pixels from the top left corner of the virtual screen, so the corner is
subtracted.

| Frame | Injected |
|---|---|
| `hover` | `INRANGE\|UPDATE` |
| `down` | `INRANGE\|INCONTACT\|DOWN` |
| `move` | `INRANGE\|INCONTACT\|UPDATE` |
| `up` | `INRANGE\|UP`, after an `INCONTACT\|UPDATE` at the new place when it moved |
| `out` | `INRANGE\|UP` first when down, then `UPDATE` without `INRANGE` |
| `cancel`, `input.reset`, every stop path | when down the device is destroyed (below), else `UPDATE` without `INRANGE` at the last place |

`barrel` is `PEN_FLAG_BARREL`; `eraser` is `PEN_FLAG_INVERTED`, with
`PEN_FLAG_ERASER` while down. Pressure is sent only while down, as
clamp(round(p * 1024), 1, 1024), so a stroke whose first frame measured 0 still
draws. Pressure and tilt stay as the last frame that named them said, and are
forgotten when the pen comes back after `out`, `cancel` or a release. A `down`
or a `hover` while down means that the `up` between them was lost: the stroke
is given up (below) and the frame is taken as that of a pen that comes back.
`move`/`up` of a pen that is not down and `out`/`cancel` of a pen that is
away are passed over.
Windows lifts a pen that gets no frame for about half a second, so the Host
repeats the last frame every 50 ms, and takes the pen away after 30 s without
a client frame. `ERROR_NOT_READY` is tried again. Any other failure while the
pen is not down destroys the device, and the next frame makes a new one, not
sooner than 500 ms later.

**A drag with the side button (pen-button-drag-v1).** Windows hands a program a
stroke with the side button as one of the right button, and programs differ in
what they make of it: an edit control selects, Edge selects and opens its menu
at the lift, its address bar only opens it, Naver Whale takes it for a mouse
gesture (Back, Forward, the page's end). So a stroke that begins with `barrel`
waits. Once it is 10 pixels (at 100% scale, more with the monitor's) away from
its start, either way, it is the left mouse button's: pressed at the start,
moved, released where the pen lifts. A drag that is given up (`cancel`: a palm, a
gesture of the phone's) is let go of where it began, so nothing is dropped. The 30 s bound above is the
pen's, not this drag's: like a mouse button it is held until then, an
`input.reset` or the end of the session.
Lifted before that, it is the pen's tap with the button, a right click. This
holds over every window.

Chromium passes over the mouse's moves and releases, not its presses, for
500 ms after a pen's last word, and a release that no move came before selects
nothing (`tools/probes/pen/pen-then-mouse.ps1`, Whale 5.41 and Edge 159). So
over a window of Chromium's (its class, or that of a window it stands in,
begins with `Chrome_`: browsers, apps made with it, pages inside other
programs) a pen that only hovers is the mouse as well, and Windows hears
nothing of a pen before such a drag. A drag there that ends within 560 ms of
the pen's last word all the same (a tap or a scroll just before it) lets go
only then, after a move of one pixel. The eraser and every stroke that began
without the button stay the pen's.

On the secure desktop (a UAC prompt) there is no pen: its helper takes the pen
frames of a granted session as a mouse (`hover`/`move` a move, `down`/`up` the
left button at that place, `out` a release, `cancel` a release in the corner;
a stroke that began with `barrel` is the left button's drag or a right click as
above, 10 pixels being those of a picture 1,080 high), each through the helper's own allowlist and
scope check, so the prompt can be pressed with the pen.

A stroke is given up by destroying the device while its pen is down; the next
pen frame makes a new one (under 2 ms). No frame can do it: Windows passed
`POINTER_FLAG_CANCELED` on in no combination, the window got an ordinary lift
and a pen that had not moved clicked. With the device gone the window gets its
`UP` with `CANCELED` and no click follows; a stroke that had moved has begun
its drag already, which then ends where it is. A failed injection while the
pen is down gives the stroke up the same way.

**Client API** (`lib/data/pen_input.dart`, `RemoteSession`). An Android client
constructs `HttpBrokerApi(requestPenInput: true)`. `RemoteSession.penInput` is
true when granted; a pen frame (`penInputMessage(RemotePenFrame)`) goes
through `RemoteSession.input` in order with other input and is dropped when
not granted, invalid or when input is not accepted now. Only a `down` takes
the input for the view; other frames never do. Hover frames are thinned to one
per 8 ms; frames of a stroke are all sent. Without the grant the app sends the
pen as a mouse, as before. Diagnostics rows may carry `penInput`, `penFrames`,
`penStrokes`, `penButtonStrokes` (strokes that began with the side button) and
`penButtonLate` (the button was pressed in later); never positions.

## Edges by finger (edge-grab-v1)

For single-output streams with [touch-input-v1](#touch-input-touch-input-v1).
Windows takes a finger for the one pixel in its middle, and the line between
two panes is four or five pixels wide, the border of a window seven. So while
a finger rests, the client asks whether a line that can be dragged is near;
the Host looks and names it; the client shows it; and when the finger then
moves across the line, the Host goes on with it as the left mouse button on
the line. A finger that does anything else stays the Windows touch it is.

**Negotiation.** Host capability and connect field
`edgeGrabProtocol:'edge-grab-v1'` (stream; malformed: 400
`invalid_edge_grab_protocol`). The capability is shown and granted only beside
touch-input-v1. Without the grant nothing is asked and touches are as before.

**Wire.** The client's two words travel in order with its touch frames, also
inside `input.direct`, and always by WSS:

```json
{"type":"input","event":"edge","id":3,"x":0.5,"y":0.25,"w":0.01,"h":0.016}
{"type":"edge.line","sessionId":"…","id":3,"x":0.505,"y":0.25,"left":0.505,"top":0.1,"right":0.505,"bottom":0.9}
{"type":"input","event":"edgeTake","id":3}
```

`edge`: this contact rests at `x`/`y`; `w`/`h` say how far from it a line may
be (shares of the source rectangle, > 0). `edge.line` (Host to client, handed
on without `sessionId`): the line near it. `x`/`y` is the place on the line,
`left`/`right` and `top`/`bottom` how far it goes: an upright line has
`left = right`, a level one `top = bottom`, the corner of a window neither; its
two edges meet in `x`/`y`. When there is none the Host says nothing.
`edgeTake`: the contact drags that line from now on. Its touch is cancelled at
Windows (see below for browsers), the left button goes down on the line, and the contact's ordinary
touch frames move the line by as much as the finger moves, across the line
only. `up` lets go there; `cancel` first takes the line back to where it was;
`input.reset`, another size of the picture and the end of the session let go
where it is. The other contacts of a frame stay touches. A malformed word, or
one in an ungranted session, ends the session with `invalid_input`; a
malformed line, or one that was not asked for, the Host's channel.

**Host** (`edge_grab.hpp`). One question at a time, on a thread of its own; it
ends when the finger leaves its place, is lifted, a second one comes, or the
mouse is used. Nothing is looked for while a menu is open, something has the
mouse captured or confined, or the cursor is hidden by a program.

1. Borders of windows are asked of the window (`WM_NCHITTEST`, 3 pixels
   outside of what shows, then at its last pixel and inside), never from its
   title bar; all questions together take 200 ms at most. Near a corner the
   corner comes first, then the nearer side. A border within 4 pixels (at
   100 %) is the answer.
2. Any other line must be seen: a straight edge near the finger in the picture
   around it, 80 pixels long or, with nothing beside it, 14.
3. The mouse asks there, for 45 to 120 ms in a browser and 25 to 60 elsewhere
   at each of at most eight places, and at no new one after 300 ms: a program that lets a line be dragged shows a cursor
   with two arrow heads (Windows' own by handle, any other by its picture).
   That cursor also says which way the line stands. Then the mouse goes back.
   A cursor that still stands from before is no answer: the mouse then first
   goes to a place with no line, until another cursor is seen.

Chromium passes over mouse messages for 500 ms after a finger's last word when
they name the place where the cursor is at that moment, unless they are older
than that word. So over a browser the mouse's words carry the time just before
the finger came down (`MOUSEINPUT.time`), in the look and for 560 ms after the
touch has been taken back; a page that has not answered after 20 ms is told once
more, by a pixel along the line and back. Chromium and Firefox take a touch that Windows took back for one
that was lifted, and click below the finger. So over a browser the contact
first goes 40 pixels (at 100 %) aside, where it is no tap any more, stands there
for 45 ms, so that it throws no page either, and is cancelled then; the button
waits for it, and 60 ms more: where a program leaves touches to Windows, Windows
puts the mouse at the touch's last place some ms after its end, and a slow page
hears of the button before the end of the touch. Chromium puts its cursor away
while a finger is down, and with the first movement the one from before stands
there again until the page answers (55 ms): a line's cursor counts only after
another one was seen in the same look. The mouse goes back at once and is not
held beside the line: VS Code would open a bubble there, over the line.
`tools/probes/edge` shows what real programs make of it: Explorer, regedit,
WinForms, Edge, Whale and VS Code let their lines be taken, and the borders of
their windows, Firefox's too. Firefox's pages are left out (beside a list they
see no mouse while a finger is down), and WPF gives no cursor then: there a
finger is what it was.

The look and the drag are the work of the stream's worker, also while the
client holds the mouse. Where the SYSTEM injector has the fingers
([system-input.md](system-input.md#which-stream-gets-it): a standard user's
stream, and one that has met a window of Windows itself) nothing is answered, and
a finger is what it was.

Journal: hostAction 315 at the end of a stream whose client asked.
`expected` questions, `items` borders of windows and `width` other lines
named, `missing` no line there, `dropped` the finger went first, `height`
lines taken, `fallback` places the mouse asked at, `stale` the longest and
`format` the usual look (ms). On the secure desktop there are no edges.

**Client** (`lib/data/edge_grab.dart`, `lib/android/android_edge_grab.dart`).
An Android client constructs `HttpBrokerApi(requestEdgeGrab: true)`.
`RemoteSession.edgeGrab` is true when granted. In direct touch the app asks
once a finger has rested for 40 ms (under 1 mm), for a line within 3 mm of an
upright and 2 mm of a level one. From then on the desktop hears nothing of the
finger until it is clear what it does. The line lights up after 80 ms and 60
more for each millimetre between them (200 and 40 for a level one: people
scroll up and down), and goes out after 1.2 s. A lit line is the finger's once
it has gone 1.2 mm across it (within 35 degrees; aslant, 2 mm tell which way it
goes more), however fast, and the corner of a window any way. An upright line
and a corner are taken before they light up, too, after 2 mm across. A finger
that goes along the line, or up or down before a level one is lit, or 3 mm
before the answer is there, is the touch it was, and its place is sent.
Diagnostics rows may carry `edgeAsked`, `edgeLines`, `edgeLit`, `edgeTaken`
(also before the light), `edgePassed` (the finger went along a lit line) and
`edgeMs` (the longest answer); never positions.

## Caret follow (caret-v1)

A client with a soft keyboard (the Android app) keeps the text field being
typed in above its keyboard by asking the Host where the focused remote
application's text caret is. Numbers only: no text, window title, class or
process name is read or sent.

- Host capability and connect field `caretProtocol:'caret-v1'` (stream, no
  tracks; malformed: 400 `invalid_caret_protocol`). Without the grant the
  client follows taps instead.
- Client -> Host while the keyboard is open: `{"type":"caret.watch","on":true}`,
  and `on:false` when it closes (exactly these fields; ungranted: the session
  ends with `invalid_input`).
- Host -> client while watched:
  `{"type":"caret","sessionId":S,"has":true,"x","y","w","h","sw","sh"}` with
  integers 0..65535 in pixels of the streamed output (origin top-left, `sw`/`sh`
  the output size, at least 2), or `{"type":"caret","sessionId":S,"has":false}`
  when the focus has no caret or it lies outside the output. Sent on change
  only, about 15 per second at most. A malformed or ungranted report drops the
  Host; a report of another session is ignored.
- Host sources (user-session worker, out-of-context WinEvent hooks):
  `EVENT_OBJECT_LOCATIONCHANGE` with `OBJID_CARET` read through
  `IAccessible::accLocation`, `EVENT_OBJECT_FOCUS` and
  `EVENT_SYSTEM_FOREGROUND` (which reset to "no caret" until a new one shows),
  and the foreground thread's `GUITHREADINFO.rcCaret` as fallback and for a
  250 ms poll. Applications that publish neither report no caret.
- The client keeps the caret in a comfort band (56 dp above the keyboard and
  key row, 24 dp at the sides) and moves the picture only when it leaves it. A
  move by hand suspends following until the caret jumps out of view or the
  picture is tapped.

## Lock screen in the stream (lock-stream-v1)

A desktop whose Windows is locked, a local PC or a VM, is connected to like any
other: the stream shows Windows' own lock screen, the
person unlocks it there, and the same stream goes on. A Windows that locks during
a stream of one output does not end it either, unless its lock screen asks for
Ctrl+Alt+Del. Nothing of Windows' lock is bypassed, and only
the account it is assigned to, or an administrator, gets there. A VM has its Console beside
this, offered as ever. Somebody has to be signed in: a sign-in screen is not streamed.

**The Host says it can.** `host.power.hello` carries
`lockStreamProtocol: 'lock-stream-v1'`. The capability report of a locked
Windows stays what it always was (`interactiveSession` and `streaming` false,
`consoleRecoveryReason: 'windows_session_locked'`, no monitors), so an older
broker refuses as before. Beside it stands what holds for a stream opened now:

```json
"lockStream":{"protocol":"lock-stream-v1","capabilities":{"interactiveSession":true,"streaming":true,"virtualDisplayReady":true,"monitors":[{"id":"0","width":1920,"height":1080,"primary":true}]}}
```

`capabilities` holds only the fields a lock changes: readiness, the clipboard, the
resize, initial viewport and profile markers, drives, `maxStreamFps`, and exactly
one monitor `'0'`. The broker lays these, and no others, over the report; the
result passes the same checks as any report and adds
`windowsLocked: true` for the client. Where the lock screen cannot be streamed
there is a `reason` in place of `capabilities` (`needs_sas`: this Windows asks for
Ctrl+Alt+Del first, which cannot be sent; `display_unavailable`;
`host_maintenance`), and the desktop is refused as a locked one always was: a VM's
list entry then names the Console. With
nobody signed in there is no `lockStream`.

**An older Host** is refused the same way. The list says `hostUpdate.streamsLocked:
true` for a local PC whose connected Host did not say that it can, where the newest
Host in the catalog can (1.1.123 and later). The card of such a locked PC then says
that updating its Host is enough, while that update is on offer. Nothing is updated
by itself for it. A VM with an older Host is unlocked in its Console, and its card
says that.

**Connecting.** The client names `lockStreamProtocol` where the list shows it, and
the response repeats it. `session.start` carries it on every Host
that said so, locked or not, also for a client that did not
ask: that one sees the lock screen and can unlock it. The start of a VM carries
`hasConsole: true` beside it: where a security prompt or the lock screen cannot be
shown, the Host's notice in the picture then names the Console, and on a PC what there
is instead. Host 1.1.123 does not read that field: in a VM's stream of one output it
shows the notices of a PC ("when the prompt closes, the screen comes back" and a forced
restart). Two outputs of a VM therefore go without the marker: the Host ends such a
stream at a lock either way. A stream that starts while Windows is locked has one output. Two are refused with
`track_streaming_unavailable`; the apps ask for one, and two can be chosen after
the unlock.

A VM's start carries the proof of Proxmox's own display
(`consoleProfile`) only while Windows is unlocked: the Host refuses
a locked start that names a display. Whose VM it is is asked of Proxmox as ever. After
the unlock every display that is not the Host's goes off for the stream all the same.
The stream before may have left the Host two outputs, and nothing can change that while
Windows is locked: the Host takes the second one away itself before it prepares the
display. Host 1.1.123 does not, and ends up with `display_failed` there, on a PC as on
a VM, until a stream that starts unlocked has set one output.

**During the stream.** On the control channel, only in a session with the marker:

```json
{"type":"stream.lock","sessionId":"<uuid>","state":"locked"}
```

`locked` -> (`unlocked` -> (`ready` | `display_failed`))*. `locked` may come before
the first `stream.info`. `unlocked` means that the person opened it and the Host
is getting the desktop ready; `ready` that everything works as in an ordinary
stream; `display_failed` that the desktop is in the picture but not in the size
asked for, and it may be followed by another `unlocked`. After `host.session.resume` the Host says the present state again. The
broker takes exactly these three fields of the session's own Host, drops a state
it does not know, passes a state on once, and only to a client that asked. It
repeats the last one when that client comes back.

After `display_failed` the Host's report says that its display takes no size. A
`stream.resize` makes the Host try that display again, so the broker sends it on
whatever the report says, always with `resizeAcceptProtocol`. The size itself is
refused at once (`desktop_unavailable`, `unchanged: true`) and the stream goes on:
Windows may need longer than a client waits for an answer. Where the Host tries, it
says `unlocked` before that refusal and `ready` or `display_failed` after it, and
with `ready` a client that named the protocol asks for its size (an older one keeps the
size it has until the next change). Within 10 s of a failure it only refuses, since a
client asks for its size by itself with the word of each.

From `locked` until `ready` or `display_failed`:

- `stream.resize` is refused before it is accepted (`desktop_unavailable`,
  `unchanged: true`), so a session is never closed for it. The apps ask for no
  size and no display scale meanwhile, and for the size they have then, once,
  after it.
- Keys, text, the pointer and the wheel go to the lock screen. The Host makes a
  mouse of touch and pen contacts. Relative movement and the held pointer are
  dropped; the apps give the mouse back at `locked` and ask for it again after.
- The caret, the IME state and the count of outputs are silent or refused.
- There is no time limit.

A stream of two outputs (`tracks-v1`) still ends at a lock: the Host closes it with
`no_interactive_session`, marker or not, and sends no `stream.lock` for it. The next
connection has one output and shows the lock screen, and the apps say so on the
card of the stream that ended. (The broker would keep such a
stream through a lock and for 20 s after `ready`; no Host asks that of it.) So does
a stream of one output whose lock screen asks for Ctrl+Alt+Del: nobody could open it
there, and the report then says `needs_sas`. (Host 1.1.123 leaves the viewer in front of
it.) Signing out, or another person signing in at that PC, ends any stream with
`no_interactive_session` as ever.

## Speaker mute (speaker-mute-v1)

A physical PC's own speakers are silent while it is streamed; the sound plays
only on the client. A VM is never muted. Clients take no part: they neither ask
for it nor see it.

- Host capability `speakerMuteProtocol:'speaker-mute-v1'` (the broker does not
  show it to clients). The Host cannot tell a physical PC from a VM, so the
  broker adds `speakerMuteProtocol:'speaker-mute-v1'` to the `session.start`
  of a stream of a desktop of kind `pc` whose Host advertises it, single output
  or independent outputs alike. Every other `session.start` is unchanged.
- Capture: with the marker the worker captures the sound with WASAPI process
  loopback (everything Windows plays except the worker's own process tree,
  Windows 10 2004 and later) instead of the default endpoint's loopback, so the
  capture does not depend on the endpoint being audible. That device delivers
  packets also while nothing plays; silence leaves for 200 ms and then pauses,
  so a silent PC sends no sound packets. Where process loopback does not open,
  nothing is muted and the capture is the endpoint's loopback as without the
  marker. Where neither opens (no sound device yet), both are tried again.
- Mute: only while the session's running capture is the process-loopback one,
  the worker sets the mute of the default render endpoint
  (`IAudioEndpointVolume::SetMute`; the volume level is never changed). An
  endpoint that is already muted is left alone. Every 500 ms the worker looks
  again: an endpoint that was unmuted is muted again, and after a default
  device change the previous endpoint is unmuted and the new one muted. A
  stream that restarts inside its session (a resize) keeps the mute. The
  Host's [own speaker](#virtual-speaker-virtual-speaker-v1) makes no sound and
  is never muted; while it is the default one, nothing is.
- Record and restore: before an endpoint is muted its id is written to
  `speaker-mute.state` in the signed-in user's local application data, with
  the worker that holds it. The session's end unmutes what the session muted
  before the worker reports its stop. A record whose worker is gone (crash,
  kill, power loss, update) is settled by the next worker start of that user:
  a stream, or the service's display probe after its start, a sign-in, an
  unlock, a stream's end and about every minute at rest. An endpoint that is
  not there then stays in the record until a worker start finds it.
- Journal: hostAction 298, numbers only. `stage`: 1 muted, 2 restored, 3 a step
  failed, 4 process loopback unavailable (nothing muted), 5 already muted and
  left alone, 6 endpoints not there now (`items` of them stay in the record).
  `cause`: 1 stream started, 2 unmuted during the stream, 3 default device
  changed, 4 session ended, 5 the capture became the endpoint's loopback, 6
  left by an earlier worker; for stage 3 the step (1 record unreadable, 2
  record not written, 3 record full, 4 default endpoint, 5 mute state, 6 mute
  refused, 7 unmute refused, 8 unexpected); for stage 4 the capture step of
  hostAction 297. `error`: the HRESULT.

## Virtual speaker (virtual-speaker-v1)

A streamed desktop on which Windows has no sound output device gets one from
its Host for as long as it is streamed: a USB speaker on the Host's own USB/IP
server (as its mouse and controllers), plugged in through the usbip-win2
controller and driven by Windows' own USB audio driver. What Windows plays into
it is captured as from any other device. There is no setting and no question.
A desktop whose device stays is not touched: nothing is plugged in and nothing
is sent.

- Host capability `virtualSpeakerProtocol:'virtual-speaker-v1'`, while the
  controller is there to plug into. Nothing is negotiated.
- Need: a stream that asked for sound, and Windows answering for 300 ms that it
  has no output device (for 1.5 s where the stream had one before, or where
  Windows gave no answer before: such a device often comes back). An answer that does not come is no need, and neither is
  this one while Windows' sound service (Audiosrv) does not run: it gives the
  same answer then, and a speaker would not help. The service is only asked for
  its state. The kind of capture plays no part: process loopback (a physical PC)
  runs without a device as well, so Windows is asked at the stream's start, at
  every change of the default device and every two seconds.
- Plugged in once for a stream, and never waited for: picture and input start as
  ever, and the sound begins when Windows has the speaker. A stream that
  restarts inside its session (a resize, a lock) or goes on after a network cut
  is the same stream. A speaker that cannot be had, does not come within 120 s,
  brings no output within 30 s or goes away is one record and the silence of
  before; the next stream tries again.
- Remembered: a desktop that needed it has it from the first moment of its next
  stream, before the display changes that take a monitor's or a television's
  sound device along. Kept in the Host's private folder
  (`virtual-speaker.json`), not used while Windows' sound service does not run,
  and dropped by a stream with sound of at least 60 s in which another device
  was there all the time.
- The end: with the stream, however it ended (a worker that crashed too). It
  stays for two seconds first, so that a stream that follows at once takes it
  over; a stop of the service unplugs it at once.
- A device that comes during the stream is the user's: Windows chooses between
  the two as ever, the capture follows, and the speaker stays until the end.
- `stream.stats` of a stream of one picture that asked for sound carries
  `soundDevice`: true while the worker reads a default output device (the
  desktop's own or this speaker), false once that time without one is over.
  It is left out while that is not known (Windows' sound service does not run),
  while the lock screen is shown and without sound; `stream.tracks.stats` never has it. `stream.info`'s
  `audio.available` stays what it was: whether there was a device when the
  stream began; at the lock screen it says true, as nothing is known there yet.
- Inside the Host: the worker tells the service what Windows plays into
  (`{"type":"worker.speaker.output","sessionId":...,"output":"none|stopped|
  there|own|other","others":false}`, `others`: a device that is not the
  Host's speaker is there; `there`: Windows does not say whose it is, and after
  ten looks it counts as another device), a device that stays never. The
  service asks a worker whose stream has the speaker from its start whose the
  output is (`{"type":"worker.speaker.whose","sessionId":...}`, right before the
  stream's start command). Neither leaves the PC. A worker of the display
  manager v1 cannot be asked, and has no speaker from memory.
- Journal: hostAction 313, numbers only. `stage`: 1 plugged in and heard
  (`cause` 1 the device was missing, 2 remembered; `readyMs` since the stream
  needed it until it was Windows' output), 2 unplugged (`runSeconds` how long it
  was plugged in, `active` whether Windows played into it, `changed` whether
  the desktop needs it no more, and in Hosts after 1.1.123 what never played:
  `items` how often its sound stood still for longer than is caught up
  (100 ms), `dropped` for how many ms in all, `stale` for how many of them
  because the Host itself answered late, the rest being lost on the way
  through Windows; left out where not known), 3 it did not work out (`cause` 1 the device
  refused, 2 it was not plugged in, `error` as of hostAction 250's speaker
  stage, 3 Windows did not take it in time, 4 Windows took it and has no output
  all the same, 5 it went away during the stream), 4 nothing was plugged in
  (`cause` 1 no USB controller, 2 Windows' sound service does not run).
  Streams that take the speaker over from one another share the record of its
  end. Stage 4 is not written on a Windows that cannot have the controller at
  all (a Windows Server).

## Display scale (display-scale-v1)

Sets the Windows display scale (per-monitor DPI) of the owned output being
streamed, like Microsoft Remote Desktop's desktop scale factor. The Windows
client offers it as a scale choice in its session toolbar; the Android app
uses it to stream the phone's own pixels with readable text instead of
upscaling fewer remote pixels. Windows scale steps are 100, 125, 150, 175,
200, 225, 250, 300, 350, 400, 450 and 500 %.

**Negotiation.** Host capability `displayScaleProtocol:'display-scale-v1'`.
A client sends `displayScaleProtocol` for a stream, optionally with
`displayScale:<step>` as the initial scale; without `displayScale` it
negotiates runtime control and the current Windows scale stays. A malformed
value is 400 `invalid_display_scale`. The grant (`displayScaleProtocol`, and
`displayScale` when asked) appears in the response and `session.start`.
Independent outputs need display-scale-outputs-v1 (below).

| Client | Host | Broker | Result |
|---|---|---|---|
| released | any | any | no scale control |
| display-scale-v1 | released | any | no scale control; Android uses a whole-number fraction of the screen's pixels, drawn without smoothing |
| display-scale-v1 | display-scale-v1 | released | the same (capability stripped) |
| display-scale-v1 | display-scale-v1 | display-scale-v1 | the requested Windows scale on the owned output, clamped by Windows |

**Wire.** Client -> relay -> Host `{"type":"display.scale","scale":200}`
(exactly these fields). Host -> relay -> client
`{"type":"display.scale.applied","sessionId":...,"protocol":"display-scale-v1",
"ok":true,"scale":175,"maximum":175,"code":0}`: `scale` is the step Windows now
uses (0 unknown), `maximum` the largest Windows allows for the output's
current size, `code` 0 applied, 1 output not found, 2 unreadable, 3 refused by
Windows, 4 no recovery record, 5 unsupported output (composite capture). The
relay ends the session (`invalid_input`) for a request in an ungranted session
or a malformed one, and drops a Host whose result is malformed or arrives in
its current session without the grant.

**Host.** Only the single owned output the session's capture is bound to
changes; never the QEMU console, other products' displays or, without
display-scale-outputs-v1, independent outputs. The worker reads Windows'
relative steps for that source (DisplayConfigGetDeviceInfo, DPI-scale type
-3), clamps the request to Windows' maximum, writes the previous step to a
per-user recovery record (`%LOCALAPPDATA%\Multitap\Host\display-scale.state`)
before the first change (no record, no change) and applies it
(DisplayConfigSetDeviceInfo, type -4). The scale is applied again after every
resize restart; requests that arrive during a resize are applied once it has
finished. When the session ends the recorded step is put back; a record left
by a crash is restored by the next stream on that monitor. No registry,
policy or security setting is written directly, and a failure never affects
the stream. These DisplayConfig types are what Windows Settings uses; they are
not a documented public API.

**Independent outputs (display-scale-outputs-v1).** The Host advertises
`displayScaleOutputsProtocol:'display-scale-outputs-v1'` beside
display-scale-v1. A tracks client sends it together with
`displayScaleProtocol` (and optionally `displayScale`); the marker without
both or without tracks is 400 `invalid_display_scale`. The same
`display.scale` request then applies to every owned output: each is clamped by
Windows on its own, recorded in the same per-user record (keyed by monitor),
applied again after every track restart and put back at the end. The result
arrives on the track socket as `display.scale.applied` whose summary fields
(`ok` only when every output is, the first failing output's `code`, output
`'0'`'s `scale`, the largest `maximum`) are followed by
`outputs:[{"id":"0","ok":true,"scale":175,"maximum":175,"code":0},{"id":"1",...}]`
(exactly these fields, ids `'0'`/`'1'` once each). The Windows client shows one
value only when every monitor really uses it, otherwise each monitor's value,
and asks for its chosen scale again when it reconnects.

**Android.** With the grant the app streams the screen's own pixels (a
portrait screen beyond 2160 rows needs stream sizes, otherwise an exact half)
and asks for a scale (화면 배율: 자동 from the display's measured density, or a
fixed step). Without it, it uses a whole-number fraction of the screen's
pixels. Changing the scale with the grant sends only `display.scale`, no
resize.

## Cursor separation (cursor-v1)

For single-output streams. Without it the Host composes the cursor into the
video, so every pointer move changes the picture and the encoder codes up to
60 frames/s for the cursor alone. With it the Host leaves the cursor out of
the video and sends its shape, visibility and (rarely) position as small
binary records; the client shows the remote shape as its real local Windows
cursor, so pointer movement is local and produces no video frames.

**Negotiation.** Host capability and connect field `cursorProtocol:'cursor-v1'`
(stream; malformed: 400 `invalid_cursor_protocol`). Granted for a single
output whose Host advertises it; independent outputs need cursor-tracks-v1
(below). Without the grant the session keeps the composed cursor.

| Client | Host | Broker | Cursor |
|---|---|---|---|
| released | any | any | composed in the video |
| cursor-v1 | released | any | composed (never requested) |
| cursor-v1 | cursor-v1 | released | composed (capability stripped) |
| cursor-v1 | cursor-v1 | cursor-v1 | separated, local cursor |
| cursor-v1 | cursor-v1 | cursor-v1, tracks-v1 without cursor-tracks-v1 | composed (not granted) |

**Wire.** Host -> relay -> client binary messages with the 12-byte media
header: byte 0 = **3**, byte 1 = 0, bytes 2-3 = the media epoch exactly as
video, bytes 4-11 = the capture tick's PTS. The payload is exactly one
little-endian record:

| Shape record | Bytes |
|---|---|
| 0 | `1` |
| 1 | format: `1` colour = 32-bpp BGRA as the Windows cursor stores it (alpha when present) plus a 1-bpp AND mask; `2` monochrome = 1-bpp AND mask rows followed by 1-bpp XOR mask rows |
| 2-3 | zero |
| 4-7 | shape id, 1..2147483647, strictly increasing within one session (across epochs) |
| 8-9, 10-11 | width, height: 1..256 source pixels |
| 12-13, 14-15 | hotspot x < width, hotspot y < height |
| 16.. | mask: rows of `((width+31)/32)*4` bytes, top-down, `height` rows (colour) or `2*height` rows (AND then XOR); bits past `width` zero |
| .. | colour only: `width*height*4` BGRA bytes, top-down |

The payload length is exactly `16 + stride*rows (+ width*height*4)`.

| State record | Bytes |
|---|---|
| 0 | `2` |
| 1 | flags: bit 0 visible, bit 1 position present; other bits zero |
| 2-3 | zero |
| 4-7 | shape id: visible -> nonzero and <= the last shape id of this session; hidden -> 0 |
| 8-11, 12-15 | int32 x, y: with bit 1 the remote hotspot in source pixels (0 <= x < sourceWidth, 0 <= y < sourceHeight); otherwise 0 |

A state is exactly 16 bytes. A hidden state may carry a position (an
application that hides the cursor and re-centres it). The native Windows
formats are kept on purpose: the client recreates the identical cursor with
`CreateIconIndirect`, so alpha, AND-mask transparency and true XOR inversion
(I-beam, inverted cursors) are drawn by Windows against the remote picture.

**Host.** In a granted session no capture path composes the cursor, so
cursor-only movement leaves the frame, `FrameEncodePolicy` and lossless tiles
unchanged. The capture tick reads `GetCursorInfo` once; a changed handle (and
once per second the same handle, for an in-place scheme change) is read with
`GetIconInfo`/`GetDIBits` in the native format, hashed and cached (at most 32
live shapes, LRU). Animated cursors send their current frame. The shape has
the size Windows shows on that output, which is not always the size of the
cursor's own bitmap: Windows scales a cursor for the monitor it is on, by the
monitor's DPI over the DPI the cursor was made for. The system cursors are
sent at the nominal cursor size of the output's scale (32 pixels at 100 %, 48
at 150 %, 64 at 200 %; `CopyImage` makes that size as Windows does, from the
cursor's resource when a reload has exactly that size and kind, and by
stretching the cursor itself otherwise: at 150 % the built-in I-beam and cross
reload as their 32-pixel monochrome resource whatever size is asked), a cursor
of a window Windows scales itself (DPI unaware, or system DPI aware at another
DPI) by the same ratio, and a per-monitor DPI aware program's own cursor as it
is. A shape pixel therefore stays one source pixel for every client. Visible means
`CURSOR_SHOWING`, not `CURSOR_SUPPRESSED`, a non-null handle and a hotspot
inside the captured rectangle. A cursor that cannot be represented (no bitmap,
larger than 256 pixels, unreadable) is composed into the video as before and
reported hidden, so there are never zero or two cursors. Nothing is sent
before the first key frame of a capture epoch; a shape always precedes a state
that names it; a new epoch re-sends the current shape with a new id. A
position is sent only when the remote position differs by more than 2 pixels
from where the last injected pointer event put it (application warp,
ClipCursor, console input), has been stable for two capture ticks, no input
was injected in the last 50 ms and at least 100 ms passed since the previous
position. Bounds: at most 10 shape records/s, states coalesced at least 25 ms
apart, at most 50 cursor messages/s. `stream.stats` adds
`cursor:{protocol:'cursor-v1', shapes, states, warps, composed}`.

**Relay.** Kind 3 is accepted only from the Host of a granted, ready session:
a malformed record, a non-increasing shape id, a visible state naming an id
above the last shape, or a position outside the last `stream.info` source size
drops the Host channel as `invalid_media`; more than 100 cursor messages or
4 MiB of cursor payload per second drop it as `host_rate_limit`. Well-formed
records of an ungranted session (a retired worker's packets in transit), of a
stale epoch, during a resize or before the epoch's first video key frame are
discarded silently. Cursor records are never counted as video.

**Client.** `RemoteSession` accepts kind 3 only for a granted single-output
connection (otherwise `invalid_stream_message`), with the epoch rules of media,
and hands each record to the native runner (method `cursor`); after layout
changes it reports the picture geometry (`cursorView`). The native presenter
validates every record again, caches up to 64 shapes and scales a shape by the
picture's physical width per source width. It shows the remote shape only
over the picture while the remote view owns input and the remote cursor is
visible; everywhere else (toolbar, letterbox, other windows, after focus loss)
the local cursor applies unchanged, and a hidden remote cursor or a shape the
client no longer has keeps the cursor hidden over the picture. A position
record moves the local pointer only while presenting, with the pointer inside
the picture and no local mouse movement in the last 50 ms.

**Interaction with input-latency-v1.** A pointer move no longer changes a
frame, so an injected move becomes the frame-tag candidate only while a
button is held (a drag). Buttons, wheel and key presses are tagged as usual.

### Independent outputs (cursor-tracks-v1)

Without it a tracks session composes the cursor into the video of the output
it is over, so the cursor moves only when that output sends a frame. With it
the cursor is separated as above. The Host advertises
`cursorTracksProtocol:'cursor-tracks-v1'` beside cursor-v1; a client sends both
markers only with tracks-v1 (the tracks marker without cursor-v1 or without
tracks is 400 `invalid_cursor_protocol`).

The worker then composes the cursor into no output (an unrepresentable cursor:
into the output it is over, reported hidden). Visible means the hotspot is
inside any owned output. Records are the cursor-v1 shape and state records,
never with a position, in a TVT1 envelope of their own: kind 3, flags 0,
connector 255, the current topology epoch, track epoch 0, the tick PTS and the
payload length. Nothing is sent before every output's first key frame of a
topology; a new topology re-sends the current shape under a new id. The relay
applies the cursor-v1 rules on the track socket: a malformed record or
envelope, a position, a non-increasing shape id or a state naming an unsent id
ends the session (`invalid_track_media`); more than 100 messages or 4 MiB per
second end it as `tracks_host_rate_limit`. The Windows client shows each
output 1:1 on its own monitor, so the shape keeps its pixel size and hotspot on
both.

| Client | Host | Broker | Two monitors |
|---|---|---|---|
| released | any | any | composed in the video |
| cursor-tracks-v1 | released | any | composed (capability absent) |
| cursor-tracks-v1 | cursor-tracks-v1 | released | composed (capability stripped) |
| cursor-tracks-v1 | cursor-tracks-v1 | cursor-tracks-v1 | separated, local cursor on both monitors |

### Cursor echo (cursor-echo-v1)

For 마우스 잠금 on a single output. The client moves the VM's cursor by
relative input (a virtual USB mouse or `moveRelative`), so the VM's own
pointer acceleration decides where it goes, and the warps above (at rest, at
most 10/s) cannot keep the local pointer on it while it moves. With this grant
the Host reports the VM's real position as it changes and the client holds its
pointer there.

**Negotiation.** The Host advertises `cursorEchoProtocol:'cursor-echo-v1'`
beside cursor-v1. A client sends the connect field only together with
`cursorProtocol` (the Windows client also with `relativeMouseProtocol`);
otherwise 400 `invalid_cursor_protocol`. Granted only with cursor-v1, without
tracks.

**Request.** Client -> broker `{"type":"cursor.echo","on":true|false}`,
exactly these fields; forwarded as `{type:'cursor.echo', sessionId, on}` only
in a granted session (otherwise the session ends with `invalid_input`). The
service keeps only the latest request for its worker.

**Host.** While asked, the worker reads `GetCursorInfo` every 2 ms on its own
high-resolution timer thread and sends each new position at once as an
ordinary state record (the last visibility and shape id, bit 1 set). Never two
within 1.5 ms (at most 667/s), not counted in the 50/s budget of the other
records. The capture thread and the poller hand records on under one lock, so
a state never precedes its shape. It stops on `on:false`, at the session's end
and with the capture; a resize restart of the same session keeps it.
`stream.stats` adds `echoes` to `cursor`.

**Relay.** A granted session may carry 1,500 cursor messages per second; all
other cursor-v1 rules apply.

**Client.** A hand-over in a granted session pins the pointer on one pixel
(`ClipCursor` 1x1) and moves it to each reported position mapped into the
picture; Raw Input keeps reporting this PC's motion. Every release sends
`on:false` and restores the normal clip.

### Cursor in the video (cursor-compose-v1)

For 마우스 잠금. The echo's pointer arrives one round trip after the move, the
picture later as video, so the two can be out of step. With this grant the
VM's cursor is drawn into the video, and cursor and picture arrive in the same
frame (the approach Moonlight-style game streaming takes). A client granted
both uses this one; the echo remains the fallback.

**Negotiation.** As cursor-echo-v1: the Host advertises
`cursorComposeProtocol:'cursor-compose-v1'`; the client sends it only with
`cursorProtocol` (the Windows client also with `relativeMouseProtocol`).
Granted only with cursor-v1; for independent outputs only with
cursor-tracks-v1 and a Host that advertises `relative-mouse-tracks-v1` (the
output the cursor is over composes it, and the request travels on the track
socket).

**Request.** `{"type":"cursor.compose","on":true|false}`, exactly these
fields; forwarded as `{type:'cursor.compose', sessionId, on}` only in a granted
session.

**Host.** While asked, every capture tick draws the cursor into the video as
Windows shows it: the size and hotspot of the cursor channel's shape decision
(the output's scale for the system cursors, an application's own cursor at its
own size), drawn from a copy Windows makes at that size (`VideoCursor` in
`cursor_channel.hpp`), never the session's fixed `SM_CXCURSOR`. The cursor
channel reports it hidden (as for an
unrepresentable shape); resting positions still leave as hidden states with a
position. When it ends, the real state (a new shape first) follows at the next
tick. It ends with `on:false`, the session and the worker; a resize restart of
the same session keeps it. No new record and no other bound.

**Client.** A hand-over parks the pointer on one pixel (Raw Input keeps
reporting), shows no cursor of its own over the picture and sends `on:true`;
every release sends `on:false`, moves the pointer to the VM's last resting
position and presents the separated cursor again.

## Input latency measurement (input-latency-v1)

For single-output streams. It measures (1) client input -> Host injection and
(2) client input -> the first changed video frame after that injection,
decoded and handed to the texture. No key code, coordinate or other input
content appears in any report or log; only sequence numbers, durations and a
video PTS.

**Negotiation.** Host capability and connect field
`inputLatencyProtocol:'input-latency-v1'` (malformed: 400
`invalid_input_latency_protocol`); granted only without tracks. Not granting
means the session runs unmeasured.

**Client -> Host.** A sampled `input` gets one extra field `sample` (integer
1..2147483647, strictly increasing). The client samples at most one discrete
input (button, key press, wheel) per 100 ms and one move per 250 ms, with at
most 16 unacknowledged. It never samples a key release or a press of
Shift/Ctrl/Alt/Windows (they show nothing by themselves) and always samples
the release of a sampled button press (a click's result follows its release).
The message is otherwise unchanged. The relay accepts `sample` only on `input`
of a granted session, requires it to increase, and above 20 samples/s
forwards the input without its `sample`.

**Host.** Session0 stamps a private `latencyReceivedUs` (QueryPerformanceCounter
microseconds, comparable between the service and its worker) on the copy it
forwards. The worker injects the input unchanged and reports back; Session0
turns that, immediately before its WebSocket write, into
`{type:'input.ack', sessionId, sample, ok, injectUs, holdUs}`: `injectUs` =
injection call returned - Session0 receipt, `holdUs` = this write - Session0
receipt. Private messages never leave the Host.

**Frame tag.** A successful injection becomes the candidate for the next
capture that begins after it; a later injection replaces an older candidate.
Only inputs that can change the picture by themselves are candidates: key
presses other than Shift/Ctrl/Alt/Windows, button presses and releases, wheel
steps, and moves when the cursor is in the video or a button is held. The
first frame whose content actually changed (`FrameEncodePolicy`
`contentChanged`) is assigned; immediately before that frame's video packet
the worker sends `{type:'input.frame', sessionId, epoch, sample, pts}`. A
successful unsampled button change or committed text drops a pending candidate
that has not reached its frame (the next change may be that input's).

**No visible change.** An input that changes nothing (a key that does nothing,
a wheel step at the scroll limit, a click on the empty desktop) would otherwise
be credited with the next unrelated change, such as a caret blink. The Host
therefore matches only within 500 ms (`inputLatencyFrameWindowUs`); a
candidate without a changed frame by then is dropped and counted as
`expired`. It also recognises a slow periodic rhythm that no input caused:
changed frames captured while no input was injected for the previous 300 ms
are kept (five at most, 20 s); with at least three whose shortest gap is at
least 100 ms and whose other gaps are whole multiples of it (30 ms tolerance),
a changed frame on the next beat is not credited to the pending candidate and
is counted as `ambient`. Typing never counts as a rhythm; video or other fast
changes are not filtered. Both counts appear in `stream.stats`
`inputFrame:{samples, ..., expired, ambient}` (last 30 s, at most 64 events).
After them come `arrivedSamples` and `arrivedUnknown` (tagged inputs with
and without the arrival time of the newest WGC frame the changed tick took,
stamped in its FrameArrived on the QPC clock) and, when `arrivedSamples` is at
least 1, `injectToArrivedP50Ms/P95Ms` and `arrivedToCaptureP50Ms/P95Ms`
(injection -> that arrival, arrival -> the tick's start; 0 when the frame
arrived during the tick). Clients before these members ignore them.
The single-output worker's `stream.stats` also carries `captureBackend`
(`gdi`, `wgc-d3d11`, `wgc-warp`), for WGC `captureMinInterval` (boolean), and
in `stall` the window's skipped ticks by reason (`backgroundTicks/Ms`,
`secureHoldTicks/Ms`, `secureNoticeTicks/Ms`, `secureHelperTicks/Ms`,
`follows`, `followMs`), `overshootMaxUs`, `tailMaxUs` and, in a worker,
`pipeWriteMaxUs` (apps/windows_host/src/capture_loop_stats.hpp). The relay
forwards them unchanged; all are observational.
A rising `expired + ambient` with a flat percentile is not a latency
regression.

**Relay validation.** Exact keys; a different `sessionId` is ignored (a
retired worker); an unnegotiated session, a sample never forwarded or
durations out of range (`0 <= injectUs <= holdUs <= 10 s`) drop the Host
channel as `invalid_control`. Each sample is acknowledged at most once. Tags
are forwarded only while the stream is ready, no resize is pending, the epoch
matches and samples increase.

**After the encoder (frame-timing-v1).** The broker adds
`inputFrameTimingProtocol:'frame-timing-v1'` to a measured session's
`session.start`; tags then carry three more host-clock integers (0..10 s):
`captureUs` (injection -> capture tick of the changed frame), `encodeUs` (that
tick -> encoder output) and `queueUs` (encoder output -> this tag's write),
all three or none. Host `stream.stats` adds
`inputSend:{samples, queueP50Ms, queueP95Ms, writeP50Ms, writeP95Ms}`, the relay
adds `relayForward:{samples, p50Ms, p95Ms}` (the tagged packet -> the client
socket accepted it).

**Client.** Per acknowledged sample, `input->host = (round trip - holdUs) / 2 +
injectUs`. For a tag the next video packet with that PTS is watched until the
engine hands its frame to the texture; `input->frame = (push completed - input
sent) + queued->texture`. Per input the client also derives `inputTransfer`
(tag arrival -> packet arrival) and `inputDownlink` (packet arrival - send -
uplink estimate - the tag's Host durations). The statistics dialog shows p50/p95
over the last 64 samples within 30 s as `입력→호스트 적용`, `입력→화면 표시`,
`호스트 수신→적용` and `입력 확인 왕복`; `측정 안 함` when not granted.

| Quantity | Status |
|---|---|
| Client send -> ack received (round trip) | measured, client clock |
| Host receipt -> injection call returned (`injectUs`) | measured, Host QPC |
| Host receipt -> ack write (`holdUs`) | measured, Host QPC |
| Client -> Host one-way network and relay | **estimated** as (round trip - hold) / 2; assumes a symmetric path |
| Client input -> Host injection | **estimate** = one-way estimate + `injectUs` |
| Client send -> tagged frame handed to texture | measured on the client clock; a proxy |

Limits: the origin is the moment `RemoteSession` sends the message, so the
pointer coalescer (up to 16 ms for moves) and earlier dispatch are excluded.
SendInput returning is not the application having processed the input. The
acknowledgement travels behind video, which the estimate halves. The first
changed frame can be an unrelated change, and Windows Graphics Capture may
deliver a frame composed shortly before the injection; both under-report.
Compositor and monitor scan-out are excluded. Lossless-tile republishes are
not tagged, and independent outputs are not measured.

## Lossless tiles (tiles-v1)

In band; no broker or relay change. A client whose native engine composites
tiles sends its ping nonces as `lt1-<n>`; the Session0 service still answers
the ping and forwards `stream.lossless` to its worker, and a track socket
delivers the ping to the worker directly. Only then does the Host send tiles-v1
payloads (`TSL1` magic) inside ordinary non-key kind-1 media packets at PTS
T-1 before the tick's video frame T, which every relay, Dart and native gate
forwards unchanged (PTS still strictly increasing per track). Clients that do
not opt in never receive them; Hosts without tiles only answer the ping. Wire
format, invalidation rules and measurements:
[lossless-tiles-design.md](lossless-tiles-design.md). While 마우스 잠금 holds
the mouse the client sends `lt0-<n>` instead (at once, and in every ping until
the release): the Host drops every tile with its next video frame and sends
none until the next `lt1-`.

Marks after the prefix, in this order, each read only by a Host that knows it:
`m` (the client takes moves), `r` (its tiles are poisoned: start them again),
`k` (it takes a `TSL2` packet, which names the packet it follows). After a
udp-media-v1 LOSS a Host that saw `k` sends such a packet in front of its
answer; it drops only the tiles the lost packets touched, and the client keeps
the rest (tiles-keep-v1).

The Host also rests the tiles by itself while the whole picture keeps moving
(motion-rest-v1, `apps/windows_host/src/tile_motion.hpp`): a tick that wants
tiles reads its picture back to the CPU, which a picture that changes almost
everywhere pays for nothing. After two seconds in a row in which at least 40
pictures a second changed over at least 60 % of the picture on average (as the
tiles compared them) and no pane scrolled as a move, it drops every tile with
its next video frame and encodes from the GPU; one second with fewer than 15
changed pictures resumes the tiles on the same sequence. A video beside a
document (half the picture) keeps the tiles. While they rest the Host does not
measure how much of the picture changes (a readback for it would make that
tick late), so a part that keeps changing 15 times a second or more keeps the
rest until it stops. The client sees what
it sees after `lt0-` and `lt1-`. The Host records each change as hostAction
200 stage 253 (error 1 began or 2 ended, plus the stream's count of rests << 8;
at most one record in 10 s besides the first).

## Clipboard

Local PC <-> VM sharing with the ordinary Ctrl+C/Ctrl+V and context-menu copy
and paste, subject to the administrator's per-assignment permissions:
`textToRemote`, `textToLocal`, `filesToRemote`, `filesToLocal`, all default
denied and enforced by the relay on every message
(`server/src/clipboard.mjs`).

### Channel

- Offered for a stream session whose Host advertises `clipboard:true` and
  whose assignment allows any direction. The connect response then carries
  `clipboardWebSocketUrl` (`/api/v1/sessions/:id/clipboard`, Bearer) and
  `session.start` carries `clipboardUrl`
  (`/api/v1/hosts/sessions/:id/clipboard`, the VM's current Host token). Both
  stay bound to the same live session and assignment; one socket per role.
- JSON text only, at most 256 KiB per message. The relay keeps chunks in
  memory and never writes clipboard data. Losing a permission closes the pair
  (`clipboard_policy_changed`).
- Only the Host's interactive worker accesses the VM clipboard; the service
  forwards the channel over its private pipe.
- When both peers are attached the relay sends each
  `clipboard.ready {sessionId, protocol:'clipboard-v1', limits, ...}`. The
  `limits` object depends on the profiles both peers announced (below).
- `clipboard-redial-v1`: a streaming session keeps its clipboard for as long
  as it lives. It is each side's own rule, with no negotiation.
  - The relay answers a dial of the session's own authenticated peer that
    cannot pair: 401 the session is over for this peer; 403 never in this
    session (the clipboard was not granted to it, or its grant was narrowed);
    503 not at this moment (the Host's clipboard is not ready, a side's
    session socket is not open, the stream is away). A new dial of a role the
    relay still holds replaces that pair (both old sockets end with
    `clipboard_transport_closed`), and the new pair passes every check of a
    first one.
  - The client and the Host dial a fresh pair after 1, 2 and 4 s, then every
    15 s. A pair that stayed ready for 10 s starts the count again; one that
    got ready and fell at once does not. Nothing is dialled while the stream
    is away (session-resume-v1, host-resume-v1); the resumed stream starts
    from the first delay.
  - "Not now" for both: a dial that got no answer (the network, a TLS
    handshake, a timeout), the statuses 401, 408, 409, 429, 502, 503 and 504
    (401 and 409 are what brokers before 1.2.41 answered), the `/healthz`
    probe that precedes every dial of a plain-HTTP server when it got no
    answer or one of 408, 429, 502, 503 and 504 (any other failure of that
    probe is final), and a pair that ended with `clipboard_transport_closed`,
    `clipboard_pair_timeout`, `clipboard_timeout`, `clipboard_stream_away` or
    `clipboard_unavailable`. Final for the session: 403, any other status, a
    narrower grant (`clipboard_policy_changed`), a protocol failure, an
    overflow of the Host's queue, a failed cleanup of the client's native
    clipboard, and for the client an upgrade that broke the WebSocket
    protocol (the Host cannot tell that from a dial that failed, and dials
    again).
  - The client says "reconnecting the clipboard" once the 15 s dials begin
    and "connected again" when a pair is ready; "sharing stopped" only for a
    final end. A paste or a copy of files somebody waited for when the pair
    ended does not go on in the next one: the client says so once, at once,
    also when that pair is ready within seconds, and with the next picture
    when the whole session fell. A dial that failed exactly as the one before
    writes no second diagnostic row (clipboard action 3, `error` 5, `stage`
    = the HTTP status).

### Transfers

`clipboard.begin` (the manifest) -> `clipboard.chunk {index, offset, data}`
(canonical base64) acknowledged with `clipboard.chunk.ack` ->
`clipboard.item.end` with the item's SHA-256, acknowledged with
`clipboard.item.ack` -> `clipboard.commit` -> the receiver publishes and
answers `clipboard.applied` -> the relay sends `clipboard.complete` to both.
`clipboard.read {requestId, format?}` from the client asks the Host for its
clipboard; with `format` (`text` or `files`) the answering `begin` must belong
to that permission class. `clipboard.cancel` and `clipboard.error {reason}`
end a transfer.

Text is UTF-8 on the wire and CF_UNICODETEXT at the Windows ends. Files use
safe leaf names, arrive as regular files in a protected per-user transfer
folder (marked as Internet-zone content) and are published as CF_HDROP. One
transfer at a time per pair; 30 s idle ends it. Cancellation before commit
removes provisional files and keeps the previous clipboard; once the commit is
forwarded an interruption reports `clipboard_commit_uncertain`, and no
rollback is promised. Completed files survive disconnects; the per-user store
expires completed transfers after 24 hours during a later transfer and keeps
at most 16 GiB, never touching unrelated files or paths that are still on the
clipboard.

### Profiles

Each profile builds on the ones above it. A peer announces a profile with a
header when it opens its clipboard socket; the relay applies a profile only
when both peers announced it and every profile below it. Any other pairing
keeps its previous `limits` object byte for byte: a released peer receives the
released numbers exactly, and a newer peer paired with a released one receives
the released numbers plus `maxTextBytes` and `limitsProfile:2`, so it refuses
what the other side could not take before sending anything.

| Profile | Header (each peer) | `clipboard.ready` adds | What changes |
|---|---|---|---|
| released | - | `{chunkBytes:32768, maxFiles:128, maxFileBytes:256 MiB, maxTotalBytes:512 MiB, maxTextUnits:32768}` | text and flat file lists; 32 KiB stop-and-wait; 15 min per transfer |
| limits v2 | `X-Multitap-Clipboard-Limits: 2` | `limitsProfile:2`, 4 GiB per file, 8 GiB per transfer, 1 MiB text | peer reasons `clipboard_limits_exceeded`, `clipboard_disk_full`, `clipboard_file_locked` (an older recipient gets `clipboard_transfer_failed`, `clipboard_write_failed`, `clipboard_file_unavailable`); a file transfer is refused up front when the volume cannot hold it plus 64 MiB; 6 h per transfer |
| formats | `X-Multitap-Clipboard-Formats: 2` | `formatsProfile:2`, `chunkBytes:46080`, `maxEntries:10000`, `maxDepth:32`, `maxPathChars:160`, `maxRichBytes:8 MiB`, `maxImageBytes:256 MiB`, `maxImagePixels:64000000`, `windowUnits:32`, `windowBytes:1 MiB` | rich text, images, folder trees, sliding window, virtual-file sources |
| paste-pull | `X-Multitap-Clipboard-Pull: 1` | `pullProfile:1`, `maxOffers:2` | large file copies are offered and pulled when pasted |
| scale | `X-Multitap-Clipboard-Scale: 1` | `scaleProfile:1`, `maxFiles:200000`, `maxFileBytes`/`maxTotalBytes` 2^53 - 1, 64 MiB text and HTML, `maxEntries:200000`, `maxDepth:512`, `maxPathChars:1024` | no size limits, long paths, precise reasons, throttling instead of ending |
| on-paste | `X-Multitap-Clipboard-OnPaste: 1` | `onPasteProfile:1`, `pushTextBytes:1048576`, `pushImageBytes:8388608` | a copy is silent; files move only when pasted |
| pull queue | `X-Multitap-Clipboard-PullQueue: 1` (needs on-paste) | `clipboardPullQueue:'pull-queue-4-v1'` | up to 4 outstanding pulls per requester |
| settled | `X-Multitap-Clipboard-Settled: 1` (needs on-paste and clipboard-sync-v1) | `clipboardSettled:'text-image-250-v1'` | text and image changes are announced only after 250 ms of quiet |
| intent | `X-Multitap-Clipboard-Intent: 1` (needs settled) | `clipboardIntent:'text-image-pending-v1'` | `clipboard.intent` and watch epochs |
| deferred manifest | `X-Multitap-Clipboard-Deferred: 1` (needs on-paste) | `clipboardDeferred:'manifest-on-paste-v1'` | a large copy is announced without its list; the list is walked when it is pasted |

### Automatic sharing (clipboard-sync-v1)

The connect field `clipboardProtocol:'clipboard-sync-v1'` (stream only;
anything else is 400 `invalid_clipboard_protocol`) asks for automatic sharing;
it is enabled when the Host advertises `clipboardSync:true`. The response
echoes `clipboardProtocol` and `clipboardSync`, and both peers'
`clipboard.ready` carry the session's `clipboardPolicy` and `clipboardSync`.

- While the remote view is active the client sends
  `{type:'clipboard.watch', sessionId, enabled}` (with the intent profile also
  a rising `watchEpoch`); enabling needs a to-PC permission. Local copies are
  sent by the client.
- The Host announces its copies with `{type:'clipboard.changed', sessionId,
  sequence}` (with `settled:'text-image-250-v1'` and `watchEpoch` in those
  profiles), only while watched. While another desktop is in front (a UAC
  prompt, Ctrl+Alt+Del) the Host stops listening and looks again every
  500 ms; a copy made before it listens again is announced then. The relay
  forwards at most one announcement per 100 ms, the latest; the client then
  fetches the content with
  `clipboard.read`, which in the settled profile may carry `expectedSequence`
  and `textImageOnly` (and `watchEpoch` with intent) to bind the read to the
  announced copy.
- A copy can change the clipboard several times in a row (an application
  publishing in steps, delayed rendering). The Host announces once, after
  250 ms of quiet for text and images and 80 ms for files. With the intent
  profile it also sends `{type:'clipboard.intent', sessionId, sequence, kind,
  watchEpoch}` (`kind`: `text`, `richtext`, `image` or `other`) as soon as it
  sees a copy, before the quiet period ends.
- A newer copy on either side cancels an automatic transfer that has not
  reached its commit; a transfer the user started is never cancelled.

### Formats profile

**Permission mapping** (the administrator permissions are unchanged):

| Format | Wire `format` | Permission |
| --- | --- | --- |
| plain text | `text` | text |
| text with HTML and/or RTF | `richtext` | text (the formats are parts of the text) |
| image (bitmap) | `image` | files (binary content, like a file) |
| files | `files` | files |
| folders / files and folders | `tree` | files |

A formats peer paired with an older one sends plain text and flat file lists
only, and the relay treats `richtext`, `image` and `tree` on such a pair as
`clipboard_invalid_message`.

**Manifests** (`clipboard.begin`):

- `richtext`: `items:[{kind, size}...]` with `kind` in the fixed order `text`
  (always first, UTF-8, within the text limit), `html` ("HTML Format", UTF-8,
  at most the rich limit) and `rtf`. The peer is not trusted: the receiver
  publishes CF_UNICODETEXT and a *sanitised* `HTML Format` only. A
  conservative tokenizer re-serialises the HTML (allow-listed elements and
  attributes; no script, style, object, embed, frames, forms, svg, math, link,
  meta, base, comments or event handlers; URLs only `http`, `https`, `mailto`
  (href) or `data:image/png|jpeg|gif|webp` (img src), judged after entity
  decoding and whitespace stripping, so UNC, protocol-relative, `file:`,
  `javascript:` and `ms-*:` links and CSS `url()` are removed; `SourceURL` is
  dropped) and rewrites the header offsets. Only the fragment is kept, with one
  exception: a fragment that begins with a table's row, cell or section (a
  spreadsheet's cells: their `<table>` stands in front of the mark) gets the
  innermost table still open there, sanitised like the rest, and for a cell its
  row; a plain `<table>` when nothing is open there. The sender sanitises too,
  and sanitising twice changes nothing. `rtf`
  stays in the manifest for compatibility but current peers never send it, and
  a received RTF item is verified and dropped (RTF can embed OLE objects and
  fetch external content). The HTML header (`Version`, `StartHTML`,
  `EndHTML`, `StartFragment`, `EndFragment`, optional selection offsets) is
  checked on both sides; HTML that does not validate is not sent (the sender
  sends the text), and HTML that arrives invalid fails the transfer without
  touching the clipboard.
- `image`: `items:[{kind:'png', size, width, height}]`, at most 64,000,000
  pixels (sides up to 65,535) and 256 MiB of PNG. The sender reads CF_DIBV5 /
  CF_DIB (BI_RGB 1-32 bit, BI_BITFIELDS, V4/V5 headers; alpha only where the
  header declares an alpha mask) and encodes PNG with WIC, or sends an
  existing "PNG" format as is when it is a plain PNG within the bounds. The
  receiver decodes it with WIC, checks the size against the manifest and
  publishes "PNG", CF_DIBV5 (32-bit, straight alpha) and CF_DIB (24-bit,
  transparency composited over white). An image is sent only when the
  clipboard has neither files nor allowed text.
- `tree`: `entries`, `files`, `bytes`, `tops`, `skipped`, then
  `clipboard.entries {start, entries:[{path, kind, size, attrs}]}` pages (at
  most 256 entries each). `path` uses `/`; every component passes the same
  leaf rules as file names (no `..`, absolute, drive, UNC or device paths, no
  `\`); `kind` is `file` or `dir` (empty folders are kept); parents come first;
  no case-insensitive duplicates; `attrs` is a subset of
  read-only/hidden/system/archive (0x27). Declared counts and sizes must be met
  exactly. Data items are the files, addressed by their ordinal among files
  (`index`), so any file can later be addressed on its own. Symbolic links,
  junctions and other reparse points are neither followed nor sent; `skipped`
  counts them. A repeated top-level name from different folders is renamed
  ("name (2).ext") by the sender. The receiver recreates the tree in a new
  private transfer folder, keeps a receipt that lists every entry so expiry
  removes exactly what was received, and publishes the top-level items as
  CF_HDROP.

**Sliding window.** A formats pair may have up to 32 units (a chunk or an item
end) and 1 MiB of chunk data unacknowledged; chunks are at most 45 KiB (46,080
bytes) because the Host's private pipe frames stay below 64 KiB. Throughput
comes from the window, not the chunk size. Acknowledgements are cumulative:
`clipboard.chunk.ack {index, offset}` releases a chunk and every earlier unit,
`clipboard.item.ack {index}` everything up to a verified item end. A receiver
acknowledges after four chunks or 128 KiB and always at an item end. The relay
closes the pair with `clipboard_out_of_order` for a unit beyond the window, an
acknowledgement that names no pending unit, or a commit while units are
pending; after a cancel or error it drops (bounded) the messages of that
request still in flight. Such pairs may move 2,048 messages and 64 MiB per
second; all pairs together 96 MiB per second, and crossing that ends (or, on a
scale pair, slows) the pair that used the most.

### Paste-pull profile

Like RDP and AnyDesk: copying a large set of files or folders announces only
its manifest, and the bytes cross when the user pastes, only for the files the
paste reads. Offers and pulls on a pair without the profile are
`clipboard_invalid_message`.

**Push or offer.** A copy of files and folders is offered when it holds more
than 16 MiB of file data or more than 256 entries; anything smaller is pushed
(CF_HDROP), so a quick copy still pastes into any application. Text, rich text
and images are never offered in this profile.

**Offer.** `clipboard.offer {requestId, format:'tree', entries, files, bytes,
tops, skipped}` followed by `clipboard.entries` pages, like a tree manifest,
with every entry also carrying `mtime` (milliseconds since 1970). The client
sends it unprompted; the Host sends it as the answer to `clipboard.read`. The
receiver publishes its OLE data object and answers `clipboard.applied`; the
relay then sends `clipboard.complete`. The offer stays valid after that: the
relay and the offering peer keep the latest two offers per direction (older
ones answer `clipboard_offer_expired`) and drop them with the channel. The
oldest offer that no paste is reading goes first. While pastes are reading
every older one (a range within the last 15 minutes), up to four stay; past
that the one read the longest time ago goes. `maxOffers` stays 2.

**Pull.** The receiving peer asks for one file when something reads it:
`clipboard.pull {requestId:'pullc-<n>'|'pullh-<n>', offerId, index, offset}`
(`c` from the client, `h` from the Host, `n` rising per requester). The answer
is the ordinary windowed `clipboard.chunk` stream from `offset`, then
`clipboard.item.end` whose `sha256` covers the delivered range. The receiver
acknowledges as its reader consumes the data, so an unread stream stalls the
sender after one window. One pull is active per pair (with the pull queue,
four per requester, served in order, each with a 4 MiB / 128-unit window;
the queues of the two requesters run beside each other); another request is answered `clipboard_busy` and queued by the requester.
`clipboard.cancel {requestId}` from the requester (stream released, seek,
timeout) or `clipboard.error {requestId, reason}` from either side
(`clipboard_selected_file_changed`, `clipboard_offer_expired` and the usual
peer reasons) ends a pull. The relay checks the profile, the id's letter and
order, that the offer is one of those kept for the other peer, the direction's
files permission, that `index` and `offset` are inside the manifest and the
window rules. A pull idle for 15 minutes (a paused Explorer dialog may wait
that long) is cancelled for both peers; the channel continues.

**Receiver.** Nothing is written to disk. The receiver publishes an OLE data
object with OleSetClipboard (never OleFlushClipboard, which would render every
file) offering `FileGroupDescriptorW` (every entry as a relative path with
attributes, size and write time), `FileContents` (one `IStream` per file),
`Preferred DropEffect` = copy, `ZoneIdentifier` = Internet zone, one DWORD
for every entry of the descriptor (current Windows reads one for each file
without looking how long the block is; never
`UntrustedDragDrop`: it names a URL action, and Explorer then asks about a
"website" inside a drop, or takes the drop and saves nothing), and `IDataObjectAsyncCapability` (Explorer extracts on a
background thread). CF_HDROP is not offered for a pulled offer: it would force
a full download at copy time, so applications that take only CF_HDROP cannot
paste one, which is why small copies are pushed. `IStream::Read` requests
bytes on demand; `Seek` to another position starts a new range there (verified
by its own hash); releasing a stream cancels its pull; a read waits at most
30 s for a byte and then fails with `ERROR_TIMEOUT`; a mismatching range hash
fails the stream with `ERROR_CRC`. The data object lives on an STA thread with
a message loop (the client's clipboard thread, the Host's interactive
clipboard worker). Our own data object is recognised (`OleIsCurrentClipboard`
and the clipboard sequence of the publish) and never announced back.

**Integrity levels.** The Host's interactive worker runs with the logged-on
user's token, for a split-token administrator the linked elevated token (High
integrity, never SYSTEM), while Explorer in the VM runs at Medium, so a
Medium-integrity Explorer calls into a High-integrity data object. Extraction
across integrity levels in both directions was checked with
`tools/clipboard-pull-qa` (`Run-Integrity.ps1`). A read that waits for data
pumps COM calls, and the data is delivered from the channel thread.

The files a person copies or drags in the VM are looked at and opened with that
person's ordinary token all the same. The full one is another sign-in to
Windows: it has neither the drive letters the person connected (a network drive,
`subst`) nor the password typed for a file server, and it opens files that only
an administrator may read. At every start of a worker the service hands it an
impersonation copy of the ordinary token (`worker_token.hpp`
`ordinaryWorkerToken`, with the `worker.service.bind` packet); the worker could
not get a usable one by itself. It is on the thread for each look and each
opening only (`SelectionScope`, `native/windows_clipboard/clipboard.hpp`), never
while OLE is called or messages are let in. What it may not read is refused and
not tried again with the full token. A worker that could not be given the token
goes on without it: the stream is as good as ever, every copy of files is
refused, and the stream's records say so (`hostAction` 200 stage 264). The private transfer folder and everything
received are the worker's own. A standard user's worker and the Windows app run
with the ordinary token already.

**Offerer.** The sender keeps a snapshot of the selected paths with the
identity of every entry (volume serial, file ID, size, last write time) and
opens a file only while a pull reads it, closing it between chunks with
read/write/delete sharing. If the path has gone or names another file, a
same-volume lookup by the copy-time file identity is tried; identity, size and
write time must still match before data is read and before its digest is
returned. A file that no longer matches fails that item with
`clipboard_selected_file_changed`; a file another program holds open for
writing fails with `clipboard_file_locked`; the other items still pull.

Each file costs at least one round trip, so a folder with thousands of tiny
files pastes slowly over a slow link (below the push threshold it is pushed).
Explorer adds the Internet-zone mark (`Zone.Identifier`) to the files it
extracts: on Windows 11 and Server 2025 to those at the top of the copy, not
to those inside a folder, and the files keep their time; on Server 2022 to all
of them, and writing the mark gives each the time of the copy instead of the
one in the list (`tools/probes/times`, 12-26).

### Virtual files as a copy source

Sources that publish only an OLE data object (`FileGroupDescriptorW` +
`FileContents`, no CF_HDROP: zip-folder contents, mail attachments, phone and
cloud shell items) are read on the copying side, so nothing changes on the
wire: the staged items go through the same file and tree capture and the same
push or offer as an Explorer copy. Serving from the live data object was
rejected because a source may release it (or exit) while the peer pulls.

- `native/windows_clipboard` `stageVirtualFiles` / `read` with
  `ReadOptions::virtualFiles`, used only on formats pairs (otherwise a
  virtual-only copy is `unsupported_clipboard_format`). The staged copy lives in
  a new private `source-<32 hex>` folder and is deleted when its last holder
  lets go; folders left by a crash are swept after 24 hours.
- The OLE calls run on a dedicated STA thread, not on the clipboard worker,
  and the Win32 clipboard is released before the object is read. With no
  progress (bytes or items) for 60 s the copy gives up with `clipboard_busy`.
  It stops at once (within about 100 ms) when the clipboard changes
  (`clipboard_changed`) or its caller stops it (`VirtualStageOptions::stop`,
  `clipboard_cancelled`: the Windows app's window closing, or the transfer
  ending while its capture still reads: cancelled, expired, replaced by a
  newer copy, or the clipboard session closing); the part already copied is
  deleted.
- Names are relative paths with `\` or `/`; a trailing separator or a
  directory attribute marks a folder; parents are implied. The whole copy is
  refused when any name is hostile (`..`, drive letters, devices, control
  characters, an unterminated 260-character field, case-insensitive repeats, a
  name used as both file and folder). `FD_FILESIZE` is a hint checked against
  the limits up front; content is always read to its end (IStream preferred,
  HGLOBAL as fallback) under the per-file and total caps. Attributes and write
  times are applied after the content.
- Nothing is sent from a copy that includes an item without `FileContents`, an
  `IStorage` medium, or an object this process published itself.

### Scale revision

Big copies are pulled when pasted and flow-controlled by the window, so their
size costs neither relay memory nor receiver disk, and the earlier caps (4 GiB
per file, 8 GiB per transfer, 128 top-level items, 10,000 entries, 1 MiB of
text) are lifted:

| | limits v2 / formats / pull | scale revision |
| --- | --- | --- |
| file, transfer | 4 GiB, 8 GiB | none (2^53 - 1 bytes) |
| top-level items | 128 | none (the entry guard) |
| entries of one copy | 10,000 | 200,000 (a memory guard, below) |
| text, HTML | 1 MiB, 8 MiB | 64 MiB |
| relative path | 160 characters, names of 240 | 1024 on the wire, 259 can be pasted; names of 255 |
| nesting | 32 levels | 512 (follows from the path length) |
| image | 256 MiB, 64 MP | unchanged |
| transfer duration | 15 min (6 h with limits v2) | none: idle 30 s, a pull idle 15 min |
| rate limit | pair ended above 64 MiB/s | pair slowed to 64 MiB/s |

**Entry guard.** A paste hands Explorer one `FILEGROUPDESCRIPTORW`, 592 bytes
per entry in one block (118 MB at 200,000 entries), which Windows builds for
every `GetData` and which cannot be produced lazily; 200,000 is the largest
list whose descriptor is still reasonable to allocate. The list is kept once
per offer and travels in pages of at most 256 entries.

**Pushed content stays small.** The peers decide with `shouldOffer` (more than
16 MiB, more than 256 entries, a list of long names that would not fit the
48 KiB `clipboard.begin`, or a path above what a descriptor holds); the relay
enforces the same bounds for a pushed tree or file list on a scale pair.

**Paths.** Sources are read through extended-length (`\\?\`) handles
everywhere in `native/windows_clipboard`, so the absolute path of copied files
is limited by Windows (32,767), not by MAX_PATH. Explorer, however, creates a
pasted item at `<destination>\<relative path>` and cannot create one of 260
characters or more. With `IFileOperation` (the engine of an Explorer paste,
measured with a copy test) on Windows 11 24H2:

| Case | Result |
| --- | --- |
| source path 292 characters, relative path 120, short destination | all copied (long source paths are read) |
| source path 400+, relative path 283 | `Top` and the first three folders were created, the file at 327 characters was not: `PerformOperations` returned S_OK with `GetAnyOperationsAborted` true |

A relative path of 260 characters or more therefore cannot be pasted into any
folder and is refused up front, before a byte is sent: by the sender's tree
walk (`PathTooLongError`, after the whole walk so the message names the
longest path), by the Dart session and the relay (`min(profile limit, 259)`),
and by the receiver. 259 is also the size of `FILEDESCRIPTORW::cFileName`, so
an offer's entries are checked the same way. The 1024 on the wire stays as the
bound a future consumer can use.

**Receiver placement (pushed tree).** The transfer folder
(`...\Multitap\ClipboardTransfers\transfer-<32 hex>`) is written through
extended-length names. When every absolute path stays below 260 characters
the top-level items are published as CF_HDROP. Otherwise the same received
content is published as a virtual-file data object (`FileGroupDescriptorW` +
`FileContents`, one `IStream` per local file), so Explorer creates the files
at the paste destination and never sees the long staging path. Its clipboard
sequence is marked as our own so it is not announced back, and the folder is
not expired while it is on the clipboard.

**Precise reasons.** In a scale pair a peer reports the limit it met:
`clipboard_path_too_long`, `clipboard_text_too_large`,
`clipboard_entry_count_limit`, `clipboard_depth_limit`,
`clipboard_image_too_large`. Every other pair is sent
`clipboard_limits_exceeded` (peers downgrade themselves, and the relay does
the same for a peer that sends one anyway). The client turns them into the
Korean message of that limit, for a path with the longest length the PC saw
(`가장 긴 경로 N자, 폴더 안의 경로는 259자까지`). Only a pair without the
revision still prints the sentence that lists every limit. Every size, count,
depth, path, text and image cause maps to its limit reason; locked, full,
busy, changed, denied, unavailable and unsupported causes map to themselves;
anything else is `clipboard_read_failed`, `clipboard_write_failed` or
`clipboard_transfer_failed`, never a limit.

**Durations and rates.** A scale pair has no total duration: a transfer ends
only after 30 s without a message, a pull after 15 minutes. A Host
(1.1.104) sends the files of a paste of the PC from a thread of its own and goes
on taking copies, lists and answers meanwhile; what the PC asks for is answered
in the order it was asked. A copy it announces meanwhile travels behind up to
4 MiB of a file: the 30 s count from the last piece the PC took, for at most five
minutes. A Host before that serves one
transfer at a time, so a copy that reaches it while it serves a paste of the PC
waits there unanswered: the relay and the app count that paste's messages as the
copy's own until the paste ends, and a paste that stops moving no longer covers
it. Above the per-pair
rate (2,048 messages and 64 MiB per second; 96 MiB per second across the
relay) a scale pair is paused until the second is over, so the sender's
window stops it, instead of being ended.

### On-paste revision

A copy is silent: no file byte crosses the relay until a consumer pastes.

- Every file or folder copy is an offer, including an empty file. Text or
  rich text of at most 1 MiB together and PNG of at most 8 MiB may still sync
  ahead silently. Larger text, rich text and images are offered by format:
  `clipboard.offer` carries `format` `text`, `richtext` or `image` and the
  item metadata a `clipboard.begin` would (text size and units, optional HTML
  size, PNG size, width and height). Applying an offer publishes the peer's
  delayed data object; it does not mean the content was downloaded or pasted.
- The consumer's `GetData` or virtual-file stream requests `clipboard.pull` by
  item index with the existing chunk, window and hash rules. Text renders
  CF_UNICODETEXT; rich text also sanitised HTML; an image PNG, DIBV5 and DIB. A
  file set always offers FileGroupDescriptorW/FileContents; a set of at most
  16 MiB and 256 entries whose staged paths stay below MAX_PATH also offers a
  delayed CF_HDROP that stages the files on demand, and further reads reuse
  that copy for up to ten minutes. Rendering runs off the OLE thread while its
  message loop keeps dispatching; cancellation, a newer copy and permission
  or session loss abort waiting renders and active streams.
- On the Windows PC the desktop's text, rich text or image is a placeholder
  until its data has come. A paste waits for data still on its way at most
  5 s and then gets nothing, but the copy stays: its data keeps coming and the
  next paste gets it at once. Pastes in between do not wait again.
- A changed source clipboard retires its offers and sends
  `clipboard.offer.withdraw {requestId:<offerId>}`. The relay accepts only an
  offer owned by that peer; the consumer aborts its reads and empties its
  clipboard only if that exact offer is still current. Source changes while
  serving fail as `clipboard_selected_file_changed`.
- The Host reports an application in the VM that waits for the PC's data as
  `clipboard.paste.waiting {requestId:'wait-N', active}` (no names or
  content). Before Ctrl+V reaches the VM the client waits for its own
  announcement to be applied; it does not prefetch file bytes. A paste of what
  the desktop itself copied last waits for nothing: that copy does not have to
  arrive on the PC first. While files are copied the picture stays usable; only
  a held Ctrl+V keeps later input in its order. If the user
  cancels a PC-to-VM paste between file ranges, the client withdraws that
  offer, so a later paste needs a new copy.
- The client's card follows what is read, not what was announced or listed.
  After the list Explorer may ask about names that exist at the destination, for
  as long as the user takes: nothing is under way then, so the card does not
  come, although the Host still says that a program waits (it takes that back
  1.5 s after the last read, so that many small files are one wait). The next
  read brings the card at once when its time is over. When files have been read it
  goes without a word, because Explorer has the last one. "Transferred" is said
  only of a large text or picture that was read to its end; one that its program
  gave up halfway ends without a word too.

### Deferred manifest (manifest-on-paste-v1)

Like RDP, nothing heavy happens when something is copied: a large copy is
announced without walking it, and its list is walked when a paste asks for it.

- **Small or large.** On a deferred pair the copying peer walks a file copy at
  copy time only as far as the CF_HDROP bounds (`treeFitsWithin`: at most 256
  entries and 16 MiB, stopping as soon as either is passed). A copy within them
  is offered as before (the list crosses with the offer, so the receiver can also
  offer CF_HDROP and any application can paste it). Anything larger is offered
  as `clipboard.offer {requestId, format:'tree', deferred:true}` (exactly these
  keys): the receiver publishes the virtual files at once without a list and
  answers `clipboard.applied`. So is a copy that cannot be walked (a file that
  has gone, a folder nobody may list, a limit): refused at the copy, it would
  leave an older one to be pasted in its place, so its paste is told the reason.
  Pairs without the profile keep the walked offer, or the refusal.
- **Virtual files.** A copy without paths (an archive's contents, a mail
  attachment, a phone) has to be read to be offered. On a deferred pair it is
  read at copy time only when it is small and quick: within the same bounds
  (declared by its descriptors or met while reading) and within one second.
  Anything else is announced as the deferred offer above and read into a private
  folder when a paste asks for the list: `clipboard.manifest.progress` counts the
  items read so far, and the folder is kept with the offer, so a later paste uses
  it. It is the same copy only while the clipboard sequence is the one it was
  announced at.
- **What waits behind it.** The relay serves the pulls of a pair one after the
  other, so files asked for after a list request wait until it is answered. Each
  `clipboard.manifest.progress` restarts the idle clock of those waits too.
- **The list on paste.** The first `GetData` of `FileGroupDescriptorW` (or of a
  file) waits, pumping COM calls, while the receiver asks with
  `clipboard.manifest {requestId: pullc-<n>|pullh-<n>, offerId}`. The request is
  a pull for the relay: the requester's id order, a pull slot (the queue's order
  on a pull-queue pair), one request per offer, the files permission. The
  offering peer answers with `clipboard.manifest.progress {requestId, entries}`
  at least every second while it walks, then
  `clipboard.manifest.begin {requestId, offerId, entries, files, bytes, tops,
  skipped}` and the `clipboard.entries` pages of an offer (with `mtime`). The
  relay checks them like an offer's tree; after the last page the offer has its
  list and its files are pulled as usual. Failure is `clipboard.error` with the
  reason the walk met (`clipboard_offer_expired`, `clipboard_entry_count_limit`,
  `clipboard_path_too_long`, `clipboard_depth_limit`, `clipboard_file_locked`,
  ...); the offer stays deferred and the next paste asks again. A request with no
  message for 30 s is cancelled by the relay for both peers (the requester shows
  it as `clipboard_timeout`: the offering peer answers a list request with the
  list or an error, never a cancel), and one the requester abandons (a newer
  copy, the user's cancel, no word for 30 s on its side) is cancelled by it.
- **Asked again.** A list that already crossed may be asked for again (the
  receiver refused it with its own checks, or its cancel crossed the last page):
  the relay forwards the request like the first, the offering peer answers from
  the list it walked before (no second walk), and that list is the one later
  pulls are checked against. Only one request per offer is out at a time on the
  receiving side: an attempt that starts while an abandoned one winds down takes
  its request over, and a new request goes out only after the older cancel did
  (a cancel names the offer, so it must never overtake a newer request).
- **Still the same copy.** The offering peer keeps the copied paths and the
  clipboard sequence they were read at. A list request (and the first pull of any
  offer) is answered while the clipboard sequence is unchanged *or the clipboard
  names exactly the copied paths*: Windows renumbers the clipboard for more than
  a new copy (another program adding a format, a delayed render), and copying the
  same items again is the same copy. Content the offering app put on the clipboard
  itself is never read for this check (it is never the copy offered). Anything
  else is `clipboard_offer_expired`.
  The copy is pasting from the moment its walk starts (a list request is a
  paste): a newer copy does not end a paste under way (OfferRegistry::pasteHold),
  and neither does the pasting side's own next copy, which waits its turn. At the
  Host (1.1.104) a file that waits behind others is under way as well: the check
  above is made when it is asked for, not at its turn.
- **Walking.** The offering peer's walk lets other work through at every step:
  the Host pumps its STA (Explorer's calls into published offers, the cancel),
  the client walks without the lock its clipboard thread takes and stops at its
  next step when the request is cancelled (taken as the message arrives, ahead of
  the pull lane the walk holds).
- **Backlog.** A list of 200,000 entries is tens of MB of pages with no window.
  On a deferred pair a receiver that falls behind does not end the pair: the
  relay stops reading the sending peer until the receiver's queue has drained
  below half its bound (the queue may reach four times the bound meanwhile).
  While the receiver takes the backlog, that is its heartbeat traffic and the
  progress of the request being drained; a receiver that takes nothing still
  runs out of both.
- **Progress.** While a list is walked the client card says "목록 확인 중 · N개"
  (N from the progress messages: real counts, no percentage).

### Dropped files (file-drop-v1)

Files dragged from the PC and let go of over the picture are put down at that
place of the desktop. A drop is no copy: neither clipboard changes, and a copy
under way goes on.

- **Selection.** Both peers send `X-Multitap-Clipboard-Drop: 1` on top of the
  deferred manifest (the Windows app, the Android app from 1.1.63 and Hosts with
  `file_drop.hpp` do);
  the relay then answers `clipboardDrop:'file-drop-v1'` in `clipboard.ready`.
  Without it the client refuses the drag while it is still over the window and
  says why.
- **The drop.** `clipboard.drop {requestId:'drop-<n>', x, y, track?}` from the
  client, ids rising by any step. `x` and `y` are the place on the picture from
  0 to 1 as in a pointer event, `track` the output when the picture is one of
  several. The files permission of the PC-to-desktop direction applies. The
  relay keeps the drop as an offer without its list, apart from the copies:
  eight of them, and a ninth takes the place of the one that was taken and has
  not been read for the longest time.
- **Reading it.** The Host asks for the list (`clipboard.manifest`) and the
  files (`clipboard.pull`) with the drop's id as the `offerId`, exactly as for a
  paste of a deferred offer. The client reads the paths it kept at the moment of
  the drop, whatever its clipboard holds by then. The client answers one request
  after the other and the relay refuses a fifth open one, so the Host keeps what
  is too many to itself, for pastes and drops together, first come first served.
  It keeps four drops. When all four are still being read, or when the client is
  busy with something else and does not come to the list within 3 s, it answers
  `clipboard_busy` and puts nothing down.
- **Putting it down.** The Host resolves the place to a desktop pixel, looks at
  the window there and runs an ordinary OLE drag that ends on it (copy only).
  Every drop has a thread of its own, because what reads it does so through that
  thread for as long as it copies.
  Explorer (a folder, the desktop) gets virtual files and copies them in the
  background; for another program a small set (16 MiB, 256 entries) is brought
  over first, 20 s at most, and offered as real files (`CF_HDROP`). A program
  that takes nothing of a larger set is answered
  `unsupported_clipboard_format` instead of `refused`. If another window has come between, nothing is
  dropped. OLE needs a pressed mouse button in a window of the dragging thread:
  the press lands on a small window of the Host's at that point. The Host holds
  the pointer for that moment: movements from the client are passed over, and
  buttons and the wheel wait, 2.5 s at most, whichever of its processes injects
  them.
- **The answer.** `clipboard.drop.result {requestId, result, reason?}`: `taken`,
  `refused` (nothing there takes files) or `failed` with one of the reasons of
  `clipboard.error`. Explorer that says yes and neither begins a copy nor asks
  for anything within a second saves nothing: `clipboard_transfer_failed`. After `taken` the files stay readable, because the target
  may still be copying; after the other two the drop is gone. The client may take
  a drop back with `clipboard.offer.withdraw`. If the desktop neither asks for
  the files nor answers within 30 s, the client gives up and says so.

**From a phone (phone-share-v1).** On Android the files come from another app's
"Share" (or the system's photo picker) instead of a drag. `ShareActivity`, in
the other app's task, hands them with the right to read them to the app's one
activity and is gone. Only `content:` addresses are taken, up to 1,000 at a time.
They wait, unread, until the person has tapped the place; from there it is the
drop above. The list and the files are read as the Host asks for them, straight
from the app that owns them. A file whose size its owner does not know is copied
to the app's cache first, because a list needs sizes; the copy is deleted when
the files neither wait nor belong to a drop. Another app may take long to answer
(a picture still in the cloud): the Host hears `clipboard.manifest.progress` every
second meanwhile, for up to ten minutes without a byte, and an end from either
side counts at once, whether that app has answered or not. Names are made fit for
Windows, and two alike get a number. A phone has no other files to offer: its own
clipboard still carries text only.

**To a phone (phone-save-v1).** A phone has no place to paste files into, so a copy
of the desktop comes only when the person asks for it ("Get copied files"); nothing
is said or read before that. The Android client then sends an ordinary
`clipboard.read` without `expectedSequence`, which brings the Host's offer of
whatever is on its clipboard. That one offer is not put on the phone's clipboard:
`AndroidSaves` reads it as a paste would (the list if it is a deferred one, then one
file after another with `clipboard.pull`) and writes it to Download/Multitap, a
copied picture to Pictures/Multitap. A file is seen by other apps once its digest
was checked, and one that cannot be had is left out while the rest go on. The
offers of automatic reads are refused as before.

### Files dragged out (file-drag-v1)

The other way round: files the desktop is dragging go on as a drag of the PC when
the pointer leaves the picture with the button held. No clipboard changes.

- **Selection.** Both peers send `X-Multitap-Clipboard-Drag: 1` on top of
  file-drop-v1 (the Windows app from 1.1.99 and Hosts from 1.1.105 do); the relay
  then answers `clipboardDrag:'file-drag-v1'` in `clipboard.ready`. The files
  permission of the desktop-to-PC direction applies.
- **The question.** While a left press that began in the picture is held, the
  client looks every 15 ms whether the pointer is over a window of another
  program of the PC (another window of the app is not one: a second monitor of the
  desktop may be shown there). It then sends `clipboard.grab {requestId:'grab-<n>'}`,
  ids rising by any step.
- **The answer.** Windows tells what a drag carries only to the window under the
  pointer, and nothing to an elevated one. So the Host's service keeps a helper with
  the signed-in user's own token (`--drag-files`), which puts a small, all but
  transparent window under the pointer, reads the paths, and says that it takes
  nothing. `clipboard.grab.result {requestId, result}` is `files` with `count` (what
  was picked up, not what is inside), `none` (no drag, or one of something else:
  the press stays what it was) or `failed` with a `reason`. The files are then an
  offer without its list beside the copies, four of them at the relay and at both
  peers. Without an answer within 5 s the client says `back` (below) and goes on as
  with `none`.
- **The drag of the PC.** An ordinary OLE drag (copy only) with virtual files; a
  small set (16 MiB, 256 entries) whose list has come within 0.4 s also as real files
  (`CF_HDROP`), which are brought over when the button is let go of and not for a
  pointer that passes by. The list and the bytes are read with `clipboard.manifest`
  and `clipboard.pull` as for a paste; the list request counts as one of the four
  pulls, and waits for a free place when a copy has them all. The drag runs on a thread of its own, because
  a program may read the files inside its drop and their bytes come through the
  window's thread. A program that does not answer keeps the drag for 3 s at most
  after it should have ended.
- **The end.** `clipboard.grab.end {requestId, result}`: `dropped` (the files stay
  readable, because the program may still be copying), `back` (the pointer is over
  the app again and the desktop's own drag goes on; it can leave again with the next
  id) or `cancelled`. What was still being read of a set that is `back` or
  `cancelled` ends for both sides: `clipboard.error` to the client and
  `clipboard.cancel` to the Host. A drag of the PC that ends by itself while the
  button is held (its list cannot be read) is told as `back` when the pointer is over
  the app again and as `cancelled` when the button is up, not before: until then the
  desktop's own drag must not drop anything where the pointer left the picture. The button that goes up outside the picture is sent as an
  ordinary button event at the last place of the pointer. There the helper's window
  still stands, so nothing on the desktop takes the files.

### A copy pasted in another desktop (desktop-copy-v1)

Files copied in one desktop can be pasted in another one that is open in the
same Windows app. Nothing on the wire is new: each Host sees an ordinary copy,
and the relay an ordinary offer and its pulls. Texts and images cross as this
PC's own copies do: a long text or a large image is a placeholder on the PC's
clipboard, and the second session reads it whole from the first desktop when it
looks at the clipboard.

- **Announcing it.** The first session publishes its desktop's offer on the PC's
  clipboard as always. When the second session looks at the clipboard and finds
  an offer of another session of this process (`publishedOffer`), it does not
  read it but offers it to its own desktop, with the list when that is known and
  deferred when it is not. This needs the on-paste revision with the deferred
  manifest on the second pair. The first desktop's desktop-to-PC permission was
  needed for the offer to be on the PC at all; the second desktop's PC-to-desktop
  permission is checked as for the PC's own copies.
- **The paste.** A list or a file the second desktop asks for is asked of the
  first one, with the same asking ahead, acknowledging and SHA-256 check as for a
  paste on the PC, and handed on as it arrives. Nothing is written to the PC's
  disk. While the first desktop makes its list, the second one hears
  `clipboard.manifest.progress` every second.
- **Two pastes at once.** Readers of one copy (two desktops, or a desktop and
  the PC) take turns of 2 s (`PullTimeouts::turn`); a file goes on at the
  offset where its last turn ended.
- **The end.** A cancel in the second desktop ends the read that waits for the
  first one ahead of the pull lane that read holds, and cancels its pull; a list
  that nobody waits for any more is cancelled at the first desktop too. A newer
  copy does not end a paste that has begun: while files of it are still to come
  the first session keeps it for 15 minutes, as a Host keeps the paste of its
  own copy. When the first session ends, the paste fails with
  `clipboard_offer_expired`.
- **What the user sees.** The second session shows the transfer and its failure.
  The first one fetches in silence (`relayed` in its native pull events).

**Client presentation.** The client shows a transfer only when somebody waits
for it: a manual send or receive, a paste in the VM that waits for the copy,
or a paste on this PC pulling virtual files. A background copy shows no card
and no failure notice (a paste that needs it reports the failure). A waited-for
transfer gets a card after 700 ms (text after 1.5 s) with a cancel button
(`clipboard.cancel`), and, while another window is in front, a small
no-activate card window and taskbar progress. On an on-paste pair this card is
the only progress (the virtual-file descriptors omit `FD_PROGRESSUI`); on older
pairs Explorer's own copy dialog is the progress for virtual files.

### Diagnostics

Failures always end as a fixed reason (`clipboard_*`), and a cancel or a
closed relay ends the transfer with `clipboard_cancelled` /
`clipboard_transport_closed` without publishing anything of it.

- Client clipboard action 2 (a transfer) records `remote` as the transfer's
  direction (`true`: PC to VM) and `error = windowsDetail * 100 + origin * 10 +
  step`: origin 1 the native adapter threw, 2 the session's own check or send,
  3 the peer reported it, 4 the channel closed, 5 a timeout, 6 an unexpected
  exception; step 1 capture, 2 read a chunk, 3 digest a file, 4 begin
  receiving, 5 append, 6 finish an item, 7 commit. `windowsDetail` holds the
  Win32 error or low 16 bits of an HRESULT in bits 0-15, the clipboard holder
  in bits 16-17 (0 unknown, 1 another process, 2 this thread, 3 another thread
  of this process) and in bit 20 a failed retry after releasing this process's
  own hold. Action 3 distinguishes a protocol failure (1), a pull violation
  (2), a handler exception (3), socket termination (4) and relay termination
  (6). Actions 12 and 13 record pull ranges. Action 14 records what became of a
  drop: stage 2 taken, 3 refused, 4 failed, 5 no answer, with `elapsedMs` from
  the drop.
- Host: `hostAction` 253 (`apps/windows_host/src/clipboard_diagnostic.hpp`),
  one record per transfer start, end and failure with fixed numbers only:
  `stage` (1 receive begin, 2 send begin, 3 receive end, 4 send end, 5 receive
  failed, 6 send failed, 7 the PC reported a failure, 8 the PC cancelled, 9 a
  paste request failed; 15 dropped files were taken, 16 refused, 17 failed, with
  `items` 1 Explorer or 2 another program under the place and `kib` the
  milliseconds from the request to the answer), `format` (1 text, 2 files, 3 rich text, 4 image, 5
  folder, 6 offered files), `items`, `kib`, `error` (the reason exchanged with
  the peer), `cause` (the internal condition) and optionally `win32`. The
  worker sends `clip.diag` over its pipe and the service journals it.
- A clipboard open for writing retries for up to two seconds; OLE publication
  rechecks the expected clipboard sequence before every retry so that a new
  user copy made meanwhile is kept. A Host worker whose interactive desktop
  check fails reports `no_interactive_session` with the cause
  `clipboard_desktop_unavailable`. A UAC prompt or Ctrl+Alt+Del only covers the
  desktop: what the PC pastes (`clipboard.pull`, `clipboard.manifest`) was
  copied before it and goes on. The lock screen and another person's session end
  that too.

Names, paths, text, process names and exception text never appear in any
record.

### Copy-source matrix

What is captured, sent and published, shared by the PC client and the Host
(`native/windows_clipboard` `read`, `ReadOptions{text, files, rich, images,
reportDenied}`). On an on-paste pair every file or tree row means an offer
first, small text and images can sync silently, and larger content renders on
paste.

Order of choice: a **file list** (CF_HDROP, or the shell's own item list when
every item has a file path) -> **text** (CF_UNICODETEXT, with sanitised HTML on
a formats pair) -> **image** (PNG, else CF_DIBV5/CF_DIB) -> **virtual files**
(FileGroupDescriptorW + FileContents, formats pairs only). One exception: when
an image is offered **and** the file list is 1 to 4 plain image files (`.png
.jpg .jpeg .gif .bmp .webp`, no folder), the copy is a picture (screenshot
tools save the capture and put both on the clipboard), so the **image** is
sent and the files are not. If the image cannot be read after all (too large,
damaged), the files are sent instead. Image, file list and tree need the
**files** permission; text and HTML need the **text** permission.

| Source | Formats on the clipboard | What is sent | What the receiver publishes | Expected paste |
| --- | --- | --- | --- | --- |
| Explorer, one file / many files | CF_HDROP (+ shell list) | files (flat), or an offer when large | CF_HDROP / virtual files | the same files |
| Explorer, a folder or files + folders | CF_HDROP with a directory | tree (pushed, or offered when large) | CF_HDROP of the top-level items | folders with contents |
| Explorer, one to four image files, no bitmap | CF_HDROP | files | CF_HDROP | the files (it is a file copy) |
| Explorer / Photos, one to four image files **and** a bitmap | CF_HDROP + bitmap | **image** | PNG + DIBV5 + DIB | a picture (Paint, chat, Office) |
| Image file(s) with any other file, a folder, or more than four files, bitmap present | CF_HDROP + bitmap | files / tree | as above | the files |
| Snipping Tool, Win+Shift+S (bitmap + saved PNG) | PNG + DIB(V5) + CF_HDROP(.png) + shell list + virtual files | **image** | PNG + DIBV5 + DIB | a picture |
| PrintScreen, Paint selection, browser "copy image" (PNG/DIB, + HTML `<img>`, no text) | bitmap, PNG, HTML | image | PNG + DIBV5 + DIB | a picture |
| Word / PowerPoint picture or shape, Excel chart | bitmap / PNG / EMF (EMF is not sent) | image | PNG + DIBV5 + DIB | a picture |
| Excel cells, Word text, browser text selection or link | text + HTML (+ CSV, RTF, bitmap) | rich text (RTF and bitmap dropped) | text + sanitised HTML | formatted text, cells as a table; the bitmap is not carried |
| Notepad, VS Code, terminal, chat text (CRLF/LF, CJK, emoji) | CF_UNICODETEXT | text, UTF-8; at most 64 MiB (scale pair) or 1 MiB | CF_UNICODETEXT | identical text |
| Text with an embedded NUL | CF_UNICODETEXT | text up to the first NUL (Windows ends it there); an unterminated block is refused: `clipboard_read_failed` | | |
| Chat app image | PNG / DIB (+ file in a temp folder) | image (a single temp image file next to the bitmap counts as the screenshot case) | PNG + DIBV5 + DIB | a picture |
| Library / Quick access / Recycle Bin items, items without a file path | shell list only | nothing: `unsupported_clipboard_format` | unchanged | the user is told |
| Zip-folder contents (Explorer), mail attachments, phone and cloud shell items, archiver virtual items | FileGroupDescriptorW + FileContents (IStream or HGLOBAL per item), no CF_HDROP | **files / tree**: staged in a private `source-<id>` folder, then sent like any file or folder copy | CF_HDROP of the staged copies (or virtual files for an offer) | the files and folders, with empty folders and declared attributes / write times |
| Virtual files, one item without FileContents, a name the tree rules refuse, a source that fails or has gone | FileGroupDescriptorW (+ partial FileContents) | refused: `unsupported_clipboard_format` (no FileContents), `clipboard_file_unavailable` (bad name, failing or released source), `clipboard_limits_exceeded` (count, depth, path, size), `clipboard_disk_full` | unchanged | the user is told |
| Virtual files whose source stops answering (an attachment still downloading, a phone asleep) | FileGroupDescriptorW + FileContents | `clipboard_busy` after 60 s without a byte or an item; slower sources that keep delivering are read to the end | unchanged | try again |
| Virtual files and text together | FileGroupDescriptorW + CF_UNICODETEXT | the text (files are tried only when nothing else is usable) | text | the text |
| UNC / mapped / `subst` / WebDAV (drive redirection) / OneDrive placeholder paths | CF_HDROP with such paths | files, read when the signed-in user's own programs can open the path (a placeholder is fetched by the open); not readable: `clipboard_file_unavailable`, locked, or a folder that user may not list: `clipboard_file_locked`, on a deferred pair told by the paste | CF_HDROP | the files |
| Source path beyond MAX_PATH (a deep folder; up to 32,767 characters) | CF_HDROP | read through extended-length handles; sent as usual | CF_HDROP, or virtual files served from the local copy when the received absolute path would reach 260 characters | the same files and folders |
| Relative path inside a copied folder of 260 to 1024 characters | CF_HDROP | refused before a byte is sent, by the paste on a deferred pair and at the copy otherwise: `clipboard_path_too_long` (scale pair) or `clipboard_limits_exceeded`; the PC names the longest path, e.g. "가장 긴 경로 305자, 259자까지" | unchanged | the user is told; Explorer cannot create such an item in any folder |
| Relative path of 161 to 259 characters | CF_HDROP | sent on a scale pair; an older pair refuses it (limit 160, `limits_exceeded`) | as above | the same files |
| Source path above 32,767 characters, or a name Windows cannot open | CF_HDROP | `clipboard_file_path_invalid` / `clipboard_file_unavailable` (the latter by the paste on a deferred pair) | unchanged | the user is told |
| A file above 4 GiB, more than 128 top-level items, more than 10,000 entries (scale pair) | CF_HDROP | an offer, no size or count limit; 200,000 entries at most (`clipboard_entry_count_limit`) | virtual files, pulled when pasted | the files, pasted by Explorer |
| Text of 1 MiB to 64 MiB (scale pair) | CF_UNICODETEXT | text, windowed; 64 MiB at most (`clipboard_text_too_large`); an older pair stops at 1 MiB (`limits_exceeded`) | CF_UNICODETEXT | identical text |
| Empty clipboard | nothing | `clipboard_empty` | unchanged | the user is told |
| Clipboard held open by another program | OpenClipboard fails | `clipboard_busy` after the short retries | unchanged | try again |
| Delayed rendering that fails (owner returns nothing) | format listed, no data | `clipboard_read_failed` | unchanged | the user is told |
| Anything copied, but its permission is off | any | `clipboard_policy_denied` | unchanged | the user is told |
| Pair without the formats profile | image only | `unsupported_clipboard_format`; image + files send the files | | update both sides |

The decision is visible in the Host record: stage 11 carries the formats mask
and stage 2 the chosen `format` (a screenshot shows `format` 4, image).

## Printing (print-v1)

Optional for stream sessions, single output and tracks alike. While a granted
session runs, the VM has a printer **Multitap 프린터 (PC)**; what is printed
there arrives at the client as a PDF, and the client prints it on a printer of
the user's PC (or saves it) after the user chooses, like RDP Easy Print or
Horizon integrated printing. No driver is installed anywhere. Design notes:
[print-redirection.md](print-redirection.md).

**Permission.** The assignment's `printers` redirection permission (user x VM,
default denied; stored in the per-assignment device policy,
`server/src/device-policy.mjs`). It is checked when the session is admitted and continuously by the
relay (the 250 ms authorisation sweep and the assignment update hook). A
revocation closes the print channel with `print_policy_changed` and the Host
removes its printer; the stream continues.

**Negotiation.** The Host advertises `printProtocol:'print-v1'` only when
Windows already has everything (the Spooler service runs, the in-box
"Microsoft Print To PDF" driver and the in-box "Standard TCP/IP Port" monitor
are present; asked aside from the report, which says what was last known);
otherwise it may report
`printUnavailableReason` (`print_spooler_unavailable`,
`print_driver_unavailable`), shown to clients whose assignment allows printers
so that they can say why there is no printer. A Host whose spooler has never
answered reports neither. A client sends
`printProtocol:'print-v1'` for a stream (malformed: 400
`invalid_print_protocol`). The broker grants it when the Host advertises it and
the assignment allows printers: the response carries `printProtocol` and
`printWebSocketUrl` (`wss://<origin>/api/v1/sessions/<id>/print`),
`session.start` carries `printProtocol` and `printUrl`
(`wss://<origin>/api/v1/hosts/sessions/<id>/print`). Not granting is never a
failure. A client rejects a grant it did not request, a grant without its URL
and a URL for another origin or session.

| Client | Host | Broker | Printing |
|---|---|---|---|
| released | any | any | none (never requested) |
| print-v1 | released / no PDF driver | any | none (not advertised) |
| print-v1 | print-v1 | released | none (capability stripped) |
| print-v1 | print-v1 | print-v1, permission denied | none (not granted) |
| print-v1 | print-v1 | print-v1, permission allowed | VM printer, local printing |

**Channel.** One socket pair per session (the client with its Bearer token,
the Host with its Host token; a closed pair is not reopened: 409). JSON text
only, at most 256 KiB per message. When both are attached the relay sends both
`{"type":"print.ready","sessionId","protocol":"print-v1","limits":{"chunkBytes":131072,"windowChunks":8,"maxJobBytes":268435456}}`.

Host -> client (exact fields, validated by the relay):

- `{"type":"print.queue","state":"ready"}` or
  `{"type":"print.queue","state":"unavailable","reason"}` with `reason`
  `print_driver_unavailable`, `print_spooler_unavailable`,
  `print_name_conflict` (another printer already has the name) or
  `print_setup_failed`.
- `{"type":"print.job","jobId","format":"pdf","size","title"}`: `jobId`
  `[A-Za-z0-9_-]{1,64}`, new in this pair; `size` 1 byte to 256 MiB; `title` the
  spooler's document name, at most 200 UTF-16 units, no control characters,
  may be empty. One document is in transfer at a time.
- `{"type":"print.chunk","jobId","offset","data"}`: canonical base64 of up to
  128 KiB, `offset` exactly the bytes sent so far, never past `size`, and never
  more than 8 chunks (1 MiB) beyond the client's last acknowledgement.
- `{"type":"print.end","jobId","sha256"}` once every byte was sent; the relay
  hashes the chunks on the way and refuses a different digest.
- `{"type":"print.skipped","reason"}`: a document the Host received but did not
  offer (`print_job_too_large`, `print_storage_unavailable`,
  `print_job_failed`).

Client -> Host: `{"type":"print.ack","jobId","offset"}` after each chunk is
written, the last one (`offset` = `size`) only after `print.end`, once the
document is verified: it tells the Host that this document need not be sent
again; `{"type":"print.result","jobId","result"}` once per ended document
(`printed`, `saved`, `cancelled`, `failed`; diagnostics only). Either side may
send `{"type":"print.cancel","jobId"}` during a transfer; messages of a just
ended or cancelled job still on their way are dropped, never applied to the
next one. Anything else, a broken order, a window overrun, a bound or a digest
closes the pair with `{"type":"print.error","reason"}` (`print_invalid_message`,
`print_out_of_order`, `print_limits_exceeded`, `print_hash_mismatch`,
`print_busy`, `print_policy_changed`, `print_timeout` after 60 s without
progress or 30 min per document, `print_rate_limit`, `print_backpressure`,
`print_transport_closed`, `print_pair_timeout`, `authorization_revoked`,
`session_ended`, `server_stopping`). A print failure never ends the stream.
A side that sends more than 24 MiB or 512 messages in a second, or all print
pairs together more than 64 MiB, is not read until that second is over; only
twice those bytes or eight times those messages close the pair with
`print_rate_limit`.

**Host** (`apps/windows_host/src/print_redirection.hpp`). Only a stream
`session.start` with the marker and its own `printUrl` starts anything. When
the pair is ready the service (LocalSystem) prepares the queue and answers
`print.queue`:

- It listens on a fresh loopback port (`127.0.0.1`, `SO_EXCLUSIVEADDRUSE`),
  adds an in-box Standard TCP/IP RAW port `Multitap_Print_<port>` to it (SNMP
  off) and a printer `Multitap 프린터 (PC)` with the in-box "Microsoft Print
  To PDF" driver, `winprint` and queued printing (a document is complete
  before it is sent). The printer's security descriptor lets only the
  session's Windows user (and that user's AppContainer apps) print and manage
  their own documents, SYSTEM everything and Administrators manage the queue
  without Print; nobody else has an entry. The descriptor is verified after
  creation; a queue that would be usable by anyone else is deleted.
- A loopback connection is accepted only from the Print Spooler service
  process (or its PrintIsolationHost in session 0), found as the owner of the
  connection's other end; any other process is closed unread. Each connection
  is one document, kept in a delete-on-close file in
  `ProgramData\Multitap\Host\private\print` (SYSTEM/Administrators only; every
  folder on the way opened as itself and refused when it is a link), hashed
  with SHA-256 and offered. At most 256 MiB per document and 8 documents /
  512 MiB waiting; while that budget is full the spooler's next connection
  waits (its document stays queued in the VM). A larger document is read to
  its end (so the VM's queue completes) and reported as
  `print_job_too_large`.
- The printer and its port are removed (pending documents purged) when the
  channel ends for good or the session ends. After a lost transport they stay
  for up to 45 s (`print-hold-v1`) and the next pair of the session
  (`channel-resume-v1`) gets every document the client has not confirmed
  (its last acknowledgement, a result or a cancel), under the same `jobId` and
  from its beginning; the client cancels one it already has. A document sent
  to its end waits a minute for that confirmation, or ten seconds when the
  next one needs its room. Printers on `Multitap_Print_<n>` ports, unused
  ports of that name and stale document files left by a crash or power loss
  are removed at the next service start (as soon as the spooler runs), before
  every install and with the Host. Where the session's user is signed out
  (a sign-out or a restart of Windows during the session) the printer waits,
  paused, empty and on `nul:`, until they sign in: their default printer goes
  back first, then the printer goes. Every other printer, port, driver and
  setting is left alone; a foreign printer with the same name is never
  touched (`print_name_conflict`).
- While the queue is ready it is the session user's default printer: the Host
  saves the previous default in a per-user record (`MultitapHost.exe
  --print-default`, `print_default.hpp`) and puts it back when the channel
  ends, unless the user picked another default meanwhile; after a crash, a
  restart of Windows or a sign-out the next start or sign-in restores it.
- Diagnostics: `hostAction` 242 with a fixed `stage` (1 installed, 2 removed,
  3 received, 4 delivered, 5 too large, 6/19 storage, 7 untrusted peer, 8
  cancelled, 9 leftovers removed, 11 driver missing, 13 name conflict, 14
  listener, 15 port, 16 printer, 17 security, 18 user, 20 spooler, 21-24 the
  client's result, 25 channel closed, 26 read failure, 27-31 the default
  printer, 32/33 the hold, 34 the printer waits for its user), `ok`, the Windows
  `error` and a count in `expected`; never a document title, name or content.

**Client** (`lib/data/print_session.dart`, `lib/ui/print_dialog.dart`,
`windows/runner/client_print.cpp`). The Windows client requests print-v1
(`HttpBrokerApi(requestPrint: true)`), opens the print socket with the first
picture, writes each document to
`%LOCALAPPDATA%\Multitap\Client\print\<session>`, acknowledges each chunk after
writing it, verifies the SHA-256 and then shows one dialog per document: the
printers of this PC (the one used last is preselected, else the default),
copies (1-20), **인쇄**, **PDF로 저장** (Windows' save dialog; a link or a
file with several names is refused) and **취소**. Printing opens the PDF with
Windows' own renderer (Windows.Data.Pdf) and sends vector pages through the
Direct2D print control on the XPS print path with the printer's defaults;
copies repeat the document (collated). Received files are deleted after the
choice, when the session ends and, after an abnormal end, by a later session
after a day. Nothing prints without the user's choice. The Android app keeps
documents in its cache directory and hands each one to Android's own print
dialog (PrintManager, `AndroidPrint.kt`), where the user picks a printer or
"Save as PDF"; the outcome is `printed` when Android wrote the document, else
`cancelled`.

## Independent-output UDP media (`udp-tracks-v1`)

The Host advertises `udpTracksHostProtocol:'udp-tracks-v1'`. A capable Broker
exposes `udpTracksProtocol` only while its media-enabled UDP relay is available.
The client explicitly requests that marker along with `tracks-v1` and
`udp-media-v1`; `udp-direct-v1` remains a separate optional request. Older
peers and disabled UDP retain the existing authenticated WSS track transport.
The connect response and Host's track `session.start` echo the granted marker.

Only after every output's real WSS IDR and the existing decoder-ready ACK does
the Broker send `udp.tracks.grant`. It contains `sessionId`, `topologyEpoch`,
`generation`, and one or two `tracks` rows (`track`, `epoch`, `primary`,
`bitrateTarget`, and the role's ordinary `udp.grant`). Each output has separate
tickets, X25519 keys, AEAD counters, sockets, and authenticated path checks.
All legs share the parent session's authorization, rate bucket, and revocation.
Audio belongs only to the primary output; TVT1 framing is restored before the
normal track decoder sees an admitted UDP frame.

`udp.tracks.key`, `.local`, and `.peer` carry the exact `sessionId`, `track`,
`topologyEpoch`, `epoch`, and `generation`. Stale tuples are ignored. All
Host-facing controls travel on the authenticated track tunnel, ordered with
reliable input. Reconfiguration retires both pairs and grants fresh keys under
a larger generation. Unsupported epochs above 65535 remain on WSS. The Host
receives scoped `udp.tracks.lease` about once a second and stops direct traffic
and input after two seconds without a current authorized lease.

While no `udp.tracks.key` of the client has passed for an arrangement, the
Broker grants both pairs anew under a larger generation, at the times of an
ordinary stream (udp-again-v1: after 30 s, then after twice as long each time).
The key of one output ends that, because a further grant would take the leg
that works from it: the other output then stays on WSS until the next
arrangement or resume.

Input has one session-wide sequence and deduplicator across outputs and
regrants. Authoritative WSS copies of `input.direct` continue during UDP
retirement so key releases/resets are retained; the existing track readiness
and topology checks still decide whether ordinary input may be injected.

Since direct media bypasses the Broker, `udp.tracks.feedback` reports only
new frames actually admitted by the native UDP receive path. It carries the
current topology/generation and at most two rows (`track`, `epoch`, `pts`,
`frames`, `bytes`). A newer scoped PTS refreshes only that established output's
source watchdog. Feedback cannot create an IDR, decoder readiness, or advance
the WSS media PTS. Each output independently falls back to UDP relay/WSS; mixed
paths must not be labeled as an entirely direct connection.

This key exchange authenticates the UDP legs against their grants. It does
not protect against an active Broker substituting public keys and is not a
claim of independently authenticated end-to-end encryption.

## Drives and USB devices

Both are per-session socket pairs relayed like printing, each behind its own
per-assignment permission (default denied) and closed, without ending the
stream, when that permission is withdrawn.

**Drives (drive-v1).** Folders the user shares on the PC appear as a drive in
the VM. Host capability `driveProtocol:'drive-v1'` (with an interactive
session), plus `driveFs:true` when the Host has the WinFsp backend; a Host
whose WebClient service is unavailable reports
`driveUnavailableReason:'drive_webclient_unavailable'` instead. The client
sends `driveProtocol` (and `driveFs:true` for the ranged file system, which
adds the `setsize` and `flush` operations); malformed is 400
`invalid_drive_protocol`. The `drives` permission grants it: the response
carries `driveWebSocketUrl`, `session.start` `driveUrl`. The relay checks every
request, keeps the client's share list (at most 8 shares; unknown or read-only
shares are refused there), bounds requests in flight and never stores file
data, names or paths. Contract: [drive-redirection.md](drive-redirection.md);
broker side `server/src/drive.mjs`.

**USB devices (usb-v1).** A USB device of the client PC is lent to the VM
(bulk, interrupt and control endpoint 0; never isochronous): the Host runs a
loopback USB/IP server that only the VM's usbip-win2 driver connects to and
forwards its URBs to the client.

- Request: `usbProtocol:'usb-v1'` in the connect body. Granted (`usbProtocol`
  and `usbWebSocketUrl` in the response, `usbProtocol`, `usbUrl` and
  `usbGrant:{drives, printers, smartCards, serialPorts}` in `session.start`)
  only when the Host advertised `usbProtocol` and the assignment allows
  `usbDevices`. A device whose descriptors include a class with its own
  permission (mass storage, printer, smart card, CDC serial) also needs that
  permission. In a tracks session the response adds
  `usbTracksProtocol:'usb-tracks-v1'` and the tracks `session.start` carries
  `usbUrl` too.
- Channel: paired sockets `/api/v1/sessions/{id}/usb` and
  `/api/v1/hosts/sessions/{id}/usb`; JSON `usb.ready`, `usb.status`,
  `usb.attach`, `usb.attached`, `usb.rejected`, `usb.detach` (at most 16 KiB),
  and binary URB frames with a 24-byte little-endian header.
- Contract, framing, limits, fixed reasons and the Host and client behaviour:
  [usb-redirection.md](usb-redirection.md); broker side `server/src/usb.mjs`.
