import 'dart:math' as math;

import '../data/video_geometry.dart';
import '../l10n/l10n.dart';

/// Said wherever a desktop has no sound device: the Host can only send the
/// sound Windows plays on a device. Host 1.1.123 brings a speaker of its own;
/// where it could not, and with an older Host, the administrator adds an audio
/// device in Proxmox.
String get audioDeviceMissingText => l10n.desktopHasNoSoundDevice2;

/// The desktop tile's 다시 시작 필요 badge: a sound device was added in
/// Proxmox and takes effect on the desktop's next restart.
String get audioDevicePendingText => l10n.restartDesktopUseSoundDevice;

/// How the streaming bitrate is chosen. `auto` (bitrate-adaptive-v1) lets the
/// host follow what the relay path carries; `fixed` is the released behaviour.
enum StreamBitrateMode { fixed, auto }

bool validStreamFps(int fps) => fps == 30 || (fps >= 60 && fps <= 240);

/// The frame rates a connection can be held to (StreamOptions.rateCap).
const streamRateCaps = [165, 144, 120, 90, 60];

/// The highest frame rate a connection shown on a monitor of [viewHz] can run
/// at on a desktop whose Host takes [hostFps] (DesktopMachine.maxStreamFps):
/// what 자동 goes up to, and the highest [streamRateCaps] value that can be
/// chosen there.
int streamRateTop(int viewHz, int hostFps) =>
    (viewHz < hostFps ? viewHz : hostFps).clamp(60, 240);

class StreamOptions {
  // Product name; existing stream/media-epoch-v1 negotiation stays compatible.
  static const engineName = 'Multitap';

  /// Released brokers and hosts accept a fixed 4-20 Mbps only.
  static const minimumBitrate = 4000000,
      legacyMaximumBitrate = 20000000,
      adaptiveMaximumBitrate = 100000000;

  /// New sessions use automatic bitrate and follow the viewing monitor when
  /// the Host and decoder support it. Older peers and CPU Hosts use 60 fps.
  /// [negotiated] uses fixed 20 Mbps where automatic bitrate is unsupported.
  static const recommended = StreamOptions(
    fps: 60,
    bitrateMode: StreamBitrateMode.auto,
  );

  /// The encoder box is a codec safety ceiling, not a quality cap: a viewport
  /// stream is encoded at its own size and the Host scales only above its
  /// pixel budget (stream_encode_size.hpp). A 1920x1080 box would encode a
  /// 2960x760 window as 1920x492 and the picture would be upscaled, so it
  /// would look blurry. Same ceiling as the settings panel.
  static const codecMaxWidth = 3840, codecMaxHeight = 2160;

  const StreamOptions({
    this.maxWidth = codecMaxWidth,
    this.maxHeight = codecMaxHeight,
    this.fps = 60,
    // 20 Mbps (the released maximum): unchanged frames are not re-sent, so a
    // still desktop costs little while text stays sharp.
    // With the automatic mode this is the manual value kept for later.
    this.bitrate = 20000000,
    // Every connection the app makes asks for sound (no switch on the PC or
    // Android). False only in tests.
    this.audio = true,
    this.monitor = '0',
    this.bitrateMode = StreamBitrateMode.fixed,
    this.rateCap = 0,
    this.bitrateCap = 0,
  }) : assert(rateCap == 0 || (rateCap >= 60 && rateCap <= 240)),
       assert(
         bitrateCap == 0 ||
             (bitrateCap >= minimumBitrate &&
                 bitrateCap <= adaptiveMaximumBitrate),
       );
  final int maxWidth, maxHeight, fps, bitrate;

  /// The user's ceiling on the frame rate, never sent: 0 lets a connection go
  /// up to the viewing display's rate where the Host and the decoder take it
  /// (the default); a value of [streamRateCaps] holds it there. [fps] is what the request
  /// carries: 30, 60, or the rate a connection was admitted at.
  final int rateCap;

  /// The frame rate choice as the settings show it: 30, a [rateCap], or 0
  /// for the display's rate.
  int get rateChoice => fps == 30 ? 30 : rateCap;

  /// These choices with another frame rate choice ([rateChoice]). The rate a
  /// connection was admitted at is kept while the choice is the same.
  StreamOptions withRateChoice(int choice) => choice == rateChoice
      ? this
      : _with(rate: choice == 30 ? 30 : 60, cap: choice == 30 ? 0 : choice);
  final bool audio;
  final String monitor;
  final StreamBitrateMode bitrateMode;

  /// The user's ceiling on the automatic bitrate, never sent as such: 0 lets
  /// it go up to the desktop's own (the default); 절약 holds it at 8 Mbps.
  /// [negotiated] makes it the `bitrate` of the request. A field of its own,
  /// because [bitrate] beside an automatic choice is only the manual value
  /// kept for later, which must not hold the automatic rate down.
  final int bitrateCap;

  bool get automaticBitrate => bitrateMode == StreamBitrateMode.auto;

  StreamOptions withFps(int value) => value == fps ? this : _with(rate: value);

  /// The same choices under another ceiling of the user's ([bitrateCap]).
  StreamOptions withBitrateCap(int value) =>
      value == bitrateCap ? this : _with(bitrateCap: value);

  /// The same choices under both ceilings the user chose in [other].
  StreamOptions withCeilingsOf(StreamOptions other) =>
      other.rateCap == rateCap && other.bitrateCap == bitrateCap
      ? this
      : _with(cap: other.rateCap, bitrateCap: other.bitrateCap);

  StreamOptions _with({
    int? rate,
    int? bitrate,
    StreamBitrateMode? mode,
    String? monitor,
    int? cap,
    int? bitrateCap,
  }) => StreamOptions(
    maxWidth: maxWidth,
    maxHeight: maxHeight,
    fps: rate ?? fps,
    bitrate: bitrate ?? this.bitrate,
    audio: audio,
    monitor: monitor ?? this.monitor,
    bitrateMode: mode ?? bitrateMode,
    rateCap: cap ?? rateCap,
    bitrateCap: bitrateCap ?? this.bitrateCap,
  );

  /// The request this desktop's broker and host accept. [maximumBitrate] is
  /// the advertised bitrate-adaptive-v1 ceiling, or null for released peers.
  /// Automatic: the ceiling where supported (independent outputs only where
  /// the desktop also runs it for them, [adaptiveOutputs]:
  /// bitrate-adaptive-tracks-v1), otherwise the released fixed 20 Mbps; never
  /// above [bitrateCap] in either.
  /// Manual: bounded by the ceiling.
  StreamOptions negotiated(
    int? maximumBitrate, {
    bool independentOutputs = false,
    bool adaptiveOutputs = false,
  }) {
    final supported =
        maximumBitrate != null && maximumBitrate >= legacyMaximumBitrate;
    final ceiling = supported
        ? math.min(maximumBitrate, adaptiveMaximumBitrate)
        : legacyMaximumBitrate;
    int capped(int rate) => bitrateCap > 0 ? math.min(bitrateCap, rate) : rate;
    if (automaticBitrate &&
        supported &&
        (!independentOutputs || adaptiveOutputs)) {
      return _with(bitrate: capped(ceiling));
    }
    return _with(
      bitrate: automaticBitrate
          ? capped(legacyMaximumBitrate)
          : bitrate.clamp(minimumBitrate, ceiling),
      mode: StreamBitrateMode.fixed,
    );
  }

  /// The same request, remembering that its rate was the automatic choice.
  /// Independent outputs run that choice as a fixed rate ([negotiated]); the
  /// connection keeps this form, so the choice is still automatic in the
  /// settings and in the next connection (a single output negotiates it back
  /// to the adaptive rate). The bitrate stays the one that was sent.
  StreamOptions asAutomaticChoice() =>
      automaticBitrate ? this : _with(mode: StreamBitrateMode.auto);

  /// A window or one-monitor fullscreen session owns exactly output zero.
  /// Quality preferences never carry a previous dual/output-one selection into
  /// a new single-display connection.
  StreamOptions forSingleDisplay() =>
      monitor == '0' ? this : _with(monitor: '0');

  /// The same choices with the codec ceiling as the encoder box. Leaving
  /// 모든 모니터 needs it: that layout's box is one output's size (e.g.
  /// 1920x1080), which a single-output window would otherwise keep as a cap.
  StreamOptions withCodecCeiling() => withBox(codecMaxWidth, codecMaxHeight);

  /// The same choices with another encoder box. stream-size-v1 connections
  /// send two per-side ceilings of 3840 (the decoder limits carry the real
  /// ceiling and a portrait output may be 3840 rows tall).
  StreamOptions withBox(int width, int height) =>
      maxWidth == width && maxHeight == height
      ? this
      : StreamOptions(
          maxWidth: width,
          maxHeight: height,
          fps: fps,
          bitrate: bitrate,
          audio: audio,
          monitor: monitor,
          bitrateMode: bitrateMode,
          rateCap: rateCap,
          bitrateCap: bitrateCap,
        );

  StreamOptions forMonitors(List<RemoteMonitor> monitors) {
    final ids = monitors
        .map((m) => m.id)
        .where((id) => id == '0' || id == '1')
        .toSet();
    if (ids.isEmpty ||
        ids.contains(monitor) ||
        (monitor == 'all' && ids.length == 2)) {
      return this;
    }
    return _with(monitor: ids.contains('0') ? '0' : '1');
  }

  /// Wire form. Fixed options keep the released shape (no `bitrateMode`);
  /// send only [negotiated] options to a broker. A box taller than 2160 rows
  /// (two per-side ceilings up to 3840) goes only to a stream-size-v1 request
  /// (HttpBrokerApi.connect); released brokers keep 3840x2160.
  Map<String, Object> toJson() {
    if (maxWidth < 16 ||
        maxWidth > maximumGeometrySide ||
        maxWidth.isOdd ||
        maxHeight < 16 ||
        maxHeight > maximumGeometrySide ||
        maxHeight.isOdd ||
        !validStreamFps(fps) ||
        bitrate < minimumBitrate ||
        bitrate > adaptiveMaximumBitrate ||
        !['0', '1', 'all'].contains(monitor)) {
      throw ArgumentError('Invalid streaming options.');
    }
    return {
      'maxWidth': maxWidth,
      'maxHeight': maxHeight,
      'fps': fps,
      'bitrate': bitrate,
      'audio': audio,
      'monitor': monitor,
      if (automaticBitrate) 'bitrateMode': 'auto',
    };
  }

  factory StreamOptions.fromJson(Map<String, dynamic> data) {
    final mode = data['bitrateMode'];
    if (mode != null && mode != 'auto' && mode != 'fixed') {
      throw ArgumentError('Invalid streaming options.');
    }
    final result = StreamOptions(
      maxWidth: data['maxWidth'] as int,
      maxHeight: data['maxHeight'] as int,
      fps: data['fps'] as int,
      bitrate: data['bitrate'] as int,
      // The wire value as it is: the broker's echo of a request must match
      // what was asked. The app's
      // own choices always ask for sound (StreamSettingsBody, Android
      // AndroidStreamQuality), and the Windows client stores no choice.
      audio: data['audio'] as bool,
      monitor: data['monitor'] as String? ?? '0',
      bitrateMode: mode == 'auto'
          ? StreamBitrateMode.auto
          : StreamBitrateMode.fixed,
    );
    result.toJson();
    return result;
  }
}

/// Quality modes (backlog #99). A mode sets only the frame rate and the
/// bitrate. The work preset uses the automatic display rate on a capable Host.
/// Both presets preserve sound, decoder and mouse choices.
enum StreamPreset {
  /// The new-connection default.
  work(StreamOptions.recommended),

  /// Slow lines, mobile data and weak PCs: half the frames at an automatic
  /// bitrate of at most 8 Mbps, one of Android's bitrate choices. Automatic,
  /// because only that rate follows a line that carries less and may leave
  /// WebSocket for UDP. A released Host gets the same number as a fixed rate.
  saver(
    StreamOptions(
      fps: 30,
      bitrate: 8000000,
      bitrateMode: StreamBitrateMode.auto,
      bitrateCap: 8000000,
    ),
  );

  const StreamPreset(this.options);
  String get label => switch (this) {
    StreamPreset.work => l10n.work,
    StreamPreset.saver => l10n.saver,
  };

  String get detail => switch (this) {
    StreamPreset.work => l10n.n60FpsAutoBitrate,
    StreamPreset.saver => l10n.n30Fps8MbpsUses,
  };

  /// Its frame rate and bitrate choice (the rest is not used).
  final StreamOptions options;

  /// The mode [choices] ask for on a desktop whose bitrate-adaptive-v1
  /// ceiling is [maximumBitrate] (null: released), or null (사용자 설정).
  /// Compared as negotiated, so 작업 still reads 작업 where it becomes a
  /// fixed 20 Mbps (a released Host, or independent outputs).
  static StreamPreset? of(StreamOptions choices, int? maximumBitrate) {
    final independent = choices.monitor == 'all';
    StreamOptions sent(StreamOptions value) =>
        value.negotiated(maximumBitrate, independentOutputs: independent);
    final asked = sent(choices);
    for (final preset in values) {
      final mode = sent(preset.options);
      // The frame rate choice, not the rate a connection was admitted at: 작업
      // on a 144 Hz monitor runs at 144 and is still 작업.
      if (mode.rateChoice == asked.rateChoice &&
          mode.bitrateMode == asked.bitrateMode &&
          mode.bitrate == asked.bitrate) {
        return preset;
      }
    }
    return null;
  }
}

class RemoteMonitor {
  const RemoteMonitor({
    required this.id,
    required this.width,
    required this.height,
    this.primary = false,
  });
  final String id;
  final int width, height;
  final bool primary;
}
