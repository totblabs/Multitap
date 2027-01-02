import 'audio_stats.dart';
import 'direct_picture_media.dart';
import 'frame_watch.dart';
import 'gamepad.dart';
import 'host_loop_stats.dart';
import 'show_rate.dart';
import 'stream_telemetry.dart';
import 'stream_observability.dart';

/// Diagnostic protocol the broker acknowledges before a client may send
/// `streamStats`; released brokers reject the whole batch otherwise.
const streamStatsProtocol = 'stream-stats-v1';

/// Receives one window's report; the broker API decides whether to send it.
typedef StreamStatsSink = void Function(Map<String, Object> values);

/// Integer/boolean fields of one `streamStats` diagnostic row. Rates are
/// scaled (fps ×10, times in µs) because the wire accepts integers only.
const streamStatsFields = <String>{
  'hostQueuePackets', 'hostQueueBytes', 'hostQueueOldestUs', 'hostWriteUs',
  'readbackUs', 'readbackMaxUs', 'serviceCpuPct10', 'workerCpuPct10',
  'relayQueueBytes', 'relayForwardUs', 'relayVideoQueuePackets',
  'relayVideoQueueOldestUs', 'clientInboxPackets', 'clientInboxBytes',
  'clientInboxOldestUs', 'inputGateWaitUs', 'inputGateWaitMaxUs',
  'inputGateWaitCount', 'inputGateQueuePackets',
  'samples',
  'windowMs',
  'width',
  'height',
  // Already accepted by released brokers. With independent outputs, decoded
  // FPS/counters sum the outputs; decode time is per call, queue age is shared,
  // and dimensions are the primary stream's. Texture FPS counts Flutter takes,
  // not the native companion's scan-out. Never read the sum as each monitor's Hz.
  'monitors',
  'srcWidth',
  'srcHeight',
  'decodeFps10',
  'decodeFpsMin10',
  // Independent outputs only: the window mean of the slowest output's
  // decoded / Host captured / Host encoded rate in each reading (x10), so a
  // monitor that falls behind shows apart from the summed rates. Brokers
  // before these fields drop them; the row itself stays valid.
  'decodeFpsLow10',
  'captureFpsLow10',
  'encodeFpsLow10',
  'textureFps10',
  'captureFps10',
  'encodeFps10',
  'receiveKbps',
  'bitrateKbps',
  'targetKbps',
  // The most an automatic rate may take: the desktop's own ceiling, or the
  // user's (8000 in 절약). Absent at a fixed rate; older brokers drop it.
  'ceilingKbps',
  'auto',
  'networkDelayMs',
  'rttMs',
  'rttMaxMs',
  // The relay's own measurement of the Host leg of this PC's ping (relay ->
  // Host -> relay; the largest in the window, ms), so a slow round trip can
  // be placed on one side of the relay. Absent with older brokers, which also
  // drop the field; the row itself stays valid.
  'rttHostMaxMs',
  'videoGapMaxMs',
  'hostWorkUs',
  'hostP95Us',
  'hostMaxUs',
  'captureUs',
  'convertUs',
  'encodeUs',
  'decodeUs',
  // Of decodeUs on the GPU path: the texture conversion, and of that the wait
  // for the GPU to finish (absent on the CPU path and from older apps).
  'gpuConvertUs',
  'gpuWaitUs',
  // decode-path-v1: a video packet entering the engine -> its picture ready for
  // Flutter (mean, us), and why the session decodes the way it does (0 the
  // switch is off, 1 hardware not measured yet, 2 hardware keeps up, 3 CPU
  // being measured, 4 CPU sooner, 5 hardware after the CPU was no better, 6
  // hardware because the graphics adapter is not known and nothing is learned).
  'publishDelayUs',
  'decodeChoice',
  'decodeMaxUs',
  'queueMaxMs',
  'skipped',
  'losslessTiles',
  'losslessKbps',
  'losslessMoves',
  'losslessResyncs',
  'losslessRestarts',
  'losslessRebases',
  'inputHostP50Us',
  'inputHostP95Us',
  'inputFrameP50Us',
  'inputFrameP95Us',
  'topologyMaxUs',
  'captureMaxUs',
  'convertMaxUs',
  'encodeMaxUs',
  // texture-pacing-v1: mean decoded -> taken by Flutter wait and Flutter's
  // texture upload (us), frames queued behind a waiting frame and frames
  // skipped in this window (counts; `skipped` above is the stream total).
  'textureWaitUs',
  'textureUploadUs',
  'queuedFrames',
  'skippedFrames',
  // show-rate-v1 (show_rate.dart), counts of this window unless said: real
  // pictures that arrived for showing; those never shown, by the rule that
  // dropped them (a full queue, a standing backlog, a wait over 0.1 s), and
  // of the standing backlog those a queue cost that stood a quarter second
  // under takes on time;
  // waiting frames a lossless republish replaced or that were one, and
  // publications that were a republish; takes that left a picture waiting,
  // takes that followed such a one without a pause and the mean time
  // between the two (us; its inverse is the most pictures a second the PC
  // drew); readings the rule judged and those it found the PC behind in;
  // the present queue's depth (latest).
  'shownPictures',
  'presentLostDepth',
  'presentLostBacklog',
  'presentLostStood',
  'presentLostStale',
  'presentReplaced',
  'republishedFrames',
  'backlogTakes',
  'takeIntervals',
  'takeIntervalUs',
  'showReadings',
  'showBehind',
  'presentDepth',
  // Flutter's own frames as its engine reported them in this window: how
  // many, the raster thread's mean and longest time for one (drawing and
  // presenting, us), and the mean and longest time from a frame's start to
  // its end (us).
  'rasterFrames',
  'rasterUs',
  'rasterMaxUs',
  'frameSpanUs',
  'frameSpanMaxUs',
  // direct-present-v1: pictures handed straight to Windows in this window
  // (of those textureFps10 counts), the times that began, the times Flutter
  // did not draw in time at the end of it; and, after a failure and until it
  // began again, the Windows code and the step (windows/runner/
  // direct_picture.h; until app 1.1.103 the first failure was for good).
  'directFrames',
  'directEntered',
  'directLate',
  'directFailure',
  'directStep',
  // How the client renders: hardware GPU (false = WARP / basic render
  // driver), texture path (0 = CPU pixel buffer, 1 = GPU surface), the
  // composition rate Flutter paces frames at, client in a Remote Desktop session.
  'gpuHardware',
  'texturePath',
  'displayHz',
  'remoteSession',
  // This PC's Wi-Fi while the stream runs: 0 no connected Wi-Fi adapter, 1
  // streaming mode on and background scans off, 2 one of the two, 3 neither;
  // the Win32 code of a refusal; scans completed in this window.
  'wlanMode',
  'wlanError',
  'wlanScans',
  // wlan-watch-v1, while a Wi-Fi adapter is connected: the channel last
  // known, the weakest signal (dBm below zero) and the lowest receive link
  // speed of the window, the times it connected anew and changed channel,
  // the times the two settings were found lost and set again;
  // for the window's scans, the settings that were not in force (1 streaming
  // mode, 2 background scans, 3 both; 0 none) and Windows' location service
  // (1 a use began within the minute before, with the ms; 2 one was going
  // on; 0 neither).
  'wlanChannel',
  'wlanNegDbm',
  'wlanLinkMbps',
  'wlanLinks',
  'wlanHops',
  'wlanRearms',
  'wlanScanSet',
  'wlanScanLocation',
  'wlanScanLocationMs',
  // What could hold the app's thread, which draws its windows: how long the
  // WLAN service took to answer the stream's start and the graphics card to be
  // made ready (both on threads of their own), and the longest anything held
  // it, 250 ms or more, with what it was: a call to the media engine (1 start,
  // 2 start of independent outputs, 3 stop, 4 prepare, 5 packet, 6 statistics,
  // 7 input capture, 8 release of a held picture, 9 another), a window message
  // outside every call (10, with its number) or another channel's call
  // (20 and up: windows/runner/held_calls.h).
  'wlanAnswerMs',
  'gpuPrepareMs',
  'keyWaitMs',
  'heldCallMs',
  'heldCall',
  'heldMessage',
  // Where H.264 decodes (0 CPU, 1 hardware on the render adapter, 2 another
  // adapter) and its PCI vendor id. Brokers before these fields drop them.
  'decodeTier',
  'decodeVendor',
  // Android: the low-latency configuration the H.264 decoder accepted (bits:
  // 1 KEY_LOW_LATENCY, 2 real-time priority, 4 operating rate, 8 vendor keys,
  // 16 FEATURE_LowLatency declared) and the vendor key set its name matched
  // (0 none, 1 Qualcomm, 2 Exynos, 3 Kirin, 4 Amlogic, 5 MediaTek). Brokers
  // before these fields drop them.
  'decoderLowLatency',
  'decoderVendorKeys',
  // Backpressure that does not end the stream: video
  // packets that found the native decode queue full and waited, and audio
  // dropped to keep the playback queue within 200 ms (ms of 48 kHz audio).
  'mediaWaits',
  'audioDropMs',
  // A session that found its way back after its socket was lost
  // (session_resume.dart ResumeTally).
  'resumes',
  'resumeGapMs',
  'resumeDials',
  'resumeConnects',
  'resumeConnectMs',
  // Where input -> frame goes (latest rolling p50/p95, us). Host clock
  // (absent from older Hosts): injection -> capture tick of the changed frame, that
  // tick -> encoder output. This PC's clock: tagged packet arrival -> native
  // engine accepted it, accepted -> handed to the texture. The rest of
  // inputFrame is client -> host and host encoder -> this PC's arrival.
  'hostInputCaptureP50Us',
  'hostInputCaptureP95Us',
  'hostCaptureEncodedP50Us',
  'hostCaptureEncodedP95Us',
  'inputPushP50Us',
  'inputDecodeP50Us',
  // hostInputCapture split at the arrival of the newest WGC frame of the
  // changed tick (latest rolling p50/p95, us; absent from older Hosts):
  // injection -> arrival (the application, the guest's compositor and WGC's
  // delivery), arrival -> capture tick start (the Host loop's pacing), and the Host's
  // tagged inputs of its 30 s with / without that time.
  'hostInputArrivedP50Us',
  'hostInputArrivedP95Us',
  'hostArrivedCaptureP50Us',
  'hostArrivedCaptureP95Us',
  'hostArrivedSamples',
  'hostArrivedUnknown',
  // The Host capture loop's time outside its stages, its capture backend and
  // the WGC update interval (host_loop_stats.dart). Brokers before these
  // fields drop them; the row itself stays valid.
  ...hostLoopFields,
  // The tagged packet after the encoder (latest rolling p50/p95, us). Host
  // clock (absent from older Hosts): encoder output -> its WebSocket write start,
  // and that write. Relay clock (absent from older brokers): the host's complete
  // message -> written toward this PC. This PC's clock: the tag's arrival ->
  // the packet's arrival (its bytes after the first), and its size (bytes).
  'hostSendQueueP50Us',
  'hostSendQueueP95Us',
  'hostSendWriteP50Us',
  'hostSendWriteP95Us',
  'relayForwardP50Us',
  'relayForwardP95Us',
  'inputTransferP50Us',
  'inputTransferP95Us',
  'inputFrameBytes',
  // Per input (frame-timing-v1 tags): the host's tag write -> the packet's
  // arrival here, the uplink estimate and the host's durations removed.
  'inputDownlinkP50Us',
  'inputDownlinkP95Us',
  // Android input in the window (counts only, never content): touch mode
  // (0 direct, 1 trackpad), taps, fingers put down as real Windows touch
  // (direct mode), right clicks, drags started, wheel steps,
  // pinches, keyboard opens, text-input-v1 commits and their UTF-16 units,
  // characters typed as key presses (Hosts without text-input-v1), characters
  // that could not be sent, PC keys pressed, hardware mouse button changes,
  // and whether the session negotiated text-input-v1. Brokers before these
  // fields drop them; the row itself stays valid.
  'touchMode',
  'taps',
  'touches',
  'rightClicks',
  'dragStarts',
  'wheelSteps',
  'pinches',
  'keyboardOpens',
  'textCommits',
  'textUnits',
  'textKeyChars',
  'textDropped',
  'keyPresses',
  'mouseButtons',
  'textInput',
  // Android picture sizing: the Windows display scale the Host applied
  // (display-scale-v1, percent; 0 = not applied), the one asked for, and
  // device pixels per remote pixel (absent while zoomed or fitted).
  'displayScale',
  'displayScaleWanted',
  'pixelScale',
  // Android direct touch: whether the session negotiated touch-input-v1,
  // touch frames sent in the window and the most contacts held at once
  // (counts only, never positions).
  'touchInput',
  'touchFrames',
  'touchContacts',
  // The Android pen: whether the session negotiated pen-input-v1, pen frames
  // sent in the window, the strokes among them, those that began with the
  // side button and those it was pressed in later (counts only, never
  // positions).
  'penInput',
  'penFrames',
  'penStrokes',
  'penButtonStrokes',
  'penButtonLate',
  // The lines beside a finger (edge-grab-v1), only in a window in which a
  // finger asked: questions, lines the desktop named, those that lit up, were
  // taken, or were moved away from otherwise, and the longest wait for an
  // answer (ms).
  'edgeAsked',
  'edgeLines',
  'edgeLit',
  'edgeTaken',
  'edgePassed',
  'edgeMs',
  // Who lets an Android device's desktop have the keys Android acts on itself
  // (Alt+Tab, the Windows key): 0 nobody, 1 Android (API 36.1 on), 2 Samsung
  // (the Windows key alone), 3 both.
  'systemKeys',
  // A real keyboard at an Android device: keys pressed in the window that the
  // desktop got, and those that stayed with Android and the app (how many,
  // never which).
  'boardKeys',
  'boardKeysLeft',
  // pad-frame-v1: how an Android device's touchpad says its movement while the
  // app has the pointer: 1 as the person goes, 2 to 4 turned by a quarter, a
  // half and three quarters, and turned back by the app.
  'padTurn',
  // stream-size-v1: the Host's picture scale of the source (per mille), why
  // it is smaller (EncodeLimit code: 0 none, 1 decoder size, 2 decoder rate,
  // 3 client decode load, 4 Host encoder load, 5 administrator cap) and this
  // client's decoder busy share (per mille 0..1000, window mean: 203 is 20.3%,\n  // never above 1000; the share of wall time a frame was inside the decoder).
  'encodeScale',
  'encodeLimit',
  'decoderBusy',
  // client-load-v1: this app's CPU share of the whole PC, the PC's CPU, the
  // app's GPU video-decode and 3D engine use (tenths of a percent, 0..1000;
  // absent when not measured). Brokers before these fields drop them.
  'appCpuPct10',
  'systemCpuPct10',
  'gpuDecodePct10',
  'gpu3dPct10',
  // udp-media-v1 probe, no media (Phase 2): outcome (1 reachable, 2 socket
  // error, 3 name lookup failed, 4 BIND timeout, 5 no PONG; absent without a
  // grant or before the outcome), burst RTT p50/p95 and loss (%), index of the
  // relay that answered, keepalive PINGs sent and unanswered this session.
  'udpProbe',
  'udpRttP50Ms',
  'udpRttP95Ms',
  'udpLossPct',
  'udpRelayIndex',
  'udpKeepSent',
  'udpKeepLost',
  // Phase 3, only once the keys are done: the path video counts from (0 WebSocket,
  // 1 UDP), returns from UDP to WebSocket and datagrams given up as lost.
  'udpActivePath',
  'udpDirectPath',
  'udpDirectRttMs',
  'udpRelayRttMs',
  'udpFallbacks',
  'udpGaps',
  // Android leg: KEYFRAME requests sent, 1 s stretches on UDP with nothing
  // newer made whole (the Host's 271 cause 3) and the last one's wait (1
  // decoder queue full, 2 refused, 3 loss given up, 4 another epoch, 5 a
  // repair, 6 nothing of it arrived).
  'udpKeyRequests',
  'udpStalls',
  'udpStallCause',
  // 1 while the last reading of the native leg failed.
  'udpLegFailed',
  // audio-stats-v1 (audio_stats.dart): this client's jitter buffer and the
  // Host's capture and send path. Brokers before these fields drop them.
  ...audioStatsFields,
  // With sound on: the stream's audio format (1 PCM, 2 Opus audio-opus-v1)
  // and the native player's last error as an unsigned 32-bit status (0 none;
  // Windows: its HRESULT, Android: 0xffffffff for any failure).
  'audioFormat',
  'audioError',
  // audio-path-v1 (Android, audio_stats.dart): which decoder, its output
  // format, the track's start level and buffer, audio focus, the API level.
  ...audioPathFields,
  // Windows leg, lifetime: video that waited for a full decode queue, skips to
  // the next key frame, NACK datagrams (udpKeyRequests above: KEYFRAME sent).
  'udpQueueWaits',
  'udpQueueSkips',
  'udpNacks',
  // parity-v1 (the leg's lifetime): parity datagrams that came, and lost
  // fragments rebuilt from them without a NACK.
  'udpParities',
  'udpRepaired',
  // quick-nack-v1 (the leg's lifetime): runs of datagrams the path skipped, by
  // length (1, 2, 3-4, 5-16, 17-64, more), datagrams that came out of order,
  // the longest one came late, and what a NACK waits now.
  'udpRuns1',
  'udpRuns2',
  'udpRuns4',
  'udpRuns16',
  'udpRuns64',
  'udpRunsMore',
  'udpLate',
  'udpLateMaxUs',
  'udpNackDelayUs',
  // stream-stall-v1: displayed-video gaps of 250 ms or more in the window and
  // the longest (ms); each one is also its own streamStall row.
  'stalls',
  'stallMaxMs',
  // The frame rate the Host's capture loop paces at now (its encode-limit
  // controller may lower it below the requested rate before the picture size).
  'fpsTarget',
  // gamepad-v1 (gamepad.dart GamepadTally): granted, pads held, states sent
  // and refused, rumbles received. Brokers before these fields drop them.
  ...gamepadStatsFields,
};

/// One reading of the values the 연결 통계 dialog shows, taken on the
/// session's 1 s statistics tick.
class StreamStatsSample {
  const StreamStatsSample({
    this.observability,
    required this.width,
    required this.height,
    this.sourceWidth,
    this.sourceHeight,
    this.decodedFps,
    this.decodedFpsLowest,
    this.textureFps,
    this.receivedMbps,
    this.rttMs,
    this.rttHostMaxMs,
    this.clientDecodeMs,
    this.gpuConvertMs,
    this.gpuWaitMs,
    this.publishDelayMs,
    this.decodeChoice,
    this.clientDecodeMaxMs,
    this.clientQueueMs,
    this.skippedDecodedFrames,
    this.appliedBitrate,
    this.losslessTiles,
    this.losslessKbps,
    this.losslessMoves,
    this.losslessResyncs,
    this.losslessRestarts,
    this.losslessRebases,
    this.host,
    this.inputHostP50Ms,
    this.inputHostP95Ms,
    this.inputFrameP50Ms,
    this.inputFrameP95Ms,
    this.inputPushP50Ms,
    this.inputDecodeP50Ms,
    this.inputTransferP50Ms,
    this.inputTransferP95Ms,
    this.inputFrameBytes,
    this.inputDownlinkP50Ms,
    this.inputDownlinkP95Ms,
    this.textureWaitMs,
    this.textureUploadMs,
    this.textureQueuedFrames,
    this.skippedFrames,
    this.show,
    this.showReading,
    this.presentDepth,
    this.frames,
    this.gpuHardware,
    this.remoteSession,
    this.texturePath,
    this.displayHz,
    this.wlanMode,
    this.wlanError,
    this.wlanScans,
    this.wlanChannel,
    this.wlanNegDbm,
    this.wlanLinkMbps,
    this.wlanLinks,
    this.wlanHops,
    this.wlanRearms,
    this.wlanScanSet,
    this.wlanScanLocation,
    this.wlanScanLocationMs,
    this.wlanAnswerMs,
    this.gpuPrepareMs,
    this.keyWaitMs,
    this.direct,
    this.heldCallMs,
    this.heldCall,
    this.heldMessage,
    this.mediaWaits,
    this.videoGapMaxMs,
    this.audioDroppedFrames,
    this.encodeScale,
    this.encodeLimit,
    this.decoderBusy,
    this.appCpuPct10,
    this.systemCpuPct10,
    this.gpuDecodePct10,
    this.gpu3dPct10,
    this.decodeTier,
    this.decodeVendor,
    this.decoderLowLatency,
    this.decoderVendorKeys,
    this.udpProbe,
    this.audio,
    this.audioFormat,
    this.audioError,
    this.audioPath,
    this.stalls,
    this.stallMaxMs,
    this.fpsTarget,
    this.hostLoop,
  });

  /// The Host loop readings since the last sample (HostLoopTally.take); null
  /// without any (older Hosts, no Host statistics in that second).
  final Map<String, int>? hostLoop;

  /// audio-stats-v1 changes of this reading; null without audio.
  final AudioStatsReading? audio;

  /// See RemoteSession.audioFormat / audioErrorCode; null with sound off.
  final int? audioFormat, audioError;

  /// audio-path-v1 values of this reading (audioPathValues); the report
  /// carries the latest. Null or empty for an engine without them.
  final Map<String, Object>? audioPath;

  /// stream-stall-v1 of this reading: new stalls and the longest (ms).
  final int? stalls, stallMaxMs;

  /// The Host's applied capture rate (stream.stats fpsTarget).
  final int? fpsTarget;

  /// The session's UdpMedia.report at this reading: fixed numbers, already
  /// session totals, so the report carries the latest. Null without a grant.
  final Map<String, int>? udpProbe;

  /// Tenths of a percent (see RemoteSession.appCpuPct10).
  final Map<String, Object?>? observability;
  final int? appCpuPct10, systemCpuPct10, gpuDecodePct10, gpu3dPct10;

  /// stream-size-v1: the Host's latest picture scale (per mille) and its
  /// EncodeLimit code, and this client's decoder busy share (per mille).
  final int? encodeScale, encodeLimit, decoderBusy;

  /// Counts of this 1 s reading: packets that waited for a full native
  /// decode queue, and 48 kHz audio frames the playback queue dropped.
  final int? mediaWaits, audioDroppedFrames;

  /// Longest wait between two video packets in this 1 s reading.
  final double? videoGapMaxMs;

  /// texture-pacing-v1 values of this 1 s reading (means and counts).
  final double? textureWaitMs, textureUploadMs;
  final int? textureQueuedFrames, skippedFrames;

  /// show-rate-v1 values of this 1 s reading (see RemoteSession).
  final ShowTick? show;
  final ShowReading? showReading;
  final int? presentDepth;
  final FrameTally? frames;

  /// Render facts of the client (see RemoteSession).
  final bool? gpuHardware, remoteSession;
  final int? texturePath, displayHz;

  /// This PC's Wi-Fi (see RemoteSession); wlanScans counts this reading's.
  final int? wlanMode, wlanError, wlanScans;

  /// wlan-watch-v1 (see RemoteSession): the link as last sampled, this
  /// reading's new connections and channel changes, and its newest scan.
  final int? wlanChannel, wlanNegDbm, wlanLinkMbps, wlanLinks, wlanHops;
  final int? wlanScanSet, wlanScanLocation, wlanScanLocationMs, wlanRearms;

  /// Told in the reading they became known in (see RemoteSession).
  final int? wlanAnswerMs, gpuPrepareMs, keyWaitMs;
  final DirectPictureTick? direct;
  final int? heldCallMs, heldCall, heldMessage;

  /// Where H.264 decodes (0 CPU, 1 hardware on the render adapter, 2 on
  /// another one) and that adapter's PCI vendor id.
  final int? decodeTier, decodeVendor;

  /// Android: what the H.264 decoder was configured with (see RemoteSession).
  final int? decoderLowLatency, decoderVendorKeys;

  /// input-latency-v1 percentiles; already a rolling window of samples, so
  /// the report carries the latest values rather than an average of them.
  final double? inputHostP50Ms, inputHostP95Ms;
  final double? inputFrameP50Ms, inputFrameP95Ms;

  /// The client's share of input -> frame (InputLatencySummary.framePush /
  /// frameDecode p50).
  final double? inputPushP50Ms, inputDecodeP50Ms;

  /// The tagged packet's tag -> packet arrival (InputLatencySummary.transfer)
  /// and its size in bytes.
  final double? inputTransferP50Ms, inputTransferP95Ms, inputFrameBytes;

  /// InputLatencySummary.downlink p50/p95.
  final double? inputDownlinkP50Ms, inputDownlinkP95Ms;
  final int width, height;
  final int? sourceWidth, sourceHeight, appliedBitrate, skippedDecodedFrames;
  final int? losslessTiles;

  /// Scrolls the Host sent as a move since the stream began (tiles-v2).
  final int? losslessMoves;

  /// tiles-resync-v1: restarts this client asked for after a poison, and the
  /// restarted sources its engine took (counts since the stream began).
  final int? losslessResyncs, losslessRestarts;

  /// tiles-keep-v1: tile packets the engine took that followed an older packet
  /// than its last (a count since the stream began).
  final int? losslessRebases;
  final double? decodedFps, textureFps, receivedMbps, rttMs;

  /// The relay's own measurement of the Host leg of the ping (relay -> Host
  /// -> relay), the largest since the previous reading (ms); null when the
  /// relay reported none (HostStreamTelemetry.relayHostRttMaxMs).
  final int? rttHostMaxMs;

  /// Independent outputs: the slowest output's decoded rate (decodedFps sums them).
  final double? decodedFpsLowest;
  final double? clientDecodeMs, clientDecodeMaxMs, clientQueueMs;
  final double? gpuConvertMs, gpuWaitMs, publishDelayMs;
  final int? decodeChoice;
  final double? losslessKbps;

  /// Fresh host telemetry only; stale host values are not repeated.
  final HostStreamTelemetry? host;
}

class _Mean {
  double _sum = 0;
  int _count = 0;
  void add(double? value) {
    if (value == null || !value.isFinite || value < 0) return;
    _sum += value;
    _count++;
  }

  int? scaled(double factor) =>
      _count == 0 ? null : _bounded(_sum / _count * factor);
}

class _Max {
  double? _value;
  void add(double? value) {
    if (value == null || !value.isFinite || value < 0) return;
    if (_value == null || value > _value!) _value = value;
  }

  int? scaled(double factor) =>
      _value == null ? null : _bounded(_value! * factor);
}

class _Min {
  double? _value;
  void add(double? value) {
    if (value == null || !value.isFinite || value < 0) return;
    if (_value == null || value < _value!) _value = value;
  }

  int? scaled(double factor) =>
      _value == null ? null : _bounded(_value! * factor);
}

class _Sum {
  int? _value;
  void add(int? value) {
    if (value == null || value < 0) return;
    _value = (_value ?? 0) + value;
  }

  int? get value => _value == null ? null : _bounded(_value!.toDouble());
}

int _bounded(double value) => value.round().clamp(0, 0xffffffff);

/// show-rate-v1 values of a window: sums of the readings' counts, and times
/// as means over what they timed (not over readings).
class _Showing {
  final _pictures = _Sum(), _lostDepth = _Sum(), _lostBacklog = _Sum();
  final _lostStale = _Sum(), _replaced = _Sum(), _republished = _Sum();
  final _lostStood = _Sum();
  final _backlogTakes = _Sum(), _timed = _Sum();
  final _readings = _Sum(), _behind = _Sum(), _frames = _Sum();
  final _rasterMax = _Max(), _spanMax = _Max();
  double _timedMs = 0, _rasterUs = 0, _spanUs = 0;

  void add(ShowTick? tick, ShowReading? reading, FrameTally? frames) {
    if (tick != null) {
      _pictures.add(tick.pictures);
      _lostDepth.add(tick.lostDepth);
      _lostBacklog.add(tick.lostBacklog);
      _lostStood.add(tick.lostStood);
      _lostStale.add(tick.lostStale);
      _replaced.add(tick.replaced);
      _republished.add(tick.republished);
      _backlogTakes.add(tick.backlogTakes);
      _timed.add(tick.timed);
      if (tick.timedMs.isFinite && tick.timedMs > 0) _timedMs += tick.timedMs;
    }
    if (reading != null) {
      _readings.add(1);
      _behind.add(reading.behind ? 1 : 0);
    }
    if (frames != null && frames.frames > 0) {
      _frames.add(frames.frames);
      _rasterUs += frames.rasterUs;
      _spanUs += frames.spanUs;
      _rasterMax.add(frames.rasterMaxUs.toDouble());
      _spanMax.add(frames.spanMaxUs.toDouble());
    }
  }

  Map<String, int?> report() {
    final timed = _timed.value ?? 0, frames = _frames.value ?? 0;
    return {
      'shownPictures': _pictures.value,
      'presentLostDepth': _lostDepth.value,
      'presentLostBacklog': _lostBacklog.value,
      'presentLostStood': _lostStood.value,
      'presentLostStale': _lostStale.value,
      'presentReplaced': _replaced.value,
      'republishedFrames': _republished.value,
      'backlogTakes': _backlogTakes.value,
      'takeIntervals': _timed.value,
      'takeIntervalUs': timed > 0 ? _bounded(_timedMs * 1000 / timed) : null,
      'showReadings': _readings.value,
      'showBehind': _behind.value,
      'rasterFrames': _frames.value,
      'rasterUs': frames > 0 ? _bounded(_rasterUs / frames) : null,
      'rasterMaxUs': _rasterMax.scaled(1),
      'frameSpanUs': frames > 0 ? _bounded(_spanUs / frames) : null,
      'frameSpanMaxUs': _spanMax.scaled(1),
    };
  }
}

/// Averages (and a few extremes) of a session's statistics over a reporting
/// window, so one diagnostic row stands for e.g. 30 s of streaming rather
/// than a single noisy 1 s reading. Holds no pixels, input or text.
class StreamStatsWindow {
  StreamStatsWindow({
    this.period = const Duration(seconds: 30),
    this.firstPeriod = const Duration(seconds: 10),
  });

  /// The first window is short so a brief session still leaves one report.
  final Duration period, firstPeriod;
  int _reports = 0;
  int? _startUs;
  int _samples = 0;
  StreamStatsSample? _last;
  var _decode = _Mean(), _texture = _Mean(), _capture = _Mean();
  var _encode = _Mean(), _receive = _Mean(), _rtt = _Mean(), _work = _Mean();
  var _captureMs = _Mean(), _convert = _Mean(), _encodeMs = _Mean();
  var _clientDecode = _Mean(), _lossless = _Mean(), _delay = _Mean();
  var _gpuConvert = _Mean(), _gpuWait = _Mean(), _publishDelay = _Mean();
  var _decodeMin = _Min();
  var _decodeLow = _Mean(), _captureLow = _Mean(), _encodeLow = _Mean();
  var _rttMax = _Max(), _p95 = _Max(), _hostMax = _Max(), _decodeMax = _Max();
  var _videoGapMax = _Max(), _rttHostMax = _Max();
  var _queue = _Max(), _tiles = _Max();
  var _topologyMax = _Max(), _captureMax = _Max();
  var _convertMax = _Max(), _encodeMax = _Max();
  var _wait = _Mean(), _upload = _Mean();
  var _queued = _Sum(), _skipped = _Sum(), _wlanScans = _Sum();
  var _showing = _Showing();
  var _wlanLinks = _Sum(), _wlanHops = _Sum(), _wlanRearms = _Sum();
  var _directFrames = _Sum(), _directEntered = _Sum(), _directLate = _Sum();
  var _wlanNegDbm = _Max(), _wlanLinkMbps = _Min(), _wlanLocationMs = _Min();
  int? _wlanChannel, _wlanScanSet, _wlanLocation;
  var _wlanAnswer = _Max(), _gpuPrepare = _Max(), _keyWait = _Max();
  int? _heldCallMs, _heldCall, _heldMessage;
  var _mediaWaits = _Sum(), _audioDropped = _Sum();
  var _decoderBusy = _Mean();
  var _appCpu = _Mean(), _systemCpu = _Mean(), _gpuDecode = _Mean();
  var _gpu3d = _Mean();
  var _audio = AudioStatsWindow();
  var _stalls = _Sum(), _stallMax = _Max();
  int? _fpsTarget;
  var _hostLoop = HostLoopTally();
  double? _inputHost50, _inputHost95, _inputFrame50, _inputFrame95;
  double? _inputPush50, _inputDecode50;
  double? _transfer50, _transfer95, _frameBytes, _downlink50, _downlink95;
  HostInputFrameMetrics? _hostInput;
  SendPathMetrics? _hostSend, _relayForward;

  static int? _latest(double? ms) =>
      ms == null || !ms.isFinite || ms < 0 ? null : _bounded(ms * 1000);

  int get samples => _samples;

  /// Size of the window's samples; a new size starts a new window.
  (int, int)? get size => _last == null ? null : (_last!.width, _last!.height);

  void add(StreamStatsSample sample, int nowUs) {
    _startUs ??= nowUs;
    _samples++;
    _last = sample;
    _decode.add(sample.decodedFps);
    _decodeMin.add(sample.decodedFps);
    _decodeLow.add(sample.decodedFpsLowest);
    _texture.add(sample.textureFps);
    _receive.add(sample.receivedMbps);
    _rtt.add(sample.rttMs);
    _rttMax.add(sample.rttMs);
    _rttHostMax.add(sample.rttHostMaxMs?.toDouble());
    _videoGapMax.add(sample.videoGapMaxMs);
    _clientDecode.add(sample.clientDecodeMs);
    _gpuConvert.add(sample.gpuConvertMs);
    _gpuWait.add(sample.gpuWaitMs);
    _publishDelay.add(sample.publishDelayMs);
    _decodeMax.add(sample.clientDecodeMaxMs);
    _queue.add(sample.clientQueueMs);
    _tiles.add(sample.losslessTiles?.toDouble());
    _lossless.add(sample.losslessKbps);
    _wait.add(sample.textureWaitMs);
    _upload.add(sample.textureUploadMs);
    _queued.add(sample.textureQueuedFrames);
    _skipped.add(sample.skippedFrames);
    _showing.add(sample.show, sample.showReading, sample.frames);
    _wlanScans.add(sample.wlanScans);
    _wlanLinks.add(sample.wlanLinks);
    _wlanHops.add(sample.wlanHops);
    _wlanRearms.add(sample.wlanRearms);
    _wlanNegDbm.add(sample.wlanNegDbm?.toDouble());
    _wlanLinkMbps.add(sample.wlanLinkMbps?.toDouble());
    _wlanChannel = sample.wlanChannel ?? _wlanChannel;
    // Two scans in one window: every setting either found lost; a use of
    // location that began just before one of them says more than one that was
    // going on, and that more than none.
    final set = sample.wlanScanSet, location = sample.wlanScanLocation;
    if (set != null) _wlanScanSet = (_wlanScanSet ?? 0) | set;
    if (location != null) {
      const rank = [0, 2, 1];
      final had = _wlanLocation;
      if (had == null || rank[location] > rank[had]) _wlanLocation = location;
    }
    _wlanLocationMs.add(sample.wlanScanLocationMs?.toDouble());
    _wlanAnswer.add(sample.wlanAnswerMs?.toDouble());
    _gpuPrepare.add(sample.gpuPrepareMs?.toDouble());
    _keyWait.add(sample.keyWaitMs?.toDouble());
    _directFrames.add(sample.direct?.frames);
    _directEntered.add(sample.direct?.entered);
    _directLate.add(sample.direct?.late);
    final heldMs = sample.heldCallMs;
    if (heldMs != null && heldMs > (_heldCallMs ?? -1)) {
      _heldCallMs = heldMs;
      _heldCall = sample.heldCall;
      _heldMessage = sample.heldMessage;
    }
    _mediaWaits.add(sample.mediaWaits);
    _audioDropped.add(sample.audioDroppedFrames);
    _audio.add(sample.audio);
    _decoderBusy.add(sample.decoderBusy?.toDouble());
    _appCpu.add(sample.appCpuPct10?.toDouble());
    _systemCpu.add(sample.systemCpuPct10?.toDouble());
    _gpuDecode.add(sample.gpuDecodePct10?.toDouble());
    _gpu3d.add(sample.gpu3dPct10?.toDouble());
    _stalls.add(sample.stalls);
    _stallMax.add(sample.stallMaxMs == null || sample.stallMaxMs == 0 ? null : sample.stallMaxMs!.toDouble());
    _fpsTarget = sample.fpsTarget ?? _fpsTarget;
    _hostLoop.add(sample.hostLoop);
    _inputHost50 = sample.inputHostP50Ms ?? _inputHost50;
    _inputHost95 = sample.inputHostP95Ms ?? _inputHost95;
    _inputFrame50 = sample.inputFrameP50Ms ?? _inputFrame50;
    _inputFrame95 = sample.inputFrameP95Ms ?? _inputFrame95;
    _inputPush50 = sample.inputPushP50Ms ?? _inputPush50;
    _inputDecode50 = sample.inputDecodeP50Ms ?? _inputDecode50;
    _transfer50 = sample.inputTransferP50Ms ?? _transfer50;
    _transfer95 = sample.inputTransferP95Ms ?? _transfer95;
    _frameBytes = sample.inputFrameBytes ?? _frameBytes;
    _downlink50 = sample.inputDownlinkP50Ms ?? _downlink50;
    _downlink95 = sample.inputDownlinkP95Ms ?? _downlink95;
    final host = sample.host;
    if (host != null) {
      _hostInput = host.inputFrame ?? _hostInput;
      _hostSend = host.inputSend ?? _hostSend;
      _relayForward = host.relayForward ?? _relayForward;
      _capture.add(host.capturedFps);
      _encode.add(host.encodedFps);
      _captureLow.add(host.lowestCapturedFps);
      _encodeLow.add(host.lowestEncodedFps);
      _delay.add(host.networkDelayMs);
      final pipeline = host.pipeline;
      if (pipeline != null) {
        _work.add(pipeline.workMs);
        _p95.add(pipeline.p95Ms);
        _hostMax.add(pipeline.maxMs);
        _captureMs.add(pipeline.captureMs);
        _convert.add(pipeline.convertMs);
        _encodeMs.add(pipeline.encodeMs);
        _topologyMax.add(pipeline.topologyMaxMs);
        _captureMax.add(pipeline.captureMaxMs);
        _convertMax.add(pipeline.convertMaxMs);
        _encodeMax.add(pipeline.encodeMaxMs);
      }
    }
  }

  bool due(int nowUs) =>
      _startUs != null &&
      nowUs - _startUs! >=
          (_reports == 0 ? firstPeriod : period).inMicroseconds;

  /// The window's report, or null before any sample; resets the window.
  Map<String, Object>? take(int nowUs) {
    final last = _last;
    final start = _startUs;
    if (last == null || start == null || _samples == 0) return null;
    final host = last.host;
    final values = <String, Object?>{
      if (last.observability != null)
        for (final entry in clientObservationBounds.entries)
          if (streamStatsFields.contains(entry.key) &&
              last.observability![entry.key] is int &&
              (last.observability![entry.key] as int) >= 0 &&
              (last.observability![entry.key] as int) <= entry.value)
            entry.key: last.observability![entry.key],
      'samples': _samples,
      'windowMs': _bounded((nowUs - start) / 1000),
      'width': last.width,
      'height': last.height,
      'srcWidth': last.sourceWidth,
      'srcHeight': last.sourceHeight,
      'decodeFps10': _decode.scaled(10),
      'decodeFpsMin10': _decodeMin.scaled(10),
      'decodeFpsLow10': _decodeLow.scaled(10),
      'captureFpsLow10': _captureLow.scaled(10),
      'encodeFpsLow10': _encodeLow.scaled(10),
      'textureFps10': _texture.scaled(10),
      'captureFps10': _capture.scaled(10),
      'encodeFps10': _encode.scaled(10),
      'receiveKbps': _receive.scaled(1000),
      'bitrateKbps': last.appliedBitrate == null
          ? null
          : _bounded(last.appliedBitrate! / 1000),
      'targetKbps': host?.bitrateTarget == null
          ? null
          : _bounded(host!.bitrateTarget! / 1000),
      'ceilingKbps': host?.bitrateMax == null
          ? null
          : _bounded(host!.bitrateMax! / 1000),
      'auto': host?.automaticBitrate,
      'networkDelayMs': _delay.scaled(1),
      'rttMs': _rtt.scaled(1),
      'rttMaxMs': _rttMax.scaled(1),
      'rttHostMaxMs': _rttHostMax.scaled(1),
      'videoGapMaxMs': _videoGapMax.scaled(1),
      'hostWorkUs': _work.scaled(1000),
      'hostP95Us': _p95.scaled(1000),
      'hostMaxUs': _hostMax.scaled(1000),
      'captureUs': _captureMs.scaled(1000),
      'convertUs': _convert.scaled(1000),
      'encodeUs': _encodeMs.scaled(1000),
      'decodeUs': _clientDecode.scaled(1000),
      'gpuConvertUs': _gpuConvert.scaled(1000),
      'gpuWaitUs': _gpuWait.scaled(1000),
      'publishDelayUs': _publishDelay.scaled(1000),
      'decodeChoice': last.decodeChoice,
      'decodeMaxUs': _decodeMax.scaled(1000),
      'queueMaxMs': _queue.scaled(1),
      'skipped': last.skippedDecodedFrames,
      'losslessTiles': _tiles.scaled(1),
      'losslessKbps': _lossless.scaled(1),
      'losslessMoves': last.losslessMoves,
      'losslessResyncs': last.losslessResyncs,
      'losslessRestarts': last.losslessRestarts,
      'losslessRebases': last.losslessRebases,
      'inputHostP50Us': _latest(_inputHost50),
      'inputHostP95Us': _latest(_inputHost95),
      'inputFrameP50Us': _latest(_inputFrame50),
      'inputFrameP95Us': _latest(_inputFrame95),
      'hostInputCaptureP50Us': _latest(_hostInput?.injectToCaptureP50Ms),
      'hostInputCaptureP95Us': _latest(_hostInput?.injectToCaptureP95Ms),
      'hostCaptureEncodedP50Us': _latest(_hostInput?.captureToEncodedP50Ms),
      'hostCaptureEncodedP95Us': _latest(_hostInput?.captureToEncodedP95Ms),
      'hostInputArrivedP50Us': _latest(_hostInput?.injectToArrivedP50Ms),
      'hostInputArrivedP95Us': _latest(_hostInput?.injectToArrivedP95Ms),
      'hostArrivedCaptureP50Us': _latest(_hostInput?.arrivedToCaptureP50Ms),
      'hostArrivedCaptureP95Us': _latest(_hostInput?.arrivedToCaptureP95Ms),
      'hostArrivedSamples': _hostInput?.arrivedSamples,
      'hostArrivedUnknown': _hostInput?.arrivedUnknown,
      ...?_hostLoop.take(),
      'inputPushP50Us': _latest(_inputPush50),
      'inputDecodeP50Us': _latest(_inputDecode50),
      'hostSendQueueP50Us': _latest(_hostSend?.firstP50Ms),
      'hostSendQueueP95Us': _latest(_hostSend?.firstP95Ms),
      'hostSendWriteP50Us': _latest(_hostSend?.secondP50Ms),
      'hostSendWriteP95Us': _latest(_hostSend?.secondP95Ms),
      'relayForwardP50Us': _latest(_relayForward?.firstP50Ms),
      'relayForwardP95Us': _latest(_relayForward?.firstP95Ms),
      'inputTransferP50Us': _latest(_transfer50),
      'inputTransferP95Us': _latest(_transfer95),
      'inputFrameBytes': _frameBytes == null || !_frameBytes!.isFinite
          ? null
          : _bounded(_frameBytes!),
      'inputDownlinkP50Us': _latest(_downlink50),
      'inputDownlinkP95Us': _latest(_downlink95),
      'topologyMaxUs': _topologyMax.scaled(1000),
      'captureMaxUs': _captureMax.scaled(1000),
      'convertMaxUs': _convertMax.scaled(1000),
      'encodeMaxUs': _encodeMax.scaled(1000),
      'textureWaitUs': _wait.scaled(1000),
      'textureUploadUs': _upload.scaled(1000),
      'queuedFrames': _queued.value,
      'skippedFrames': _skipped.value,
      ..._showing.report(),
      'presentDepth': last.presentDepth,
      'gpuHardware': last.gpuHardware,
      'texturePath': last.texturePath,
      'displayHz': last.displayHz,
      'wlanMode': last.wlanMode,
      'wlanError': last.wlanError,
      'wlanScans': _wlanScans.value,
      'wlanChannel': _wlanChannel,
      'wlanNegDbm': _wlanNegDbm.scaled(1),
      'wlanLinkMbps': _wlanLinkMbps.scaled(1),
      'wlanLinks': _wlanLinks.value,
      'wlanHops': _wlanHops.value,
      'wlanRearms': _wlanRearms.value,
      'wlanScanSet': _wlanScanSet,
      'wlanScanLocation': _wlanLocation,
      'wlanScanLocationMs': _wlanLocation == 1 ? _wlanLocationMs.scaled(1) : null,
      'wlanAnswerMs': _wlanAnswer.scaled(1),
      'gpuPrepareMs': _gpuPrepare.scaled(1),
      'keyWaitMs': _keyWait.scaled(1),
      'directFrames': _directFrames.value,
      'directEntered': _directEntered.value,
      'directLate': _directLate.value,
      'directFailure': last.direct?.failure,
      'directStep': last.direct?.step,
      'heldCallMs': _heldCallMs,
      'heldCall': _heldCall,
      'heldMessage': _heldMessage,
      'remoteSession': last.remoteSession,
      'decodeTier': last.decodeTier,
      'decodeVendor': last.decodeVendor,
      'decoderLowLatency': last.decoderLowLatency,
      'decoderVendorKeys': last.decoderVendorKeys,
      'mediaWaits': _mediaWaits.value,
      'audioDropMs': _audioDropped.value == null
          ? null
          : _bounded(_audioDropped.value! / 48),
      'encodeScale': last.encodeScale,
      'encodeLimit': last.encodeLimit,
      'decoderBusy': _decoderBusy.scaled(1),
      'appCpuPct10': _appCpu.scaled(1),
      'systemCpuPct10': _systemCpu.scaled(1),
      'gpuDecodePct10': _gpuDecode.scaled(1),
      'gpu3dPct10': _gpu3d.scaled(1),
      'stalls': _stalls.value,
      'stallMaxMs': _stallMax.scaled(1),
      'fpsTarget': _fpsTarget,
      'audioFormat': last.audioFormat,
      'audioError': last.audioError,
      ...?last.audioPath,
      ...?last.udpProbe,
      ..._audio.take(),
    };
    _reset();
    _reports++;
    return {
      for (final entry in values.entries)
        if (entry.value is bool ||
            (entry.value is int && (entry.value as int) >= 0))
          entry.key: entry.value as Object,
    };
  }

  void _reset() {
    _startUs = null;
    _samples = 0;
    _last = null;
    _decode = _Mean();
    _texture = _Mean();
    _capture = _Mean();
    _encode = _Mean();
    _receive = _Mean();
    _rtt = _Mean();
    _work = _Mean();
    _captureMs = _Mean();
    _convert = _Mean();
    _encodeMs = _Mean();
    _clientDecode = _Mean();
    _gpuConvert = _Mean();
    _gpuWait = _Mean();
    _publishDelay = _Mean();
    _lossless = _Mean();
    _delay = _Mean();
    _decodeMin = _Min();
    _decodeLow = _Mean();
    _captureLow = _Mean();
    _encodeLow = _Mean();
    _rttMax = _Max();
    _rttHostMax = _Max();
    _videoGapMax = _Max();
    _p95 = _Max();
    _hostMax = _Max();
    _decodeMax = _Max();
    _queue = _Max();
    _tiles = _Max();
    _wait = _Mean();
    _upload = _Mean();
    _queued = _Sum();
    _skipped = _Sum();
    _showing = _Showing();
    _wlanScans = _Sum();
    _wlanLinks = _Sum();
    _wlanHops = _Sum();
    _wlanRearms = _Sum();
    _directFrames = _Sum();
    _directEntered = _Sum();
    _directLate = _Sum();
    _wlanNegDbm = _Max();
    _wlanLinkMbps = _Min();
    _wlanLocationMs = _Min();
    _wlanChannel = _wlanScanSet = _wlanLocation = null;
    _wlanAnswer = _Max();
    _gpuPrepare = _Max();
    _keyWait = _Max();
    _heldCallMs = _heldCall = _heldMessage = null;
    _mediaWaits = _Sum();
    _audioDropped = _Sum();
    _decoderBusy = _Mean();
    _appCpu = _Mean();
    _systemCpu = _Mean();
    _gpuDecode = _Mean();
    _gpu3d = _Mean();
    _audio = AudioStatsWindow();
    _stalls = _Sum();
    _stallMax = _Max();
    _fpsTarget = null;
    _hostLoop = HostLoopTally();
    _inputHost50 = _inputHost95 = _inputFrame50 = _inputFrame95 = null;
    _inputPush50 = _inputDecode50 = null;
    _transfer50 = _transfer95 = _frameBytes = _downlink50 = _downlink95 = null;
    _hostInput = null;
    _hostSend = _relayForward = null;
    _topologyMax = _Max();
    _captureMax = _Max();
    _convertMax = _Max();
    _encodeMax = _Max();
  }
}
