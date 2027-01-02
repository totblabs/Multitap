import { observabilityDiagnosticBounds } from './stream-observability.mjs';
import { HttpError } from './errors.mjs';
import { maxUdpRelays } from './udp-media.mjs';
import { evidenceEventSql, limitsOf, recordRetentionMs, recordStep, recordsFault, recordsFull, recordsSettle } from './records.mjs';

const events = new Set(['appStarted', 'signIn', 'inventory', 'streamStart', 'streamReady', 'streamEnd', 'viewportRequest', 'viewportResult', 'displayConfigure', 'brokerRequest', 'updateCheck', 'updateResult', 'updateDownload', 'streamStats',
  // Clipboard channel and transfer outcomes (fixed codes, no content).
  'clipboard',
  // drive-v1 clients (recorded only in a session this broker granted drives):
  // share/mapping/channel outcomes, fixed codes and counts, never names or paths.
  'drive',
  // Client with usb-v1: device sharing outcomes (fixed codes and counts; never a VID/PID, name or data).
  'usb',
  // stream-stall-v1 clients (only after this broker acknowledged it): one row per
  // displayed-video gap of 250 ms or more, fixed numbers only.
  'streamStall']);
// stream-stats-v1: one streaming statistics window (fps x10, times in us).
// Acknowledged to the client so released brokers are never sent these rows.
export const streamStatsProtocol = 'stream-stats-v1';
// stream-stall-v1: acknowledged like stream-stats-v1, so released brokers never get streamStall rows.
export const streamStallProtocol = 'stream-stall-v1';
// udp-media-v1 probe result. udpProbe: 0 no grant, 1 reachable, 2 socket error,
// 3 name lookup failed, 4 BIND timeout, 5 no PONG. A value past its bound is
// dropped, not clamped: a wrong number must not read as a measurement.
const udpProbeBounds = Object.freeze({ udpProbe: 5, udpRttP50Ms: 60000, udpRttP95Ms: 60000, udpLossPct: 100, udpRelayIndex: maxUdpRelays - 1, udpKeepSent: 0xffffffff, udpKeepLost: 0xffffffff, udpActivePath: 1, udpDirectPath: 2, udpDirectRttMs: 60000, udpRelayRttMs: 60000, udpFallbacks: 0xffffffff, udpGaps: 0xffffffff, udpLegFailed: 1,
  // Android stall watch: key-frame requests, stalls counted once each, and the receiver's state at the last one (1 decoder queue
  // full, 2 refused, 3 loss given up, 4 another epoch, 5 next message waiting for repair, 6 nothing of it arrived).
  udpKeyRequests: 0xffffffff, udpStalls: 0xffffffff, udpStallCause: 6,
  // Windows leg (lifetime): video that waited for a full decode queue, skips to the next key frame, NACK datagrams.
  udpQueueWaits: 0xffffffff, udpQueueSkips: 0xffffffff, udpNacks: 0xffffffff,
  // parity-v1 (Windows leg, lifetime): parity datagrams that came, lost fragments rebuilt from them.
  udpParities: 0xffffffff, udpRepaired: 0xffffffff,
  // quick-nack-v1 (the leg, lifetime): runs of skipped datagrams by length (1, 2, 3-4, 5-16, 17-64, more), datagrams out of order, the longest lateness, the NACK wait now.
  udpRuns1: 0xffffffff, udpRuns2: 0xffffffff, udpRuns4: 0xffffffff, udpRuns16: 0xffffffff, udpRuns64: 0xffffffff, udpRunsMore: 0xffffffff,
  udpLate: 0xffffffff, udpLateMaxUs: 0xffffffff, udpNackDelayUs: 600000,
  // stream-stall-v1 rows: 1 no frame was published (decode side), 2 a frame waited for the client's
  // presentation; the frame that ended the gap was a key frame (1).
  stallKind: 2, stallKey: 1 });
// gamepad-v1 (client lib/data/gamepad.dart GamepadTally): the pads the Host was asked to hold (gamepad.dart gamepadMaxPads).
const gamepadBounds = Object.freeze({ gamepadPads: 4 });
// wlan-watch-v1 (Windows client windows/runner/wlan_streaming.h): the channel last known, the weakest signal as dBm
// below zero, the lowest receive link speed (Mbps), the times the adapter connected anew, changed channel, and had the two
// settings found lost and set again; for the window's scans the settings that were not in force (1 streaming
// mode, 2 background scans, 3 both) and Windows' location service (1 a use began within the minute before, with the ms;
// 2 one was going on; 0 neither). No network name, access point address or program name is ever sent.
const wlanBounds = Object.freeze({ wlanChannel: 1000, wlanNegDbm: 200, wlanLinkMbps: 100000, wlanLinks: 100000, wlanHops: 100000, wlanRearms: 100000,
  wlanScanSet: 3, wlanScanLocation: 2, wlanScanLocationMs: 60000 });
// What could hold the Windows client's own thread, which draws its windows: how long the WLAN service took to answer a
// stream's start and the graphics card to be made ready, and the longest anything held it (250 ms or more) with its kind
// and, for a window message, the message's number (windows/runner/held_calls.h).
const clientHoldBounds = Object.freeze({ wlanAnswerMs: 3600000, gpuPrepareMs: 3600000, keyWaitMs: 3600000, heldCallMs: 3600000, heldCall: 99, heldMessage: 0xffff });
// direct-present-v1 (apps/windows_client/windows/runner/direct_picture.h): pictures handed straight to Windows in the window, the times that
// began, the times Flutter did not draw in time at its end; the Windows code and the step of a window that gave it up.
const directBounds = Object.freeze({ directFrames: 1000000, directEntered: 100000, directLate: 100000, directFailure: 0xffffffff, directStep: 99 });
// How long the Windows app took from its start to its first screen, in this run's appStarted row (lib/data/app_opening.dart).
const openingBounds = Object.freeze({ openMs: 3600000 });
const diagnosticBounds = { ...observabilityDiagnosticBounds, ...udpProbeBounds, ...gamepadBounds, ...wlanBounds, ...clientHoldBounds, ...directBounds, ...openingBounds };
// Host capture loop fields of streamStats rows and (summed or the largest over the covering windows) streamStall rows.
const hostLoopNumeric = ['hostBackgroundTicks', 'hostBackgroundMs', 'hostSecureHoldTicks', 'hostSecureHoldMs', 'hostSecureNoticeTicks', 'hostSecureNoticeMs',
  'hostSecureHelperTicks', 'hostSecureHelperMs', 'hostFollows', 'hostFollowMs', 'hostOvershootMaxUs', 'hostTailMaxUs', 'hostPipeWriteMaxUs',
  // udp-media-v1 LOSS answers of the Host's encoder and the IDRs among them (no reference recovery).
  'hostLossAnswers', 'hostLossKeys'];
const streamStatsNumeric = [...Object.keys(observabilityDiagnosticBounds), 'samples', 'windowMs', 'srcWidth', 'srcHeight', 'decodeFps10', 'decodeFpsMin10', 'textureFps10', 'captureFps10', 'encodeFps10',
  // tracks-v1 clients: the slowest output's rates (the others are summed over outputs).
  'decodeFpsLow10', 'captureFpsLow10', 'encodeFpsLow10', 'receiveKbps', 'bitrateKbps', 'targetKbps',
  // The most an automatic rate may take: the Host's own ceiling, or the user's (8000 in the app's 절약). Absent at a fixed rate.
  'ceilingKbps', 'networkDelayMs', 'rttMs', 'rttMaxMs',
  // The relay's own measurement of the Host leg of the client's ping (relay -> Host -> relay; the largest in the
  // window, ms), so a slow round trip (rttMaxMs) can be placed on one side of the relay.
  'rttHostMaxMs', 'hostWorkUs', 'hostP95Us', 'hostMaxUs', 'captureUs', 'convertUs', 'encodeUs', 'decodeUs', 'gpuConvertUs', 'gpuWaitUs', 'publishDelayUs', 'decodeChoice', 'decodeMaxUs', 'queueMaxMs', 'skipped', 'losslessTiles', 'losslessKbps',
  // tiles-v2: scrolls the Host sent as a move since the stream began (a count; absent from a Host without moves).
  // tiles-resync-v1: tile restarts the client asked for after a poison, and the restarted sources its engine took.
  // tiles-keep-v1: tile packets its engine took that followed an older packet than its last (a loss that cost only the tiles the lost packets touched).
  'losslessMoves', 'losslessResyncs', 'losslessRestarts', 'losslessRebases', 'inputHostP50Us', 'inputHostP95Us', 'inputFrameP50Us', 'inputFrameP95Us',
  // texture-pacing-v1 clients: decoded -> taken by Flutter wait and
  // Flutter's texture upload (us), frames queued/skipped in the window, the
  // texture path (0 = CPU pixel buffer, 1 = GPU surface) and the composition
  // rate (Hz) the client's Flutter paces frames at.
  'textureWaitUs', 'textureUploadUs', 'queuedFrames', 'skippedFrames', 'texturePath', 'displayHz',
  // show-rate-v1 (client lib/data/show_rate.dart), counts of the window unless said: real pictures that arrived for
  // showing; those never shown, by the rule that dropped them (a full queue, a standing backlog, a wait over 0.1 s);
  // (presentLostStood: of presentLostBacklog, those a queue cost that stood a quarter second under takes on time);
  // waiting frames a lossless republish replaced or that were one, and publications that were a republish; takes that
  // left a picture waiting, takes that followed such a one without a pause and the mean time between the two (us; its
  // inverse is the most pictures a second the PC drew); readings the rule judged and those it found the PC behind in;
  // the present queue's depth. Then Flutter's own frames as its engine reported them: how many, the raster thread's
  // mean and longest time for one, and the mean and longest time from a frame's start to its end (us).
  'shownPictures', 'presentLostDepth', 'presentLostBacklog', 'presentLostStood', 'presentLostStale', 'presentReplaced', 'republishedFrames', 'backlogTakes', 'takeIntervals', 'takeIntervalUs',
  'showReadings', 'showBehind', 'presentDepth', 'rasterFrames', 'rasterUs', 'rasterMaxUs', 'frameSpanUs', 'frameSpanMaxUs',
  // The client PC's Wi-Fi while the stream runs: 0 no connected Wi-Fi adapter, 1 streaming mode on and
  // background scans off, 2 one of the two, 3 neither; the Win32 code of a refusal; scans in the window.
  'wlanMode', 'wlanError', 'wlanScans',
  // wlan-watch-v1 (see wlanBounds): the link while a Wi-Fi adapter is connected and what went with the window's scans.
  'wlanChannel', 'wlanNegDbm', 'wlanLinkMbps', 'wlanLinks', 'wlanHops', 'wlanRearms', 'wlanScanSet', 'wlanScanLocation', 'wlanScanLocationMs',
  // See clientHoldBounds.
  'wlanAnswerMs', 'gpuPrepareMs', 'keyWaitMs', 'heldCallMs', 'heldCall', 'heldMessage', ...Object.keys(directBounds), ...Object.keys(openingBounds),
  // Per-stage maxima of the host pipeline (which stage a slow frame spent its time in).
  'topologyMaxUs', 'captureMaxUs', 'convertMaxUs', 'encodeMaxUs',
  // Backpressure that does not end the stream (video packets
  // that waited for a full decode queue; ms of audio the playback queue dropped).
  'mediaWaits', 'audioDropMs',
  // Where input -> frame goes (latest rolling
  // p50/p95 in us). Host clock: injection -> capture tick of the changed frame,
  // that tick -> encoder output. Client clock: tagged packet arrival -> native
  // engine accepted it, accepted -> handed to the texture.
  'hostInputCaptureP50Us', 'hostInputCaptureP95Us', 'hostCaptureEncodedP50Us', 'hostCaptureEncodedP95Us', 'inputPushP50Us', 'inputDecodeP50Us',
  // hostInputCapture split at the arrival of the newest WGC frame of the
  // changed tick (host clock, us): injection -> arrival (the application, the
  // guest's compositor and WGC's delivery), arrival -> capture tick (the Host loop's
  // pacing), and the Host's tagged inputs with / without that time.
  'hostInputArrivedP50Us', 'hostInputArrivedP95Us', 'hostArrivedCaptureP50Us', 'hostArrivedCaptureP95Us', 'hostArrivedSamples', 'hostArrivedUnknown',
  // The Host capture loop's time outside its stages in the window (client
  // lib/data/host_loop_stats.dart): ticks and ms skipped while the client's
  // view was hidden, for a UAC prompt (helper awaited, notice, helper frames),
  // capture rebuilds; the longest pacing overshoot, unmeasured tick tail and
  // worker -> service pipe write (us); the capture backend (1 GDI, 2 WGC on a
  // GPU, 3 WGC on WARP) and whether WGC took the 1 ms update interval (0/1).
  ...hostLoopNumeric, 'hostCaptureBackend', 'hostCaptureMinInterval',
  // The tagged packet after the encoder:
  // host clock, encoder output -> its WebSocket write start
  // (worker pipe, service send queue) and that write's duration; relay clock,
  // the host's complete message -> written toward the client; client clock, its
  // tag's arrival -> the packet's arrival (the bytes after the first) and the
  // packet's size (bytes, p50).
  'hostSendQueueP50Us', 'hostSendQueueP95Us', 'hostSendWriteP50Us', 'hostSendWriteP95Us', 'relayForwardP50Us', 'relayForwardP95Us',
  'inputTransferP50Us', 'inputTransferP95Us', 'inputFrameBytes',
  // Per input (frame-timing-v1 tags): the host's tag write -> the packet's
  // arrival at the client, the uplink estimate and the host's durations removed.
  'inputDownlinkP50Us', 'inputDownlinkP95Us',
  // Android client input in the window (counts only, never content): touch
  // mode (0 direct, 1 trackpad), taps, right clicks, drags started, wheel
  // steps, pinches, keyboard opens, text commits sent as text-input-v1 and
  // their UTF-16 units, characters typed as key presses (Hosts without
  // text-input-v1), characters that could not be sent, PC keys pressed,
  // hardware mouse button changes.
  'touchMode', 'taps', 'touches', 'rightClicks', 'dragStarts', 'wheelSteps', 'pinches', 'keyboardOpens', 'textCommits', 'textUnits', 'textKeyChars', 'textDropped', 'keyPresses', 'mouseButtons',
  // Android picture crispness: the Windows display scale the Host applied to
  // the streamed output (display-scale-v1, percent; 0 = none), the one this
  // device asked for, and device pixels per remote pixel (1 = the device's
  // own pixels, 2 = exact 2x for Hosts without display-scale-v1).
  'displayScale', 'displayScaleWanted', 'pixelScale',
  // Android direct touch (touch-input-v1): touch frames sent in the window
  // and the most contacts held at once (counts only, never positions).
  'touchFrames', 'touchContacts',
  // The Android pen (pen-input-v1): pen frames sent in the window, the
  // strokes among them, those that began with the side button and those it was
  // pressed in later (counts only, never positions).
  'penFrames', 'penStrokes', 'penButtonStrokes', 'penButtonLate',
  // Who lets an Android device's desktop have the keys Android acts on itself
  // (Alt+Tab, the Windows key): 0 nobody, 1 Android, 2 Samsung, 3 both.
  'systemKeys',
  // A real keyboard at an Android device: keys the desktop got in the window, and keys that stayed with Android and the app (counts only).
  'boardKeys', 'boardKeysLeft',
  // How an Android device's touchpad says its movement while the app has the pointer: 1 as the person goes, 2 to 4 turned by a quarter, a
  // half and three quarters and turned back by the app (pad-frame-v1). Never where a finger went.
  'padTurn',
  // Edges by finger (edge-grab-v1): how often a resting finger was asked about, the lines named, those shown, those dragged, those the
  // finger went past, and the longest answer (ms). Counts only, never where.
  'edgeAsked', 'edgeLines', 'edgeLit', 'edgeTaken', 'edgePassed', 'edgeMs',
  // stream-size-v1 sessions: the encoded picture's scale of the source (per
  // mille), why it is below 1000 (0 none, 1 decoder size, 2 decoder rate,
  // 3 measured client decode load, 4 measured Host encoder load, 5
  // administrator cap) and this client's decoder busy share (per mille).
  'encodeScale', 'encodeLimit', 'decoderBusy',
  // client-load-v1 (tenths of a percent): app CPU, PC CPU, app GPU video-decode / 3D engine.
  'appCpuPct10', 'systemCpuPct10', 'gpuDecodePct10', 'gpu3dPct10',
  // Where H.264 decodes (0 CPU, 1 hardware on the render adapter, 2 another
  // adapter) and that adapter's PCI vendor id (a company, never a device).
  'decodeTier', 'decodeVendor',
  // usb-v1 (counts only): devices shared at the end of the window, requests
  // served, KiB moved, and the USB class byte of a refused device. No
  // vendor/product ID, serial number or name is ever sent: they identify the
  // user's own hardware and no decision here needs them.
  'usbDevices', 'usbUrbs', 'usbKib', 'usbClass',
  // usb-v1 stage 15: one listing's counts (listed, this PC's own,
  // refused by the policy, descriptors unreadable).
  'usbFound', 'usbHidden', 'usbDenied', 'usbUnreadable',
  // usb-v1: requests that stalled / failed / timed out / ran longer than 5 s, the class of the first
  // request that was not a plain success (bmRequestType<<8 | bRequest, or 0x10000 | type<<8 | endpoint address;
  // never data) and whether Windows took the device back after it was given back (0 unknown, 1 yes, 2 no).
  'usbStalls', 'usbFailed', 'usbTimeouts', 'usbSlow', 'usbReq', 'usbBack',
  // usb-v1: the raw Windows USBD_STATUS of that first request (a fixed
  // status number from usb.h, e.g. 0xC0000004 stall; never data).
  'usbUsbd',
  // The longest gap between video frames in the window (ms).
  'videoGapMaxMs', ...Object.keys(udpProbeBounds),
  // stream-stall-v1: gaps of 250 ms or more in the window and the longest (ms); the rate the Host's capture loop paces at.
  'stalls', 'stallMaxMs', 'fpsTarget',
  // audio-stats-v1 (client lib/data/audio_stats.dart): the client's jitter buffer depth, playback latency
  // estimate (ms, while sound played) and target, underruns, overruns, frames repeated / dropped by the
  // drift correction, the mean A/V offset (sound behind or ahead of the picture, ms); the Host's capture ->
  // packet mean/max (us), audio packets handed on / dropped and their send-queue wait mean/max (us).
  'audioDepthMs', 'audioTargetMs', 'audioLatencyMs', 'audioUnderruns', 'audioOverruns', 'audioInserted', 'audioTrimmed', 'audioAvLagMs', 'audioAvLeadMs',
  // Opus 10 ms frames the client concealed (audio-opus-v1 only), the stream's audio
  // format (1 PCM, 2 Opus; also on streamReady) and the client player's last error as an unsigned 32-bit status
  // (0 none; a Windows HRESULT, or 0xffffffff on Android).
  'audioConcealed', 'audioFormat', 'audioError',
  'hostAudioCaptureUs', 'hostAudioCaptureMaxUs', 'hostAudioSent', 'hostAudioDropped', 'hostAudioQueueUs', 'hostAudioQueueMaxUs',
  // audio-path-v1 (Android client, lib/data/audio_stats.dart audioPathFields): which decoder plays
  // the sound (0 none, 1 platform software Opus, 2 another Opus decoder, 3 none usable), the output format it stated
  // (Hz, channels), the level the track waits for and its buffer (ms), the track's own underrun count, tracks made
  // again (lost by the platform / written to and not playing), audio focus (0 none, 1 held, 2 waiting, 3 paused,
  // 4 lost) and the Android API level. Flags (audioOutFloat, audioBufferFollows, audioFastTrack, audioMuted,
  // audioOpusUnusable) are in `boolean` below. Fixed numbers only, never audio content.
  'audioDecoder', 'audioOutRate', 'audioOutChannels', 'audioStartMs', 'audioBufferMs', 'audioTrackUnderruns', 'audioTrackRestarts', 'audioTrackStuck', 'audioFocus', 'androidApi',
  // Android client: the low-latency configuration its H.264 decoder accepted
  // (bits: 1 KEY_LOW_LATENCY, 2 real-time priority, 4 operating rate, 8 vendor
  // keys, 16 the decoder declares FEATURE_LowLatency) and the vendor key set
  // its name matched (0 none, 1 Qualcomm, 2 Exynos, 3 Kirin, 4 Amlogic, 5 MediaTek).
  'decoderLowLatency', 'decoderVendorKeys',
  // gamepad-v1 (counts only, never a button, an axis or a controller's name): pads the Host was asked to hold at the
  // window's end, states sent, states the session could not take, rumbles received; `gamepad` (granted) is in `boolean`.
  'gamepadPads', 'gamepadStates', 'gamepadRefused', 'gamepadRumbles'];
// One streamStall row (client lib/data/stream_stall.dart): the client engine's gap record (ms, queue depths,
// packets offered/refused, decode calls and the longest in us, frames waiting/skipped, wait for presentation),
// the longest arrival gap, UDP leg counts during it, the Host windows that cover it (gaps and stage times in ms,
// IDRs, key requests, bitrate changes, lowest target in kbps, UDP pacer/client key frames and refused repairs),
// and the round trip, decoder busy share and stalls not sent (a row of only stallDropped closes a session).
// stall-v2: the Host's spacing of the two frames around the gap (stallPtsGapMs) and the longest
// a changed picture waited on the Host before its encode (hostChangeLateMs); idle-screen gaps send no row.
// stall-part-v1: what the client's picture thread spent the longest part of the gap in (stallPart, a fixed code in the
// client's remote_engine.h), how long that was, and the processor time the thread used during the gap (ms).
const streamStallNumeric = ['stallMs', 'stallQueue', 'stallQueueMax', 'stallOffers', 'stallFull', 'stallDecodes', 'stallDecodeMaxUs', 'stallPending', 'stallSkipped', 'stallWaitMs', 'stallPart', 'stallPartMs', 'stallCpuMs',
  'stallPtsGapMs', 'stallArrivalMs', 'stallUdpLost', 'stallUdpKeys', 'stallUdpWaits', 'stallUdpSkips', 'stallUdpNacks', 'stallUdpFallbacks',
  'hostWindows', 'hostEncodeGapMs', 'hostCaptureGapMs', 'hostWaitMs', 'hostCaptureMs', 'hostConvertMs', 'hostEncodeMs', 'hostKeyFrames', 'hostKeyRequests', 'hostBitrateSteps', 'hostTargetMinKbps',
  'hostUdpBacklogKeys', 'hostUdpClientKeys', 'hostUdpRefused', 'hostChangeLateMs', 'stallDropped', ...hostLoopNumeric];
// viewportResult, milliseconds: the client's
// decoder check before the request, request -> relay acknowledgement, request
// -> the new size's stream.info, its decoder start, decoder start -> first new
// picture (elapsedMs: request -> picture); then the Host's stages from that
// stream.info (Host resize_stages.hpp): old capture stopped, display change
// with its SDK call, Windows settling and capture proof, and the restart with
// its capture, encoder and audio starts.
export const viewportStageNumeric = ['probeMs', 'ackMs', 'infoMs', 'decoderMs', 'frameMs', 'hostSuspendMs', 'hostDisplayMs', 'hostSdkMs', 'hostSettleMs', 'hostConfirmMs', 'hostRestartMs', 'hostCaptureStartMs', 'hostEncoderStartMs', 'hostAudioStartMs'];
// connect-timing-v1 (client lib/data/connect_timing.dart): one connection's
// stages in ms, on its first streamReady (elapsedMs is the whole session part):
// the session window, its desktop read, the view's preparation steps and the
// connect request; the relay socket, the first stream info, the decoder start,
// the first key frame and its picture; the Host's own stages (its stream.info).
export const connectTimingNumeric = ['windowMs', 'loadMs', 'retireMs', 'refreshMs', 'presentMs', 'outputsMs', 'viewportMs', 'connectMs',
  'dialMs', 'infoMs', 'decoderMs', 'keyFrameMs', 'firstFrameMs', 'hostAdmitMs', 'hostWorkerMs', 'hostDisplayMs', 'hostMediaMs'];
// shares / mapped / requests / failedRequests: drive-v1 counts (folders shared,
// drive letters the Host mapped, file requests served and refused).
// show-rate-v1 (client lib/data/stream_capacity.dart connectRateFields), on a connection's first streamReady: why it
// asked for its rate. The monitor's rate, the desktop's ceiling, the user's (0 automatic), what the PC was measured
// to show (0 none) and the rate asked for; for the fastest rate that was tried and refused: the rate, the reason and
// decoder check step as fixed codes, the Windows result code (unsigned), and 1 when it was admitted only smaller.
// On Android also how the screen's rate was found (screen-rate-v1, ScreenRate.kt): what it showed when it was asked,
// the most it has, and the ms until it answered.
export const connectRateNumeric = ['rateDisplay', 'rateCeiling', 'rateCap', 'rateLearned', 'rateAsked', 'rateRefused', 'rateRefusedReason', 'rateRefusedHr', 'rateRefusedStage', 'rateShrunk', 'rateBefore', 'rateFastest', 'rateLookMs'];
const numeric = new Set(['action', 'stage', 'monitors', 'width', 'height', 'error', 'elapsedMs', 'shares', 'mapped', 'requests', 'failedRequests', 'remembered', 'restored', ...streamStatsNumeric, ...streamStallNumeric, ...viewportStageNumeric, ...connectTimingNumeric, ...connectRateNumeric]);
// gpuHardware: the client renders on a hardware GPU (false: WARP / basic render
// driver); remoteSession: the client itself runs inside a Remote Desktop session.
// textInput / touchInput / penInput: the session negotiated text-input-v1 /
// touch-input-v1 / pen-input-v1 (Android client). decoderPrestarted (streamReady, Windows
// client): its decoder started before the stream info (decoder-prestart-v1).
const boolean = new Set(['ok', 'active', 'pending', 'recovery', 'remote', 'running', 'online', 'changed', 'available', 'auto', 'gpuHardware', 'remoteSession', 'textInput', 'touchInput', 'penInput', 'decoderPrestarted',
  // audio-path-v1 flags (see streamStatsNumeric).
  'audioOutFloat', 'audioBufferFollows', 'audioFastTrack', 'audioMuted', 'audioOpusUnusable',
  // gamepad-v1: the session was granted (see streamStatsNumeric).
  'gamepad']);
// Independent outputs (모든 모니터), media engine and power codes.
const codes = new Set(['unknown_failure', 'network_error', 'invalid_response', 'request_failed', 'authentication_required', 'session_expired', 'desktop_not_found', 'host_unavailable', 'host_disconnected', 'host_offline', 'host_maintenance', 'session_cleanup_pending', 'capabilities_pending', 'virtual_display_required', 'no_interactive_session', 'streaming_unavailable', 'display_control_unavailable', 'display_not_supported', 'display_busy', 'display_in_progress', 'display_operation_failed', 'display_operation_unknown', 'display_operation_timeout', 'display_operation_not_found', 'display_configuration_failed', 'display_count_mismatch', 'display_timeout', 'worker_failed', 'operation_cancelled', 'invalid_display_request', 'invalid_display_count', 'too_many_display_attempts', 'power_in_progress', 'rdp_not_supported', 'desktop_busy', 'session_busy', 'controller_in_use', 'taken_over', 'other_user', 'initial_viewport_unavailable', 'invalid_initial_viewport', 'viewport_encoder_limits_unavailable', 'invalid_viewport_encoder_limits', 'track_streaming_unavailable', 'local_display_layout_unavailable', 'local_display_layout_unsupported', 'console_preparation_failed', 'console_preparation_timeout', 'native_display_not_ready', 'native_topology_recovery_required', 'initial_track_viewport_timeout', 'track_resize_timeout', 'track_resize_failed', 'invalid_stream_message', 'websocket_handshake_or_transport', 'media_platform_error', 'media_timeout', 'independent_outputs_unavailable', 'engine_busy', 'invalid_stream', 'media_backpressure', 'multiple_monitors_required', 'presentation_failed', 'power_status_unavailable', 'invalid_power_state', 'pc_wake_unavailable', 'pc_wake_no_sender', 'pc_wake_host_old', 'pc_wake_no_network', 'wake_timeout', 'wake_send_failed', 'pc_awake_unavailable', 'pc_awake_no_answer', 'pc_awake_refused', 'power_task_failed', 'too_many_power_attempts', 'power_busy', 'proxmox_unreachable', 'proxmox_invalid_response', 'power_task_not_found', 'invalid_power_action', 'session_replaced', 'window_closed', 'resize_failed', 'display_change_failed', 'unsupported_display_mode', 'monitor_not_available', 'administrator_required', 'console_binding_changed', 'console_busy', 'console_in_use', 'console_ready', 'console_timeout', 'console_transfer_failed', 'console_transfer_pending', 'console_unavailable', 'native_provider_required', 'rdp_session_active', 'rdp_session_disconnected', 'reboot_required', 'virtual_device_not_ready', 'windows_identity_mismatch', 'windows_identity_required', 'windows_login_required', 'windows_session_ambiguous', 'windows_session_locked', 'windows_session_unknown', 'takeover_context_stale', 'takeover_context_expired', 'invalid_takeover_context', 'invalid_context_protocol', 'session_context_unavailable']);
const id = value => typeof value === 'string' && /^[A-Za-z0-9_-]{1,80}$/.test(value);
codes.add('active_session_limit'); // Bounded login admission; never a token or device identity.
// Fixed first-party signin-stream-v1 outcomes only. No peer error text or
// unrecognized suffix is admitted by this finite list.
for (const code of ['signin_stream_unavailable', 'invalid_signin_request', 'signin_authority_lost', 'invalid_signin_info', 'invalid_signin_ack', 'signin_phase_changed']) codes.add(code);
codes.add('server_restarting'); // 502/503/504 or a reset while the broker itself restarts.
// The broker's own refusals of a connect or a request (relay.mjs, http.mjs), as the apps record them: a failed reconnect says why.
for (const code of ['relay_busy', 'session_not_found', 'session_access_unavailable', 'session_reauthentication_required', 'signin_stream_unavailable', 'invalid_signin_request', 'invalid_connection_mode', 'invalid_resize_protocol', 'invalid_clipboard_protocol', 'invalid_udp_direct_protocol', 'invalid_profile_tracks', 'invalid_stream_options', 'too_many_attempts', 'too_many_takeover_attempts', 'too_many_vm_audio_attempts', 'origin_not_allowed', 'invalid_desktop_id', 'unexpected_body', 'body_too_large', 'invalid_json', 'request_aborted', 'method_not_allowed', 'not_found', 'host_diagnostics_unavailable']) codes.add(code);
// The relay's connect refusals (relay.mjs, 409), e.g. a Host restarting for its update: not registered yet,
// or not yet able to stream. Kept literally (the client's code test reads this file).
for (const code of ['host_not_registered', 'stream_unavailable', 'desktop_unavailable', 'desktop_changed', 'host_machine_mismatch', 'monitor_unavailable', 'vm_audio_busy', 'proxmox_not_configured', 'proxmox_settings_changed', 'host_diagnostics_update_required']) codes.add(code);
for (const code of ['frame_layout_unsupported','frame_memory_unavailable','frame_memory_insufficient','encoder_format_unsupported']) codes.add(code);
for (const code of ['initial_viewport_timeout', 'initial_viewport_mismatch', 'initial_frame_timeout', 'video_timeout', 'output_video_timeout', 'decoder_failed', 'output_decoder_stalled', 'decoder_stalled', 'media_status_failed', 'resize_timeout', 'resize_frame_timeout', 'capture_failed', 'encoder_failed', 'host_revoked', 'server_stopping', 'connection_overloaded', 'display_changed', 'session_ended', 'authorization_revoked', 'relay_closed', 'host_timeout', 'loopback_error', 'client_backpressure']) codes.add(code);
const uuid = value => typeof value === 'string' && /^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}$/i.test(value);
codes.add('viewport_frame_timeout');codes.add('viewport_apply_timeout');
// Broker-owned emergency console, fixed outcomes only; no upstream URL,
// ticket, VNC challenge, framebuffer or free-form reason is collected.
for (const code of ['console_permission_denied','console_identity_unavailable','console_identity_changed','console_vm_unavailable','console_no_display','console_certificate_error','console_invalid_upstream','console_crypto_unavailable','console_rfb_unsupported','console_protocol_error','console_clipboard_denied','console_limits_exceeded','console_limit_reached','console_backpressure','console_cancelled','console_timeout','console_transport_closed','console_auth_failed','console_unavailable','console_session_not_found']) codes.add(code);
// Clipboard outcomes.
for (const code of ['clipboard_busy', 'clipboard_cancelled', 'clipboard_changed', 'clipboard_commit_uncertain', 'clipboard_disk_full', 'clipboard_empty', 'clipboard_file_locked', 'clipboard_file_unavailable', 'clipboard_hash_mismatch', 'clipboard_invalid_message', 'clipboard_invalid_url', 'clipboard_limits_exceeded', 'clipboard_pair_timeout', 'clipboard_policy_denied', 'clipboard_read_failed', 'clipboard_session_closed', 'clipboard_session_limit', 'clipboard_text_invalid', 'clipboard_timeout', 'clipboard_transfer_failed', 'clipboard_transport_closed', 'clipboard_unavailable', 'clipboard_watch_unavailable', 'clipboard_write_failed', 'unsupported_clipboard_format']) codes.add(code);
// usb-v1: fixed outcomes of sharing a local USB device (docs/usb-redirection.md).
// Listed literally (the client's code test reads this file).
for (const code of ['usb_class_denied', 'usb_hid_boot_denied', 'usb_isochronous_denied', 'usb_descriptor_invalid', 'usb_class_not_granted', 'usb_vhci_unavailable', 'usb_limit_reached', 'usb_attach_failed', 'usb_busy', 'usb_user_stopped', 'usb_device_removed', 'usb_vm_detached', 'usb_policy_changed', 'usb_device_error', 'usb_session_closed', 'usb_driver_missing', 'usb_driver_install_failed', 'usb_vhci_unprotected', 'usb_setup_failed', 'usb_restart_required', 'usb_invalid_message', 'usb_out_of_order', 'usb_limits_exceeded', 'usb_rate_limit', 'usb_backpressure', 'usb_pair_timeout', 'usb_transport_closed', 'usb_unavailable', 'usb_invalid_url', 'usbdk_missing', 'usbdk_install_failed', 'usbdk_signature_invalid', 'usbdk_restart_required', 'usbdk_installer_missing', 'usbdk_not_running', 'usb_capture_failed', 'usb_transfer_failed', 'usb_device_busy', 'usb_limit_session', 'usb_capture_timeout', 'usb_prepare_timeout', 'usb_return_unknown', 'usb_request_stuck', 'usb_device_not_returned']) codes.add(code);
// UsbDk already gives the device to another remote window or
// program, and 이 창으로 옮기기 whose other window did not let the device go in time.
for (const code of ['usb_device_redirected', 'usb_move_timeout']) codes.add(code);
// Release-signature clients: an update refused for a missing or mismatching
// project release signature (multitap-windows-release-signature-v1).
codes.add('signature_invalid');
// Client update downloads: network, server, disk and verification outcomes
// (product_updates.dart downloadFailureCodes) and the installer checks; with
// the versions (logVersion), requests made and KiB on disk when it ended.
for (const code of ['download_network', 'download_timeout', 'download_server_error', 'download_not_found', 'download_http_status', 'download_disk_full', 'download_file_error', 'download_size_mismatch', 'download_failed', 'hash_mismatch', 'package_version_mismatch', 'installer_start_failed', 'invalid_catalog']) codes.add(code);
for (const key of ['current', 'latest', 'attempts', 'receivedKib']) numeric.add(key);
// earlier-ends-v1 (apps/windows_client/lib/data/earlier_ends.dart): an earlier run of the Windows app did not end by itself.
// appStarted records with one of these codes: Windows recorded a crash, the app was ended while not answering, or it was ended
// from outside with nothing recorded. Numbers only: how long ago (ms), the version, the exception code, the faulting module's
// kind, a hash of its file name, its build stamp and the offset in it.
for (const code of ['app_crashed', 'app_hung', 'app_ended']) codes.add(code);
for (const key of ['endAgoMs', 'endVersion', 'endCode', 'endModule', 'endModuleHash', 'endModuleStamp', 'endOffset']) numeric.add(key);
// android-ends-v1 (AndroidEarlierEnds.kt): the Android app's, with the same codes. Android's own reason and status, the app's importance
// then, whether a desktop was open, and of an error in the app's code the hashes of its class and of the app class it came from, and the line.
for (const key of ['endReason', 'endStatus', 'endImportance', 'endTypeHash', 'endPlaceHash', 'endLine']) numeric.add(key);
boolean.add('endStreaming');
// session-resume-v1 (client lib/data/session_resume.dart ResumeTally), in a streamStats row with a resume in its window: how many,
// and of the longest one the time without a socket, the dials, and the connection attempts of the dial that worked and their time.
for (const key of ['resumes', 'resumeGapMs', 'resumeDials', 'resumeConnects', 'resumeConnectMs']) numeric.add(key);
// channel-resume-v1: a side channel closed because the stream is away for a moment, and the broker's own ends of a clipboard
// channel. Recorded as unknown_failure before.
for (const code of ['clipboard_stream_away', 'drive_stream_away', 'usb_stream_away', 'clipboard_backpressure', 'clipboard_out_of_order', 'clipboard_rate_limit']) codes.add(code);
// The relay's own session end reasons, recorded as sent.
for (const code of ['client_disconnected', 'client_error', 'client_failed', 'client_stopped', 'client_timeout', 'clipboard_policy_changed', 'display_reconfigure', 'display_result_invalid', 'host_backpressure', 'host_error', 'host_rate_limit', 'invalid_control', 'invalid_input', 'invalid_media', 'invalid_resize_info', 'invalid_stream_info', 'invalid_track_control', 'invalid_track_info', 'invalid_track_media', 'invalid_track_ready', 'invalid_track_restore', 'invalid_track_stats', 'tracks_host_backpressure', 'tracks_host_disconnected', 'tracks_host_error', 'tracks_host_rate_limit', 'tracks_prepare_timeout', 'tracks_source_stalled', 'tracks_source_timeout']) codes.add(code);
// Broker-initiated ends (an update asked to disconnect now;
// a Host dropped for an invalid console-preparation reply).
for (const code of ['host_update', 'invalid_console_result']) codes.add(code);
// drive-v1: file request, Host mapping and pair outcomes (docs/drive-redirection.md).
// Listed literally (the client's code test reads this file); drive.mjs keeps
// the same sets for the relay.
for (const code of ['drive_not_found', 'drive_exists', 'drive_not_empty', 'drive_read_only', 'drive_denied', 'drive_link_refused', 'drive_invalid_path', 'drive_share_unknown', 'drive_busy', 'drive_no_space', 'drive_is_directory', 'drive_not_directory', 'drive_io_failed', 'drive_webclient_unavailable', 'drive_letter_unavailable', 'drive_map_failed', 'drive_invalid_message', 'drive_limits_exceeded', 'drive_out_of_order', 'drive_rate_limit', 'drive_backpressure', 'drive_timeout', 'drive_pair_timeout', 'drive_transport_closed', 'drive_policy_changed', 'drive_unavailable', 'drive_user_unavailable', 'drive_invalid_url', 'drive_session_closed', 'drive_webclient_old_limit', 'drive_file_too_large']) codes.add(code);
// The relay's `detail` of a Host connection that ended
// (relay.mjs hostErrorDetail / host-closing-v1 / host-redial-v1), recorded instead of host_error.
export const hostEndDetails = ['host_frame_invalid', 'host_message_too_large', 'host_text_invalid', 'host_message_fragmented', 'host_transport_error', 'host_service_stopping', 'host_protocol_rejected', 'host_closing', 'host_redial'];
for (const code of hostEndDetails) codes.add(code);
const time = value => typeof value === 'string' && value.length <= 32 && /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}(?:\d{3})?Z$/.test(value) && Number.isFinite(Date.parse(value)) && new Date(value).toISOString().slice(0, 23) === value.slice(0, 23);
// Kept 30 days, 131,072 batches per account and 524,288 in all (records.mjs has the limits and says where the
// rows are stored: records.client_diagnostics, a file of its own since 1.2.126).
// Within those bounds routine successful inventory polling must
// not displace connection, update, display or failure evidence.
// Periodic streaming statistics are routine too: a long session's windows
// must not displace connection, update, display or failure evidence.
// A batch's kind is stored once as `evidence` (1: holds anything but routine
// polling/statistics). Ranking every row through json_each on each upload cost
// ~18 ms of event loop per upload at 4096 rows; this SQL form only fills rows an
// older broker wrote (store.mjs).
export const clientDiagnosticEvidenceSql = `CASE WHEN EXISTS (SELECT 1 FROM json_each(report,'$.events') event WHERE ${evidenceEventSql('event.value')}) THEN 1 ELSE 0 END`;
// The newest batches stay whatever they hold: ranked by kind alone, a statistics
// window lost to a full account's older evidence the moment it arrived. A PC and a
// phone on one account fill 128 in under an hour (the phone's windows
// are gone before they can be read); 384 (recordLimits.clientNewest) is a few hours of both.
const routineInventory = event => !Object.hasOwn(event, 'code') && (event.event === 'streamStats' || event.event === 'streamStall' || event.event === 'inventory' && event.values.ok === true);
export const clientDiagnosticEvidence = report => report.events.some(event => !routineInventory(event)) ? 1 : 0;

// How many batches one account (userId) or all (null) have: read from the counts the triggers keep,
// never counted over the rows (10 ms for one account at 65,000 batches).
export function clientDiagnosticCount(store, userId = null) {
  return userId === null ? store.db.prepare('SELECT coalesce(sum(batches),0) n FROM records.client_diagnostic_counts').get().n
    : store.db.prepare('SELECT batches n FROM records.client_diagnostic_counts WHERE user_id=?').get(userId)?.n ?? 0;
}
// Keeps `limit` batches of one account (userId) or of all (null): the newest
// recordLimits.clientNewest whatever they hold, then evidence before routine
// rows, newer before older. Deletes at most `most` rows per call, so an excess
// left by anything else is worked off in small steps (retention.mjs).
// Each statement is told its index: the newest of an account are found through (user_id), the rows to go
// through (user_id,evidence) or (evidence), in which the rows of one kind lie oldest first.
export function boundClientDiagnostics(store, userId, limit, most = recordStep) {
  const one = userId !== null, args = one ? [userId] : [];
  const excess = Math.min(most, clientDiagnosticCount(store, userId) - limit);
  if (excess <= 0) return 0;
  const boundary = store.db.prepare(`SELECT id FROM records.client_diagnostics ${one ? 'INDEXED BY client_diagnostics_user WHERE user_id=?' : ''} ORDER BY id DESC LIMIT 1 OFFSET ${limitsOf(store).clientNewest - 1}`).get(...args)?.id;
  if (boundary === undefined) return 0;
  return Number(store.db.prepare(`DELETE FROM records.client_diagnostics WHERE id IN (SELECT id FROM records.client_diagnostics INDEXED BY ${one ? 'client_diagnostics_user_evidence WHERE user_id=? AND' : 'client_diagnostics_evidence WHERE'} id<? ORDER BY evidence,id LIMIT ?)`).run(...args, boundary, excess).changes);
}
// Batches past their time, the oldest first and at most `most` in one statement.
export function expireClientDiagnostics(store, now, most = recordStep) {
  return Number(store.db.prepare('DELETE FROM records.client_diagnostics WHERE id IN (SELECT id FROM records.client_diagnostics INDEXED BY client_diagnostics_received WHERE received_at<? ORDER BY received_at LIMIT ?)').run(now - recordRetentionMs(store), most).changes);
}

// Projection, rather than arbitrary log text. Reports remain client assertions,
// never inputs to authorization, display readiness or host identity decisions.
export function safeClientDiagnosticReport(raw) {
  if (!raw || raw.protocol !== 'client-diagnostics-v1' || typeof raw.runId !== 'string' || !/^[a-f0-9]{32}$/.test(raw.runId) || !Number.isSafeInteger(raw.sequence) || raw.sequence < 1 || raw.sequence > 0xffffffff || !Array.isArray(raw.events) || raw.events.length < 1 || raw.events.length > 16) return null;
  if (raw.version !== null && (typeof raw.version !== 'string' || !/^\d{1,6}\.\d{1,6}\.\d{1,6}(?:\+\d{1,10})?$/.test(raw.version))) return null;
  const rows = [];
  for (const row of raw.events) {
    if (!row || !events.has(row.event) || !time(row.time) || !row.values || typeof row.values !== 'object' || Array.isArray(row.values)) return null;
    const safe = { time: row.time, event: row.event, values: {} };
    for (const [key, value] of Object.entries(row.values)) {
      if (Object.hasOwn(diagnosticBounds, key) && (!Number.isSafeInteger(value) || value < 0 || value > diagnosticBounds[key])) continue;
      if (numeric.has(key) && Number.isInteger(value) && value >= 0 && value <= 0xffffffff || boolean.has(key) && typeof value === 'boolean') safe.values[key] = value;
    }
    if (row.desktopId !== undefined) { if (!id(row.desktopId)) return null; safe.desktopId = row.desktopId; }
    for (const key of ['operationId', 'sessionId', 'requestId']) {
      if (row[key] !== undefined) { if (!uuid(row[key])) return null; safe[key] = row[key]; }
    }
    if (row.mode === 'stream') safe.mode = row.mode;
    if (row.code !== undefined) safe.code = codes.has(row.code) ? row.code : 'unknown_failure';
    rows.push(safe);
  }
  const safe = { protocol: 'client-diagnostics-v1', runId: raw.runId, sequence: raw.sequence, version: raw.version, events: rows };
  return Buffer.byteLength(JSON.stringify(safe)) <= 16384 ? safe : null;
}

export function receiveClientDiagnostics(store, user, input, now = Date.now()) {
  const report = safeClientDiagnosticReport(input);
  if (!report) throw new HttpError(400, 'invalid_client_diagnostics');
  // A desktop can go between the event and the upload, or go on under a new id (desktop-kind.mjs). Its rows are left
  // out, and what the app says of other desktops and of itself still counts.
  const kept = report.events.filter(row => !row.desktopId || store.assignedDesktop(user.id, row.desktopId));
  if (!kept.length) throw new HttpError(404, 'desktop_not_found');
  report.events = kept;
  try { store.transaction(() => {
    const limits = limitsOf(store);
    expireClientDiagnostics(store, now);
    const added = store.db.prepare('INSERT INTO records.client_diagnostics(user_id,received_at,run_id,sequence,report,evidence) VALUES(?,?,?,?,?,?) ON CONFLICT(user_id,run_id,sequence) DO NOTHING').run(user.id, now, report.runId, report.sequence, JSON.stringify(report), clientDiagnosticEvidence(report)).changes;
    boundClientDiagnostics(store, user.id, limits.clientPerUser);
    boundClientDiagnostics(store, null, limits.clientTotal);
    // records-room-v1: on a disk that is nearly full a new batch takes the place of an old one.
    if (added && recordsFull(store, now)) boundClientDiagnostics(store, null, clientDiagnosticCount(store) - 1, 1);
  }); } catch (error) { recordsFault(store, error, now); throw error; }
  recordsSettle(store);
  return { accepted: true, protocol: report.protocol, runId: report.runId, sequence: report.sequence, streamStatsProtocol, streamStallProtocol };
}

export function clientDiagnostics(store, desktopId = null, now = Date.now()) {
  // Generic application records are visible only in the global administrator
  // view, never attributed to whichever VM happens to be open. Which desktops a
  // batch is about is written beside it when it is stored
  // (records.client_diagnostic_desktops), so one desktop's batches are read by
  // an index. Each statement is told its index and the order of its tables: the
  // rows come newest first without a sort, and reading stops at the 128 shown.
  const shown = 128, since = now - recordRetentionMs(store);
  const batches = evidenceOnly => desktopId === null
    ? store.db.prepare(`SELECT d.id,d.received_at,d.report,u.username FROM records.client_diagnostics d ${evidenceOnly ? 'INDEXED BY client_diagnostics_evidence' : 'NOT INDEXED'} CROSS JOIN users u ON u.id=d.user_id WHERE d.received_at>=?${evidenceOnly ? ' AND d.evidence=1' : ''} ORDER BY d.id DESC`).iterate(since)
    : store.db.prepare(`SELECT d.id,d.received_at,d.report,u.username FROM records.client_diagnostic_desktops k ${evidenceOnly ? 'INDEXED BY client_diagnostic_desktops_evidence' : 'NOT INDEXED'} CROSS JOIN records.client_diagnostics d ON d.id=k.batch_id CROSS JOIN users u ON u.id=d.user_id WHERE k.desktop_id=?${evidenceOnly ? ' AND k.evidence=1' : ''} AND d.received_at>=? ORDER BY k.batch_id DESC`).iterate(desktopId, since);
  // Events newest first (batches newest first, each batch's events last first);
  // read lazily, so a poll parses only the batches it shows.
  function* events(evidenceOnly) {
    for (const batch of batches(evidenceOnly)) {
      const report = safeClientDiagnosticReport(JSON.parse(batch.report));
      if (!report) continue;
      for (let index = report.events.length - 1; index >= 0; index--) {
        const event = report.events[index];
        if (desktopId !== null && event.desktopId !== desktopId) continue;
        yield { key: batch.id * 16 + index, row: { ...event, account: batch.username, version: report.version, runId: report.runId, sequence: report.sequence, receivedAt: new Date(batch.received_at).toISOString(), source: 'client' } };
      }
    }
  }
  // Select useful events (only evidence batches hold them) before filling the
  // remaining slots with the newest polling, then show them newest first. The
  // fill never reaches past the newest 128 events.
  const selected = new Map();
  for (const entry of events(true)) { if (selected.size === shown) break; if (!routineInventory(entry.row)) selected.set(entry.key, entry.row); }
  for (const entry of events(false)) { if (selected.size === shown) break; if (!selected.has(entry.key)) selected.set(entry.key, entry.row); }
  return { protocol: 'client-diagnostics-v1', retentionDays: limitsOf(store).days, events: [...selected].sort((a, b) => b[0] - a[0]).map(([, row]) => row) };
}
