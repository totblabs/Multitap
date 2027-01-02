import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

import 'broker_api.dart';
import 'broker_probe.dart';
import 'session_activity.dart';
import 'android_watchdog_observation.dart';
import 'audio_codec.dart';
import 'client_diagnostic_codes.dart';
import 'connect_timing.dart';
import 'input_latency.dart';
import 'lock_stream.dart';
import 'remote_cursor.dart';
import 'background_video.dart';
import 'gamepad.dart';
import 'relative_mouse.dart'
    show PointerStanding, pointerHoldMessage;
import 'relay_inbox.dart';
import 'notices.dart' show noticeLiveFeature;
import 'relay_socket.dart';
import 'channel_redial.dart';
import 'connect_race.dart';
import 'clipboard_session.dart';
import 'decode_path_choice.dart';
import 'decode_settings.dart';
import 'direct_picture_media.dart';
import 'frame_watch.dart';
import 'show_rate.dart';
import 'show_rate_settings.dart';
import 'display_scale.dart';
import 'print_session.dart';
import 'drive_session.dart';
import 'remote_input_gate.dart';
import 'session_failure.dart';
import 'session_input_observation.dart';
import 'session_resume.dart';
import 'product_log.dart';
import 'stream_size.dart';
import 'stream_capacity.dart';
import 'host_loop_stats.dart';
import 'stream_stall.dart';
import 'sound_device.dart';
import 'stream_stats_report.dart';
import 'audio_stats.dart';
import 'stream_observability.dart';
import 'client_build_version.dart';
import 'stream_telemetry.dart';
import 'edge_grab.dart';
import 'pen_input.dart';
import 'touch_input.dart';
import 'text_input.dart';
import 'caret_follow.dart';
import 'track_stream.dart';
import 'udp_probe.dart';
import 'usb_redirection.dart';
import '../l10n/l10n.dart';

abstract interface class RemoteMedia {
  Future<int> start(int width, int height);
  Future<void> push(Uint8List packet);
  Future<Map<String, dynamic>> stats();
  Future<bool> capture(bool enabled);
  Future<void> stop();
  Stream<Map<String, dynamic>> get input;
}

/// come-back-keys-v1: a window in front again takes the keyboard it had when
/// it was left. Until a key is typed or [captureUsed], Alt+Tab is still
/// Windows' own there, and leads away as it led here.
abstract interface class ReturningCaptureMedia {
  Future<bool> captureAgain();
  Future<void> captureUsed();
}

abstract interface class RemoteTrackMedia implements RemoteMedia {
  Future<Map<String, int>> startTracks(Map<String, dynamic> configuration);
}

/// Optional local thumbnail revocation. It grants no capture/desktop capability.
abstract interface class RemoteThumbnailPrivacy {
  Future<void> clearThumbnail();
}

/// ToTBSeamless lossless tiles (tiles-v1): a media engine that composites the
/// host's lossless tiles over decoded video. Its session opts in by prefixing
/// RTT ping nonces, the only client field relayed unchanged to the host on
/// both legacy and track channels; hosts without tiles simply echo the pong.
abstract interface class LosslessTileMedia {
  bool get losslessTiles;
}

const losslessTilesPingPrefix = 'lt1-';

/// tiles-v2 (moves): an engine whose compositor also takes moves and
/// rectangles, so a pane of text stays exact while it scrolls. Its opt-in
/// carries this mark after the prefix (`lt1-m<n>`); a Host without moves reads
/// the plain tiles-v1 opt-in in it.
abstract interface class LosslessMoveMedia {
  bool get losslessMoves;
}

const losslessTilesMovesMark = 'm';

/// tiles-resync-v1: an engine whose compositor starts over on a restarted
/// source's packet 1. Engines report this capability when they can consume
/// the restarted source.
abstract interface class LosslessResyncMedia {
  bool get losslessResync;
}

/// tiles-resync-v1: the engine's tiles are poisoned (a sequence gap: over UDP an
/// unrepaired loss or a path switch drops tile packets until the next key
/// frame), so the screen is plain video while the Host believes every tile
/// is there. The opt-in then carries this mark after the moves mark
/// (`lt1-mr<n>`): the Host starts its tile source again and the engine's
/// compositor starts over with that source's packet 1. A Host without it reads
/// the plain opt-in. Asked after [losslessResyncInterval]; while the tiles stay
/// poisoned each wait doubles up to [losslessResyncLongest] (a poison a restart
/// does not end would otherwise resend every tile every few seconds).
const losslessTilesResyncMark = 'r';

/// tiles-keep-v1: an engine whose compositor takes a tile packet that names the
/// packet it follows (lossless_tiles.hpp, TSL2). The opt-in then carries this
/// mark last (`lt1-mk<n>`, `lt1-mrk<n>`). After a lost packet the Host sends
/// such a packet, which drops only the tiles the lost ones touched; before, the
/// gap poisoned the compositor and every tile was sent again. A Host without it
/// reads the opt-in, the moves and the restart request as before.
abstract interface class LosslessKeepMedia {
  bool get losslessKeep;
}

const losslessTilesKeepMark = 'k';
const losslessResyncInterval = Duration(seconds: 3);
const losslessResyncLongest = Duration(seconds: 60);

/// The same session asks for no tiles now (게임 마우스 holds the mouse).
/// Hosts without it read a plain ping and keep their tiles.
const losslessTilesPausePrefix = 'lt0-';

/// input-latency-v1: a media engine that reports (in its stats `inputFrames`,
/// as [pts, queued -> handed-to-texture microseconds]) when the first decoded
/// frame at or after a watched video packet was handed to its texture.
abstract interface class InputFrameWatchMedia {
  Future<void> pushWatched(Uint8List packet);
}

/// stream-size-v1: a media engine that restarts its decoder at a new picture
/// size for the same session without releasing input capture (the Host's
/// picture change of the same source).
abstract interface class PictureChangeMedia {
  Future<int> restart(int width, int height);
}

/// A media engine that keeps the previous picture on screen across a
/// viewport resize (tuning backlog #1: the window went black for 0.5-2 s):
/// [startHolding] starts the decoder for the new size while the previous
/// texture keeps its last frame until [releaseHeld].
abstract interface class HeldPictureMedia {
  bool get holdsPicture;
  Future<int> startHolding(int width, int height);
  Future<void> releaseHeld(int texture);
}

/// sound-over-size-v1: a media engine that ends the picture alone when the
/// desktop changes its size. The sound goes on, and the next start of this
/// engine takes it over; [RemoteMedia.stop] ends both.
abstract interface class KeptSoundMedia {
  Future<void> stopPicture();
}

/// viewportResult: the Host's stages from a resize's stream.info
/// (resize_stages.hpp), under their diagnostic names.
const _hostResizeStages = {
  'suspendMs': 'hostSuspendMs',
  'displayMs': 'hostDisplayMs',
  'sdkMs': 'hostSdkMs',
  'settleMs': 'hostSettleMs',
  'confirmMs': 'hostConfirmMs',
  'startMs': 'hostRestartMs',
  'captureMs': 'hostCaptureStartMs',
  'encoderMs': 'hostEncoderStartMs',
  'audioMs': 'hostAudioStartMs',
};
Map<String, int> hostResizeStages(Object? raw) => raw is! Map
    ? const {}
    : {
        for (final stage in _hostResizeStages.entries)
          if (raw[stage.key] case final int value
              when value >= 0 && value <= 600000)
            stage.value: value,
      };

/// decoder-prestart-v1: a media engine that starts its decoder(s) while the
/// session still waits for its stream info. The Windows CPU decoder's start
/// took 0.1-1.8 s on a loaded VM, at any size, after the stream info. A hint
/// only: the native side reads the actual size from the stream.
abstract interface class DecoderPrestartMedia {
  Future<void> prepareDecoder(int width, int height, int fps, int outputs);
}

/// udp-media-v1: a media engine whose WebSocket packets follow the path rule
/// once the keys are done (windows/runner/udp_path_gate.h).
abstract interface class UdpPathMedia {
  set udpPathRule(bool value);
}

/// cursor-v1: a media engine that shows the host's separated cursor as the
/// real local cursor over the picture. `record` is the payload of one binary
/// media kind-3 message of media `epoch`; `cursorView` reports where the
/// picture is (logical pixels in the view) and the remote source size.
abstract interface class RemoteCursorMedia {
  Future<void> cursor(int epoch, Uint8List record);
  Future<void> cursorView(CursorView view);
}

class NativeRemoteMedia
    implements
        RemoteTrackMedia,
        LosslessTileMedia,
        LosslessMoveMedia,
        LosslessResyncMedia,
        LosslessKeepMedia,
        InputFrameWatchMedia,
        ReturningCaptureMedia,
        RemoteCursorMedia,
        RemoteThumbnailPrivacy,
        PictureChangeMedia,
        HeldPictureMedia,
        DecoderPrestartMedia,
        UdpPathMedia,
        DirectPictureMedia,
        AudioFormatMedia {
  NativeRemoteMedia({
    this.audioEnabled = true,
    this.losslessTiles = false,
    this.hardwareDecode = true,
    this.textInputAllowed = false,
  });
  final bool audioEnabled;

  /// Immutable ordinary-session grant. Missing/false keeps native capture's
  /// released key-only shape, including Android and independent outputs.
  final bool textInputAllowed;

  /// audio-opus-v1: the runner decodes the audio packets as Opus; the released
  /// PCM start arguments otherwise.
  @override
  bool audioOpus = false;
  Map<String, Object> get _audioFormat =>
      audioOpus ? const {'audioFormat': 'opus'} : const {};

  /// The user's "하드웨어 디코딩" choice at the time the stream starts (see
  /// DecodeSettings); the runner falls back to the CPU on its own when this PC
  /// or the stream cannot use it.
  final bool hardwareDecode;
  Map<String, Object>? _videoContext;
  void videoConfiguration(
    int sourceWidth,
    int sourceHeight,
    int fps,
    bool streamSizeV2,
  ) {
    _videoContext = {
      'sourceWidth': sourceWidth,
      'sourceHeight': sourceHeight,
      'fps': fps,
      'streamSizeV2': streamSizeV2,
    };
  }

  @override
  final bool losslessTiles;
  // The Windows runner's compositor applies moves on both of its paths
  // (lossless_tiles.hpp, gpu_lossless.h).
  @override
  bool get losslessMoves => losslessTiles;
  // Both runner engines take a restarted source (lossless_tiles.hpp).
  @override
  bool get losslessResync => losslessTiles;
  // The runner's compositor takes a packet that names the one it follows.
  @override
  bool get losslessKeep => losslessTiles;
  @override
  bool udpPathRule = false;
  int _generation = 0;
  static int _nextLease = 0, _activeLease = 0;
  int _lease = 0;

  /// The lease whose picture [endPicture] ended and whose sound goes on.
  int _soundLease = 0;
  static const _channel = MethodChannel('multitap/remote');
  static const _events = EventChannel('multitap/remote/input');
  static final _inputEvents = _events.receiveBroadcastStream().map(
    (value) => Map<String, dynamic>.from(value as Map),
  );
  @override
  Future<int> start(int width, int height) => _begin(
    'start',
    {
      'audioEnabled': audioEnabled,
      'width': width,
      'height': height,
      'hardwareDecode': hardwareDecode,
      ...?_videoContext,
      ..._audioFormat,
    },
    (value) {
      if (value is! int || value < 0) {
        throw PlatformException(code: 'invalid_media_reply');
      }
      return value;
    },
  );

  @override
  Future<int> restart(int width, int height) => _begin(
    'start',
    {
      'audioEnabled': audioEnabled,
      'width': width,
      'height': height,
      'keepCapture': true,
      'hardwareDecode': hardwareDecode,
      ...?_videoContext,
      ..._audioFormat,
    },
    (value) {
      if (value is! int || value < 0) {
        throw PlatformException(code: 'invalid_media_reply');
      }
      return value;
    },
  );

  /// The Windows runner keeps the held texture (RemoteMediaSession::Start
  /// `hold`); other platforms' engines stop the previous one as before.
  @override
  bool get holdsPicture => defaultTargetPlatform == TargetPlatform.windows;

  @override
  Future<int> startHolding(int width, int height) => _begin(
    'start',
    {
      'audioEnabled': audioEnabled,
      'width': width,
      'height': height,
      'holdPrevious': true,
      'hardwareDecode': hardwareDecode,
      ...?_videoContext,
      ..._audioFormat,
    },
    (value) {
      if (value is! int || value < 0) {
        throw PlatformException(code: 'invalid_media_reply');
      }
      return value;
    },
  );

  @override
  Future<void> prepareDecoder(
    int width,
    int height,
    int fps,
    int outputs,
  ) async {
    // Android's own native bridge has no prestart.
    if (defaultTargetPlatform != TargetPlatform.windows) return;
    _cardAsked = hardwareDecode;
    await _channel.invokeMethod<void>('prepareDecoder', {
      'width': width,
      'height': height,
      'fps': fps,
      'outputs': outputs,
      'hardwareDecode': hardwareDecode,
    });
  }

  /// gpu-prepare-v1: [prepareDecoder] asked the runner to make ready what a
  /// start needs of the graphics card (windows/runner/gpu_prepare.h).
  bool _cardAsked = false;

  /// The longest a start waits for that. A start that asks a busy card itself
  /// holds the thread that draws every window of the app.
  static const cardWait = Duration(seconds: 3);

  /// False: the card is still not ready; this stream starts on the CPU.
  Future<bool> _cardReady() async {
    if (!_cardAsked) return true;
    final waited = Stopwatch()..start();
    while (true) {
      try {
        if (await _channel.invokeMethod<Object?>('gpuPrepared') != false) break;
      } catch (_) {
        break; // the start says what is wrong
      }
      if (waited.elapsed >= cardWait) return false;
      await Future<void>.delayed(const Duration(milliseconds: 10));
    }
    _cardAsked = false;
    return true;
  }

  @override
  Future<void> releaseHeld(int texture) async {
    try {
      await _channel.invokeMethod<bool>('releaseHeld', {
        'lease': _lease < 1 ? 1 : _lease,
        'texture': texture,
      });
    } catch (_) {
      // A later start, stop or window close releases it natively anyway.
    }
  }

  /// Candidate independent output engine. Connection negotiation and separate
  /// local windows must opt in explicitly; this never changes legacy sessions.
  @override
  Future<Map<String, int>> startTracks(Map<String, dynamic> configuration) =>
      _begin(
        'startTracks',
        {
          'configuration': configuration,
          'hardwareDecode': hardwareDecode,
          if (_videoContext != null) 'fps': _videoContext!['fps'],
          if (_videoContext != null)
            'streamSizeV2': _videoContext!['streamSizeV2'],
        },
        (value) {
          if (value is! Map || value.isEmpty || value.length > 2) {
            throw PlatformException(code: 'invalid_media_reply');
          }
          final textures = <String, int>{};
          for (final entry in value.entries) {
            if (!['0', '1'].contains(entry.key) ||
                entry.value is! int ||
                (entry.value as int) < 0) {
              throw PlatformException(code: 'invalid_media_reply');
            }
            textures[entry.key as String] = entry.value as int;
          }
          if (textures.values.toSet().length != textures.length) {
            throw PlatformException(code: 'invalid_media_reply');
          }
          return Map.unmodifiable(textures);
        },
      );

  Future<T> _begin<T>(
    String method,
    Map<String, dynamic> arguments,
    T Function(Object?) decode,
  ) async {
    final generation = ++_generation;
    final previousLease = _lease;
    final soundLease = _soundLease;
    _soundLease = 0;
    final lease = _lease = ++_nextLease;
    _activeLease = lease;
    try {
      final card = !_cardAsked || await _cardReady();
      if (_directAsked) await _directBack();
      if (_activeLease != lease || generation != _generation) {
        throw PlatformException(code: 'session_replaced');
      }
      final response = await _channel.invokeMethod<Object?>(method, {
        'lease': lease,
        ...arguments,
        if (soundLease > 0 && soundLease == previousLease)
          'keepSound': soundLease,
        if (!card) 'hardwareDecode': false,
      });
      final decoded = decode(response);
      if (_activeLease != lease || generation != _generation) {
        throw PlatformException(code: 'session_replaced');
      }
      return decoded;
    } catch (_) {
      if (_activeLease == lease && generation == _generation) _activeLease = 0;
      if (_lease == lease && generation == _generation) _lease = 0;
      // Native cleanup carries the retired owner too. A later connection can
      // start before this reaches Windows without being stopped by it.
      Future<void> retire() async {
        // Admission may fail before native replaced the previous engine. Both
        // exact leases belong to this wrapper; neither can retire a newer L3.
        for (final retired in <int>{
          lease,
          if (previousLease > 0) previousLease,
        }) {
          if (defaultTargetPlatform == TargetPlatform.windows) {
            try {
              await _revokeThumbnailLease(retired);
            } catch (_) {}
          }
          try {
            await _channel
                .invokeMethod<void>('stop', {'lease': retired})
                .timeout(const Duration(seconds: 2));
          } catch (_) {}
        }
      }

      unawaited(retire().catchError((Object _) {}));
      rethrow;
    }
  }

  @override
  Future<void> push(Uint8List packet) => _push(packet, false);

  @override
  Future<void> pushWatched(Uint8List packet) => _push(packet, true);

  Future<void> _push(Uint8List packet, bool watch) async {
    final lease = _lease, generation = _generation;
    if (lease == 0 || _activeLease != lease) {
      throw PlatformException(code: 'session_replaced');
    }
    await sendPacket(lease, packet, watch);
    if (_activeLease != lease || generation != _generation) {
      throw PlatformException(code: 'session_replaced');
    }
  }

  /// Hands one media packet of [lease] to the native engine; the lease checks
  /// around it stay in [NativeRemoteMedia]. Engines with their own packet
  /// channel (Android: AndroidRemoteMedia) override this.
  @protected
  Future<void> sendPacket(
    int lease,
    Uint8List packet,
    bool watch,
  ) => _channel.invokeMethod<void>('push', {
    'lease': lease,
    'bytes': packet,
    // Only a watched packet carries the field; the released call is unchanged.
    if (watch) 'watch': true,
    if (udpPathRule) 'path': true,
  });

  @override
  Future<void> cursor(int epoch, Uint8List record) =>
      _leased('cursor', {'epoch': epoch, 'bytes': record});

  @override
  Future<void> cursorView(CursorView view) =>
      _leased('cursorView', view.toJson());

  /// The pictures went straight to Windows since the last start.
  bool _directAsked = false;

  /// The start of an engine holds the thread that draws the window: Flutter has
  /// the newest picture in it before that. (The runner takes a fifth of a second
  /// at most for it, direct_picture.h.)
  Future<void> _directBack() async {
    _directAsked = false;
    final waited = Stopwatch()..start();
    try {
      while (await _channel.invokeMethod<Object?>('directBack') == false &&
          waited.elapsedMilliseconds < 400) {
        await Future<void>.delayed(const Duration(milliseconds: 4));
      }
    } catch (_) {
      // (The start says what is wrong.)
    }
  }

  @override
  Future<bool> direct(
    int texture,
    DirectPlace place,
    DirectGripImage? grip,
  ) async {
    _directAsked = true;
    return await _channel.invokeMethod<bool>('direct', {
        'lease': _lease,
        'texture': texture,
        'left': place.left,
        'top': place.top,
        'width': place.width,
        'height': place.height,
        ..._handle(grip),
      }) ??
      false;
  }

  @override
  Future<void> directGrip(DirectGripImage? grip) =>
      _channel.invokeMethod<void>('directHandle', {
        'lease': _lease,
        ..._handle(grip),
      });

  @override
  Future<void> directLeave() =>
      _channel.invokeMethod<void>('directLeave', {'lease': _lease});

  static Map<String, Object> _handle(DirectGripImage? grip) => grip == null
      ? const {}
      : {
          'handle': grip.rgba,
          'handleWidth': grip.width,
          'handleHeight': grip.height,
          'handleLeft': grip.left,
          'handleTop': grip.top,
        };

  Future<void> _leased(String method, Map<String, Object> arguments) async {
    final lease = _lease, generation = _generation;
    if (lease == 0 || _activeLease != lease) {
      throw PlatformException(code: 'session_replaced');
    }
    await _channel.invokeMethod<void>(method, {'lease': lease, ...arguments});
    if (_activeLease != lease || generation != _generation) {
      throw PlatformException(code: 'session_replaced');
    }
  }

  @override
  Future<Map<String, dynamic>> stats() async {
    final generation = _generation, lease = _lease;
    if (lease == 0 || _activeLease != lease) {
      throw PlatformException(code: 'session_replaced');
    }
    final result = await _channel.invokeMapMethod<String, dynamic>('stats', {
      'lease': lease,
    });
    if (_activeLease != lease || generation != _generation) {
      throw PlatformException(code: 'session_replaced');
    }
    return Map<String, dynamic>.from(result!);
  }

  @override
  Future<bool> capture(bool enabled) => _capture(enabled);

  @override
  Future<bool> captureAgain() => _capture(true, again: true);

  @override
  Future<void> captureUsed() async {
    final lease = _lease;
    if (lease == 0 || _activeLease != lease) return;
    try {
      await _channel.invokeMethod<bool>('capture', {
        'lease': lease,
        'enabled': true,
        'used': true,
      });
    } on PlatformException {
      // The capture is over, and what it kept for Windows with it.
    }
  }

  Future<bool> _capture(bool enabled, {bool again = false}) async {
    if (_lease == 0 || _activeLease != _lease) return false;
    final generation = _generation, lease = _lease;
    try {
      final accepted = await _channel.invokeMethod<bool>('capture', {
        'lease': lease,
        'enabled': enabled,
        if (enabled && textInputAllowed) 'textInput': true,
        if (again) 'again': true,
      });
      return _activeLease == lease &&
          generation == _generation &&
          accepted == true;
    } on PlatformException catch (error) {
      if (_activeLease != lease ||
          generation != _generation ||
          error.code == 'session_replaced') {
        return false;
      }
      rethrow;
    }
  }

  @override
  Future<void> clearThumbnail() async {
    // Android's separately owned native bridge has no matching contract yet.
    if (defaultTargetPlatform != TargetPlatform.windows) return;
    final lease = _lease, generation = _generation;
    if (lease == 0 || _activeLease != lease) return;
    await _revokeThumbnailLease(lease);
    if (_activeLease != lease || generation != _generation) {
      throw PlatformException(code: 'session_replaced');
    }
  }

  Future<void> _revokeThumbnailLease(int lease) async {
    final elapsed = Stopwatch()..start();
    const budget = Duration(seconds: 2);
    Duration remaining() {
      final value = budget - elapsed.elapsed;
      if (value <= Duration.zero) {
        throw PlatformException(code: 'thumbnail_privacy_unknown');
      }
      return value;
    }

    try {
      final generation = await _channel
          .invokeMethod<int>('thumbnailPrivacy', {'lease': lease})
          .timeout(remaining());
      if (generation == 0) return; // This exact native owner has no target.
      if (generation == null || generation < 0) {
        throw PlatformException(code: 'thumbnail_privacy_unknown');
      }
      while (true) {
        final durable = await _channel
            .invokeMethod<bool>('thumbnailPrivacyStatus', {
              'lease': lease,
              'generation': generation,
            })
            .timeout(remaining());
        if (durable == true) return;
        final wait = remaining();
        await Future<void>.delayed(
          wait < const Duration(milliseconds: 20)
              ? wait
              : const Duration(milliseconds: 20),
        );
      }
    } on TimeoutException {
      throw PlatformException(code: 'thumbnail_privacy_unknown');
    } on MissingPluginException {
      throw PlatformException(code: 'thumbnail_privacy_unknown');
    } catch (_) {
      throw PlatformException(code: 'thumbnail_privacy_unknown');
    }
  }

  @override
  Future<void> stop() async {
    // A late close of the old dialog must not stop a newly opened desktop.
    if (_lease == 0 || _activeLease != _lease) return;
    final lease = _lease;
    _generation++;
    _activeLease = 0;
    _lease = 0;
    _soundLease = 0;
    await _channel.invokeMethod<void>('stop', {'lease': lease});
  }

  /// The picture ends and the sound goes on (KeptSoundMedia): the lease stays
  /// until the next start, which names it, or [stop].
  @protected
  Future<void> endPicture() async {
    if (_lease == 0 || _activeLease != _lease) return;
    final lease = _soundLease = _lease;
    await _channel.invokeMethod<void>('stop', {
      'lease': lease,
      'keepSound': true,
    });
  }

  @override
  Stream<Map<String, dynamic>> get input => _inputEvents
      .where(
        (event) =>
            _lease > 0 && _activeLease == _lease && event['lease'] == _lease,
      )
      .map((event) => Map<String, dynamic>.from(event)..remove('lease'));
}

typedef SessionDialer = Future<WebSocket> Function(Uri, String);

/// session-resume-v1: dials the session URL again with its resume token.
typedef SessionResumeDialer = Future<WebSocket> Function(
  Uri url,
  String token,
  String resumeToken,
);
typedef ClipboardSessionFactory = ClipboardSession Function(
  BrokerConnection,
  String,
);

class _ViewportChange {
  _ViewportChange(this.requestId, this.width, this.height, this.deadlineUs);
  final String requestId;
  final int width, height;
  final done = Completer<bool>();
  int deadlineUs;
  int? epoch;
  String? resizeId;
  bool decoderStarted = false;
  DecoderLimits? decoderLimits;

  /// The previous picture kept on screen during this change (HeldPictureMedia).
  int? heldTexture;

  // viewportResult stage timing (session clock, microseconds) and the Host's
  // stages from the new size's stream.info.
  int beganUs = 0, dispatchedUs = 0;
  int? ackUs, infoUs, decoderUs, frameUs;
  Map<String, int> hostStages = const {};
  Map<String, int> stageValues() {
    int ms(int from, int to) => ((to - from) / 1000).round().clamp(0, 600000);
    return {
      'probeMs': ms(beganUs, dispatchedUs),
      if (ackUs case final ack?) 'ackMs': ms(dispatchedUs, ack),
      if (infoUs case final info?) 'infoMs': ms(dispatchedUs, info),
      if ((infoUs, decoderUs) case (final info?, final decoder?))
        'decoderMs': ms(info, decoder),
      if ((decoderUs, frameUs) case (final decoder?, final frame?))
        'frameMs': ms(decoder, frame),
      if (frameUs case final frame?) 'elapsedMs': ms(dispatchedUs, frame),
      ...hostStages,
    };
  }
}

// channel-resume-v1: this client dials its side channels again after a resume
// (a released broker ignores the header; channel_redial.dart).
// notice-v1 (notices.dart): this socket also hears the broker's `notices`.
// Headers, so a released broker ignores them.
const _dialHeaders = {
  channelResumeHeader: channelResumeProtocol,
  'x-totb-live': noticeLiveFeature,
};
Future<WebSocket> _dial(Uri uri, String token) =>
    connectRelaySocket(uri, token, headers: _dialHeaders);
Future<WebSocket> _dialResume(
  Uri uri,
  String token,
  String resumeToken,
  Duration? answerWithin,
  void Function(ConnectRaceResult result) onConnected,
) => connectRelaySocket(
  uri,
  token,
  headers: {..._dialHeaders, sessionResumeHeader: resumeToken},
  onConnected: onConnected,
  answerWithin: answerWithin,
);

/// The network alone ended it: no route, a socket that went, a TLS handshake
/// or an HTTP exchange that stopped half way (a proxy that reloads, a phone
/// between two networks). Over plain HTTP the probe before the dial says so
/// in its own words. A refused certificate is an answer, not a cut.
bool _cutByNetwork(Object failure) =>
    failure is SocketException ||
    failure is HttpException ||
    (failure is HandshakeException &&
        brokerHandshakeFailureCode(failure) == 'connection_reset') ||
    (failure is BrokerProbeException &&
        clipboardProbeNetworkCodes.contains(failure.code));

/// Creates the print-v1 session of a connection the broker granted it
/// ([BrokerConnection.printWebSocketUrl]); see print_session.dart.
/// [folderName]: null for the session's first channel, its own folder name for
/// one that replaces an ended channel (channel-resume-v1).
typedef PrintSessionFactory = PrintSession Function(
  BrokerConnection connection,
  String token,
  String? folderName,
);

/// Creates the drive-v1 session of a connection the broker granted it
/// ([BrokerConnection.driveWebSocketUrl]); see drive_session.dart.
typedef DriveSessionFactory = DriveSession Function(
  BrokerConnection connection,
  String token,
);

/// Creates the usb-v1 session of a connection the broker granted it
/// ([BrokerConnection.usbWebSocketUrl]); see usb_redirection.dart.
typedef UsbSessionFactory = UsbSession Function(
  BrokerConnection connection,
  String token,
);

/// Builds the leg of a udp-media-v1 grant (tests); null: the native leg.
typedef UdpLegFactory = UdpLeg Function();

class RemoteSession extends ChangeNotifier {
  /// A display change the relay refused before anything changed: the stream
  /// goes on at its current size.
  static String get keptSizeMessage => l10n.couldntChangeScreenSizeSo;

  /// notice-v1 (notices.dart): the broker said on this session's control
  /// socket that the account has notices to read. Contentless; the window's
  /// NoticeCenter reads them. Nothing else in the session depends on it.
  void Function()? onBrokerNotices;

  RemoteSession({
    required this.connection,
    required this._token,
    RemoteMedia? media,
    SessionDialer? dialer,
    SessionResumeDialer? resumeDialer,
    Stopwatch? clock,
    this.statsSink,
    this.stallSink,
    this.mediaQueueWait = const Duration(seconds: 3),
    this.printDialer,
    this.printFactory,
    this.clipboardFactory,
    this.driveFactory,
    this.usbFactory,
    this.udpLegFactory,
    this.capacity,
    bool? observe,
  }) : _media =
           media ??
           // The Windows runner composites lossless tiles (lossless_tiles.hpp).
           NativeRemoteMedia(
             audioEnabled: connection.options.audio,
             losslessTiles: true,
             hardwareDecode:
                 connection.hardwareDecode ?? DecodeSettings.useHardware,
             textInputAllowed:
                 connection.textInput && connection.trackPlan == null,
           ),
       _dialer = dialer ?? _dial,
       _resumeDialer = resumeDialer,
       _clock = clock ?? (Stopwatch()..start()),
       _observabilityEnabled = observe ?? StreamObservability.enabled;
  final BrokerConnection connection;
  final StreamAdmissionQuery? capacity;
  late DecoderLimits? _activeDecoderLimits = connection.streamSize;
  bool _capacityPending = false;
  Future<DecoderLimits> _probeCapacity(
    List<StreamSourceSize> sources,
    int fps,
  ) async =>
      (await (capacity != null
              ? capacity!(sources, fps)
              : nativeStreamAdmission(
                  sources,
                  fps,
                  hardware: _media is NativeRemoteMedia
                      ? (_media).hardwareDecode
                      : null,
                )))
          .limits;

  /// decoder-prestart-v1: the next stream info's decoder(s) start now. A
  /// failure only leaves the decoder start where it was.
  void _prepareDecoder(int width, int height, int fps, int outputs) {
    if (_media case final DecoderPrestartMedia media) {
      unawaited(
        media
            .prepareDecoder(width, height, fps, outputs)
            .catchError((Object _) {}),
      );
    }
  }

  /// A media engine's start, with a limit. Something that held the app's thread
  /// for longer than the limit leaves both the limit and the engine's answer
  /// waiting, and the limit is read first: the answer gets its turn before the
  /// start counts as failed.
  static Future<T> _startedMedia<T>(Future<T> start) => start.timeout(
    const Duration(seconds: 5),
    onTimeout: () => start.timeout(const Duration(seconds: 1)),
  );

  void _videoConfiguration(int sw, int sh, int fps) {
    if (_media is NativeRemoteMedia) {
      (_media).videoConfiguration(sw, sh, fps, connection.streamSizeV2);
    }
  }

  final String _token;

  /// connect-timing-v1: this connection's stages, added to its first
  /// streamReady record (the window and the view fill [ConnectTiming.before]).
  final connectTiming = ConnectTiming();

  /// Periodic statistics summary for automatic diagnostics (optional).
  final StreamStatsSink? statsSink;

  /// stream-stall-v1 events (stream_stall.dart), optional like [statsSink].
  final StreamStatsSink? stallSink;
  final _stallWatch = StallWatch();

  /// Host capture loop readings since the last statistics sample (host_loop_stats.dart).
  final _hostLoop = HostLoopTally();

  /// The relay's measurement of the Host leg of the ping (relay -> Host ->
  /// relay, HostStreamTelemetry.relayHostRttMaxMs): the largest since the
  /// last statistics sample, so no stream.stats between two samples is lost.
  int? _hostRttMaxMs;
  int? hostFpsTarget;
  bool _observabilityEnabled;
  bool get observabilityEnabled => _observabilityEnabled;
  final observationReport = StreamObservationReport();
  RelayInboxProbe? _inboxProbe;
  Map<String, int> _hostObservation = const {};
  int? _hostObservationAtUs;
  int? _hostObservationEpoch;
  final _nativeObservation = <String, Object?>{};
  final _lastEncoderFacts = <String, Object?>{};
  bool? _observedHardwareDecoder;
  final _trackHostObservation = <String, Map<String, Object>>{};
  final _trackDecoderObservation = <String, Map<String, Object>>{};
  int _gateWaitCount = 0, _gateWaitMaxUs = 0;

  /// Collection changes locally now; Host negotiation changes next connection.
  void setObservabilityEnabled(bool enabled) {
    unawaited(StreamObservability.choose(enabled));
    _observabilityEnabled = enabled;
    if (!enabled) _inboxProbe?.disable();
    if (!_closed) notifyListeners();
  }

  Map<String, Object?> _observationValues(int nowUs) {
    int? us(double? value) => value != null && value.isFinite && value >= 0
        ? (value * 1000).round()
        : null;
    int? rate(double? value) => value != null && value.isFinite && value >= 0
        ? (value * 10).round()
        : null;
    final probe = _inboxProbe;
    final stable =
        frameReady &&
        !resizing &&
        nowUs >= _lastStatsUs &&
        nowUs - _lastStatsUs <= 3000000;
    final pipeline = stable && hostTelemetryFresh
        ? hostTelemetry?.pipeline
        : null;
    return {
      if (_hostObservationAtUs != null &&
          nowUs >= _hostObservationAtUs! &&
          nowUs - _hostObservationAtUs! <= 3000000 &&
          !resizing &&
          _hostObservationEpoch == (_tracks?.topology ?? _epoch))
        ..._hostObservation,
      if (probe != null && probe.enabled) ...{
        'clientInboxPackets': probe.packets,
        'clientInboxBytes': probe.bytes,
        'clientInboxOldestUs': probe.oldestUs,
      },
      'inputGateQueuePackets': _inputGate.queuedPackets,
      'inputGateWaitUs': _inputGate.preparingPaste
          ? _inputGate.observedWaitUs
          : 0,
      'inputGateWaitMaxUs': _gateWaitMaxUs,
      'inputGateWaitCount': _gateWaitCount,
      if (stable) ..._nativeObservation,
      if (stable) ...{
        'decodeUs': us(clientDecodeMs),
        'gpuConvertUs': us(gpuConvertMs),
        'gpuWaitUs': us(gpuWaitMs),
        'publishDelayUs': us(publishDelayMs),
        'textureWaitUs': us(textureWaitMs),
        'textureUploadUs': us(textureUploadMs),
        'captureFps10': rate(capturedFps),
        'encodeFps10': rate(encodedFps),
        'decodeFps10': rate(decodedFps),
        'textureFps10': rate(textureFps),
        'bitrateKbps': appliedBitrate == null ? null : appliedBitrate! ~/ 1000,
        'appRttUs': us(rttMs),
      },
      'hostCaptureUs': us(pipeline?.captureMs),
      'hostConvertUs': us(pipeline?.convertMs),
      'hostEncodeUs': us(pipeline?.encodeMs),
      'hostWorkUs': us(pipeline?.workMs),
    };
  }

  void _observeSnapshot(
    int nowUs, {
    Map<String, dynamic>? native,
    bool ended = false,
  }) {
    if (!_observabilityEnabled) return;
    if (native != null) {
      final hardware = native['hardwareDecoder'] ?? native['hardwareDecode'];
      _observedHardwareDecoder = hardware is bool ? hardware : null;
      final age = metricNumber(native['queueOldestMs'], 60000);
      final presentAge = metricNumber(native['presentQueueOldestMs'], 60000);
      _nativeObservation
        ..clear()
        ..addAll({
          'decodeQueuePackets': native['queuedPackets'],
          'decodeQueueBytes': native['queuedBytes'],
          'decodeQueueOldestUs': age == null ? null : (age * 1000).round(),
          'presentQueuePackets': native['presentQueuePackets'],
          'presentQueueOldestUs': presentAge == null
              ? null
              : (presentAge * 1000).round(),
        });
      _trackDecoderObservation.clear();
      if (_tracks != null && native['tracks'] is List) {
        for (final raw in native['tracks'] as List) {
          final value = parseOutputObservation(raw);
          if (_tracks.tracks.any(
            (t) => t.id == value['id'] && t.epoch == value['epoch'],
          )) {
            _trackDecoderObservation[value['id'] as String] = value;
          }
        }
      }
    }
    final freshHost =
        _hostObservationAtUs != null &&
        nowUs >= _hostObservationAtUs! &&
        nowUs - _hostObservationAtUs! <= 3000000 &&
        _hostObservationEpoch == (_tracks?.topology ?? _epoch);
    observationReport.add(
      nowUs,
      ended
          ? 'closed'
          : resizing
          ? 'resizing'
          : frameReady
          ? 'streaming'
          : 'connecting',
      _observationValues(nowUs),
      epoch: _tracks?.topology ?? _epoch,
      outputs: !resizing && _tracks != null
          ? {
              for (final t in _tracks.tracks)
                t.id: {
                  if (freshHost &&
                      _trackHostObservation[t.id]?['epoch'] == t.epoch)
                    'host': _trackHostObservation[t.id],
                  if (_trackDecoderObservation[t.id]?['epoch'] == t.epoch)
                    'decoder': _trackDecoderObservation[t.id],
                },
            }
          : const {},
    );
  }

  String observabilityJson() => observationReport.toJson(
    sessionId: connection.sessionId,
    enabled: _observabilityEnabled,
    negotiated: connection.observability,
    inboxObserved: _inboxProbe?.enabled == true,
    outputs: _tracks?.tracks.length ?? 1,
    path: connection.observabilityPath,
    facts: {
      'captureBackend': captureBackend,
      'targetFps': connection.options.fps,
      'sourceWidth': sourceWidth,
      'sourceHeight': sourceHeight,
      'encodedWidth': width,
      'encodedHeight': height,
      ..._lastEncoderFacts,
      'decoderMode': decodeTier == null
          ? _observedHardwareDecoder == null
                ? 'unknown'
                : _observedHardwareDecoder!
                ? 'hardware'
                : 'software'
          : decodeTier == 0
          ? 'software'
          : 'hardware',
      'cursorNegotiatedMode': cursorSeparated ? 'separate' : 'composed',
    },
    distributions: {
      for (final entry in <String, LatencyPercentiles?>{
        'hostApply': inputLatency.hostApply,
        'roundTrip': inputLatency.roundTrip,
        'toHostEstimate': inputLatency.toHost,
        'inputToTextureProxy': inputLatency.toFrame,
        'framePush': inputLatency.framePush,
        'frameDecode': inputLatency.frameDecode,
        'transfer': inputLatency.transfer,
        'downlinkEstimate': inputLatency.downlink,
      }.entries)
        if (entry.value != null)
          entry.key: {
            'samples': entry.value!.samples,
            'p50Ms': entry.value!.p50Ms,
            'p95Ms': entry.value!.p95Ms,
          },
    },
    versions: {
      'client': clientProductVersion,
      ...connection.observabilityVersions,
    },
  );

  /// How long one packet may wait for room in the native decode queue before
  /// the stream ends as `media_backpressure` (see [_pushMedia]).
  final Duration mediaQueueWait;

  /// Dials the print socket (tests); null: the relay socket.
  final PrintDialer? printDialer;

  /// Builds the print-v1 session (tests; null: the real one over [printDialer]).
  final PrintSessionFactory? printFactory;
  PrintSession _printSession(Uri url, String? folderName) =>
      printFactory?.call(connection, _token, folderName) ??
      PrintSession(
        url: url,
        token: _token,
        sessionId: connection.sessionId,
        dialer: printDialer,
        folderName: folderName,
      );

  /// A new clipboard owner for an independently authorized pair handshake.
  final ClipboardSessionFactory? clipboardFactory;

  /// Builds the drive-v1 session when the broker granted it (optional).
  final DriveSessionFactory? driveFactory;

  /// Builds the usb-v1 session when the broker granted it (optional).
  final UsbSessionFactory? usbFactory;

  /// Builds the udp-media-v1 leg of a grant (tests only).
  final UdpLegFactory? udpLegFactory;
  UdpMedia? _udp;

  /// The broker gives a leg its grant again after a resume (udp-rebind-v1).
  bool _udpRebinds = false;
  final _directInputSequence = DirectInputSequence();
  final _udpTracks = <String, UdpMedia>{};
  final _udpScopes = <String, UdpTrackScope>{};
  int _udpTrackGeneration = 0;

  /// Video reaches this session over UDP, as the leg last reported.
  bool get onUdp => _tracks == null
      ? _udp?.report['udpActivePath'] == 1
      : _udpTracks.length == _tracks.tracks.length &&
            _udpTracks.isNotEmpty &&
            _udpTracks.values.every((leg) => leg.report['udpActivePath'] == 1);
  bool get onDirect =>
      onUdp &&
      (_tracks == null
          ? _udp?.report['udpDirectPath'] == 2
          : _udpTracks.values.every((leg) => leg.report['udpDirectPath'] == 2));

  /// The numbers of the UDP path for the statistics: the one leg's, or those of every output's leg as one.
  Map<String, int>? get udpReport => _tracks == null
      ? _udp?.report
      : udpTracksReport([
          for (final leg in _udpTracks.values) leg.report,
        ], _tracks.tracks.length);

  String outputPathLabel(String track) {
    final report = _udpTracks[track]?.report;
    return report?['udpActivePath'] == 1
        ? (report?['udpDirectPath'] == 2 ? 'P2P' : 'UDP')
        : 'TCP';
  }

  String get videoPathLabel => _closed
      ? l10n.disconnected
      : (_resumingTransport || _hostResuming)
      ? l10n.reconnecting2
      : _tracks != null && _udpTracks.isNotEmpty
      ? _tracks.tracks
            .map((t) => '${int.parse(t.id) + 1}:${outputPathLabel(t.id)}')
            .join(' / ')
      : onDirect
      ? l10n.p2pDirect
      : onUdp
      ? l10n.udpViaServer
      : l10n.tcpViaServer;
  final _statsWindow = StreamStatsWindow();
  final RemoteMedia _media;
  final SessionDialer _dialer;
  final SessionResumeDialer? _resumeDialer;
  final Stopwatch _clock;

  // session-resume-v1 (session_resume.dart). The token is the broker's
  // single-use one for the next resume; never logged or stored.
  String? _resumeToken;

  /// resume-retry-v1: this broker takes the same token again until it has
  /// heard from this client.
  bool _resumeRetry = false;

  /// The end of the window the resumes share until a socket brings something.
  int? _resumeDeadlineUs;
  Completer<void>? _abandonSocket;
  bool _resumingTransport = false,
      _hostResuming = false,
      _silenceResumed = false;
  int _lastArrivalUs = 0, _resumeBackstopUs = 0;

  /// No message for this long while pictures stream: the socket is replaced.
  /// The Host's statistics and the ping answers arrive about every second.
  static const resumeSilenceUs = 5000000;

  /// The socket or the Host is coming back; the last picture stays.
  bool get resuming => _resumingTransport || _hostResuming;

  /// session-resume-v1 sockets that replaced a lost one (the Android app
  /// marks the network a resumed socket runs on).
  int get transportResumes => _transportResumes;
  int _transportResumes = 0;
  final _resumeTally = ResumeTally();
  // Independent outputs (tracks-resume-v1): once every output was shown and
  // while none is changing.
  bool get _resumeEligible =>
      connection.sessionResume &&
      _resumeToken != null &&
      !_closed &&
      textureId != null &&
      (_tracks == null
          ? !_initialFramePending
          : _tracks.ready && !_tracks.preparing) &&
      _resize == null &&
      _outputChange == null;
  final _androidObservation = AndroidWatchdogObservation();

  bool _streamAudioOpus = false;

  /// The stream's audio format as its stream info stated it: 1 PCM, 2 Opus
  /// (audio-opus-v1); null with sound off. Diagnostics only.
  int? get audioFormat => !connection.options.audio
      ? null
      : (_tracks?.opusAudio ?? _streamAudioOpus)
      ? 2
      : 1;

  /// The native player's last audio error as an unsigned 32-bit status (0
  /// none); null with sound off. Diagnostics only.
  int? audioErrorCode;

  /// Android-only opt-in. Call at attachment and each foreground transition.
  /// This does not manufacture media progress or change transport ownership.
  void setAndroidForeground(bool foreground) =>
      _androidObservation.setForeground(foreground, _clock.elapsedMicroseconds);

  bool get _androidObservationEligible =>
      _tracks == null && frameReady && !resizing;
  late final TrackStream? _tracks = connection.trackPlan == null
      ? null
      : TrackStream(
          connection.sessionId,
          connection.trackPlan!,
          connection.options,
          profile: connection.profileTracks,
          streamSizeV2: connection.streamSizeV2,
          decoderLimits: connection.streamSize,
          audioOpus: connection.audioOpus,
        );
  List<StreamTrack> get tracks => _tracks?.tracks ?? const [];
  Map<String, int> get trackTextures => _tracks?.textures ?? const {};
  bool get independentOutputs => _tracks != null;

  /// lock-stream-v1: a lock ends this stream, and the next one shows the lock
  /// screen. Only one of two monitors does. One of one monitor goes on over a
  /// lock, so its end is a Windows that is signed out, or whose lock screen
  /// asks for Ctrl+Alt+Del: connecting again does not help there.
  bool get nextUnlocks => connection.lockStream && independentOutputs;

  /// direct-present-v1: the one picture that is shown now and could go straight
  /// to Windows; null while none is, while another size is on its way or the
  /// connection comes back, and with every monitor in the window.
  ({DirectPictureMedia media, int texture, int width, int height})?
  get directPicture {
    final media = _media, texture = textureId;
    return media is DirectPictureMedia &&
            texture != null &&
            frameReady &&
            !_pictureChanging &&
            !independentOutputs &&
            !closed &&
            !resuming &&
            !resizing &&
            heldTextureId == null
        ? (
            media: media as DirectPictureMedia,
            texture: texture,
            width: width,
            height: height,
          )
        : null;
  }
  bool _initialFramePending = true;
  bool _hasStreamed = false;

  /// Historical first decoded readiness, retained after close or decoder swaps.
  /// Metadata, a relay reservation and a Host status snapshot are not readiness.
  bool get hasStreamed => _hasStreamed;

  /// Only initial, explicit Host preparation may use the view's bounded wait.
  /// This is deliberately separate from transport recovery after streaming.
  bool get awaitingInitialHostPreparation =>
      _closed &&
      !_hasStreamed &&
      canRetry &&
      !_transportRetryBlocked &&
      diagnosticCode == 'host_maintenance';
  int? _initialFrameDeadlineUs;
  int? _initialPreparationDeadlineUs;
  bool get frameReady =>
      !_closed && (_tracks == null ? !_initialFramePending : _tracks.ready);
  final _inputObservation = SessionInputObservation();

  /// A tip must not interrupt a remotely held key or mouse button.
  bool get remoteInputHeld => _inputObservation.held;
  bool get _inputReady => frameReady;
  WebSocket? _socket;
  StreamSubscription<Map<String, dynamic>>? _input;
  Object? _pointerOrderingOwner;
  VoidCallback? _beforeKeyInput, _discardPointerInput;
  Timer? _timer;
  Timer? _viewportFrameTimer;
  bool _closed = false, _polling = false;
  bool _endRecorded = false;
  Timer? _clipboardReconnectTimer;
  int _clipboardReconnectAttempts = 0;
  bool _clipboardReplacing = false;
  bool get clipboardRecovering =>
      _clipboardReconnectTimer != null || _clipboardReplacing;

  /// clipboard-redial-v1: the delay before the next fresh pair after
  /// [attempts] that did not last: 1, 2 and 4 seconds, then
  /// [clipboardSteadyRedial] for as long as the connection lives. A pair that
  /// stayed ready for [clipboardSettled] starts the count again; one that got
  /// ready and fell at once does not, so a channel that keeps falling is
  /// dialled four times a minute and not every second.
  static const clipboardQuickRedials = 3;
  static const clipboardSteadyRedial = Duration(seconds: 15);
  static const clipboardSettled = Duration(seconds: 10);
  Timer? _clipboardSettleTimer;
  static Duration clipboardRedialDelay(int attempts) =>
      attempts < clipboardQuickRedials
      ? Duration(seconds: 1 << attempts)
      : clipboardSteadyRedial;

  /// The quick attempts are over and the clipboard is still down in a live
  /// connection: it is dialled every [clipboardSteadyRedial] and comes back
  /// by itself. The views say so once, and once more when it is back.
  bool get clipboardLost => _clipboardLost;
  bool _clipboardLost = false;
  Future<void>? _closing;
  Future<void>? _starting;
  int _captureRevision = 0;
  int _mediaRevision = 0;
  int? textureId;
  int width = 0, height = 0;
  int? sourceWidth, sourceHeight, appliedFps, appliedBitrate;
  int receivedBytes = 0;
  bool captured = false;

  /// come-back-keys-v1: the keyboard was here as the window left the front.
  /// False once the user gave it back, and once it was asked for or released.
  bool leftCaptured = false;
  String status = l10n.connectingServer;
  String? error;
  String? diagnosticCode;
  int? _failureError;
  bool canRetry = true;
  double? decodedFps, rttMs, capturedFps, encodedFps, receivedMbps;

  /// tracks-v1: the slowest output's decoded rate in the last reading.
  double? decodedFpsLowest;
  final _lastOutputFrames = <String, int>{};
  double? textureFps, clientDecodeMs, clientDecodeMaxMs, clientQueueMs;
  // Of clientDecodeMs on the GPU path: converting a picture to a texture, and
  // of that, waiting for the GPU to finish it (per decode call).
  double? gpuConvertMs, gpuWaitMs;

  /// decode-path-v1: the mean time from a video packet entering the engine to
  /// its picture being ready for Flutter, over the pictures of the last
  /// reading; null from an engine that does not report it.
  double? publishDelayMs;

  /// Why this session decodes the way it does (DecodePathReason.code), where
  /// this PC's records decided it.
  int? get decodeChoice {
    final media = _media;
    if (media is! NativeRemoteMedia) return null;
    final reason = DecodeSettings.reason;
    return reason.hardware == media.hardwareDecode ? reason.code : null;
  }

  /// show-rate-v1: the rate this PC's measured drawing held this connection
  /// to (it asked the desktop for fewer pictures than the monitor shows);
  /// null when it did not.
  int? get heldRate => heldShowRate(connection.rateFacts);

  int? clientQueuePackets, skippedDecodedFrames;

  /// texture-pacing-v1 (per statistics tick): mean decoded -> taken by
  /// Flutter wait, Flutter's mean texture upload, frames queued behind a
  /// waiting one and frames skipped in the tick. Null from older engines.
  double? textureWaitMs, textureUploadMs;
  int? textureQueuedFrames, skippedFramesTick;

  /// show-rate-v1 (per statistics tick): what the presenter did with the
  /// pictures (null from an engine that does not count it), how the rule
  /// judged the reading (null when it says nothing about this PC), the
  /// present queue's depth, and Flutter's own frame costs as reported since
  /// the last reading.
  ShowTick? showTick;
  ShowReading? showReading;
  int? presentDepth;
  FrameTally? frameTick;
  final _showCounters = ShowCounters();
  FrameTally? _frameTally;

  /// When this session last sent input (the stream's clock, microseconds),
  /// and the presenter's pace of the reading before.
  int? _lastInputUs;
  int? _showHz;

  /// How this client renders the picture: a hardware GPU (false: WARP /
  /// basic render driver), the texture path (0 = CPU pixel buffer), the
  /// composition rate Flutter paces frames at and whether the client runs
  /// inside a Remote Desktop session. Null when the engine did not report it.
  bool? gpuHardware, clientRemoteSession;
  int? texturePath, displayHz;

  /// This PC's Wi-Fi while the stream runs (the runner's wlan_streaming.h):
  /// what the adapter took (0 no connected Wi-Fi adapter, 1 streaming mode on
  /// and background scans off, 2 one of the two, 3 neither), the Win32 code of
  /// a refusal, and the scans that completed in the tick. Null from an engine
  /// without it.
  int? wlanMode, wlanError, wlanScansTick;

  /// wlan-watch-v1, while a Wi-Fi adapter of this PC is connected: its channel,
  /// its signal as dBm below zero (58: -58 dBm) and its receive link speed as
  /// last sampled; in the tick, the times it connected anew and the times its
  /// channel changed (another access point or band); and for the newest scan
  /// whether the two settings were still in force (0 both, 1 streaming mode
  /// not on, 2 background scans on, 3 both lost) and what Windows' location
  /// service was doing (0 nothing near, 1 a use began within the minute before,
  /// with the ms, 2 one that began earlier was going on). Null: not told.
  int? wlanChannel, wlanNegDbm, wlanLinkMbps, wlanLinksTick, wlanHopsTick;

  /// The times, in the tick, the two settings were found no longer in force
  /// on a connection that had not changed (they are set again at once).
  int? wlanRearmsTick;

  /// direct-present-v1: what went straight to Windows in the last second.
  DirectPictureTick? directTick;
  final _directTally = DirectPictureTally.window;
  int? wlanScanSetTick, wlanScanLocationTick, wlanScanLocationMsTick;

  /// Told once, in the tick it became known: how long the WLAN service took to
  /// answer this stream, how long the graphics card took to be made ready, and
  /// the longest anything held the app's window thread (250 ms or more) with
  /// what it was: a channel's call, or a window message and its number
  /// (windows/runner/held_calls.h). Null: nothing new.
  int? wlanAnswerMsTick, gpuPrepareMsTick, keyWaitMsTick;
  int? heldCallMsTick, heldCallTick, heldMessageTick;

  /// This client's own cost in tenths of a percent (0..1000), read from the
  /// native/Android sampler: this process's CPU, the whole PC's CPU (null on
  /// Android, which hides it), and this process's GPU video-decode / 3D engine.
  /// Null = not measured; never a guessed zero.
  int? appCpuPct10, systemCpuPct10, gpuDecodePct10, gpu3dPct10;

  /// Which adapter decodes (native \decodeTier\: 0 CPU, 1 the adapter Flutter
  /// renders on, 2 another one) and its PCI vendor ID (\decodeVendor\). Fixed
  /// numbers only, never an adapter name.
  int? decodeTier, decodeVendor;

  /// Android: the low-latency configuration its H.264 decoder accepted
  /// (native `decoderLowLatency` bits: 1 KEY_LOW_LATENCY, 2 real-time
  /// priority, 4 operating rate, 8 vendor keys, 16 FEATURE_LowLatency
  /// declared) and the vendor key set its name matched (`decoderVendorKeys`:
  /// 0 none, 1 Qualcomm, 2 Exynos, 3 Kirin, 4 Amlogic, 5 MediaTek).
  int? decoderLowLatency, decoderVendorKeys;
  String? captureBackend;
  HostStreamTelemetry? hostTelemetry;
  int? _hostTelemetryUs;
  bool get hostTelemetryFresh =>
      !_closed &&
      !resizing &&
      _hostTelemetryUs != null &&
      _clock.elapsedMicroseconds - _hostTelemetryUs! <= 5000000;
  String audioStatus = l10n.waiting2;

  /// Lossless tiles currently shown and their recent rate, when the host
  /// sends them (null when the host does not use lossless tiles).
  int? losslessTiles;
  double? losslessKbps;

  /// tiles-v2: scrolls the Host sent as a move since the stream began (null
  /// from a Host without moves).
  int? losslessMoves;

  /// The desktop has had no sound device for a while (SoundDeviceWatch): its
  /// Host brought no speaker either. A device that comes after all, or sound
  /// that plays, takes this back.
  bool get remoteAudioMissing => _soundDevice.missing;
  @visibleForTesting
  set remoteAudioMissing(bool value) => _soundDevice.missing = value;
  final _soundDevice = SoundDeviceWatch();
  num _lastAudioPlayed = 0;
  static String get remoteAudioMissingStatus => l10n.desktopHasNoSoundDevice;
  int _lastFrames = 0, _lastStatsUs = 0, _lastMediaUs = 0;
  int _lastVideoUs = 0, _lastDecodedUs = 0;
  int _lastStatsBytes = 0;
  int _lastTextures = 0, _lastDecodeCalls = 0;
  double _lastDecodeTotalMs = 0, _lastDecodeBusyMs = 0;
  double _lastGpuConvertMs = 0, _lastGpuWaitMs = 0;
  double _lastPublishDelayMs = 0;
  int _lastPublishDelayFrames = 0;
  int _lastUploads = 0, _lastQueued = 0, _lastSkipped = 0;
  double _lastWaitTotalMs = 0, _lastUploadTotalMs = 0;

  /// Backpressure that no longer ends the stream, per statistics tick:
  /// packets that waited for a full native decode queue, and audio frames
  /// the native playback queue dropped (lifetime totals kept for deltas).
  int? mediaWaitsTick, audioDroppedTick;
  int _mediaWaits = 0, _lastMediaWaits = 0, _lastAudioDropped = 0;

  /// audio-stats-v1: this tick's jitter buffer changes and the Host's audio
  /// members received since the previous tick.
  late final _audioStats = AudioStatsTracker(
    baselines: switch (_media) {
      final SharedAudioCounterMedia media => media.audioCounterBaselines,
      _ => null,
    },
  );
  AudioStatsReading? audioTick;

  /// Audio packets per second the Host reported sending lately (the 연결 통계
  /// dialog); null before its stream.stats said anything.
  double? get hostAudioPerSecond =>
      _audioStats.hostAudioPerSecond(_clock.elapsedMicroseconds);

  /// audio-path-v1 of the latest native reading (audioPathValues); null with
  /// sound off, empty for an engine that does not report it (Windows).
  Map<String, Object>? audioPathTick;

  /// Longest wait between two video packets in the last 1 s. A still screen
  /// sends nothing, so it means a stall only while the picture is moving.
  double? videoGapMaxMsTick;
  int _lastVideoArrivalUs = 0, _videoGapMaxUs = 0;
  int _nonce = 0;
  int _epoch = 0, _resizeNonce = 0;
  bool _awaitingKeyFrame = false;
  _ViewportChange? _resize;
  _OutputChange? _outputChange;
  bool _trackDecoderStarting = false;
  String? resizeError;

  /// While a viewport resize is pending, the previous picture stays on screen
  /// (scaled to the window) until the new size's first frame: its texture and
  /// pixel size. Null when nothing is held (HeldPictureMedia).
  int? heldTextureId;
  (int, int)? heldFrame;
  Timer? _heldRelease;
  int? _heldReleasing;

  void _holdPicture(_ViewportChange pending) {
    heldTextureId = pending.heldTexture = textureId;
    heldFrame = connection.initialViewport != null
        ? (sourceWidth ?? width, sourceHeight ?? height)
        : (width, height);
  }

  /// The new picture is up: the view switches to its texture on its next
  /// frame, and only after that does the held one go.
  void _releaseHeldPicture({bool now = false}) {
    final held = heldTextureId ?? _heldReleasing;
    heldTextureId = null;
    heldFrame = null;
    _heldRelease?.cancel();
    _heldRelease = null;
    _heldReleasing = null;
    final media = _media;
    if (held == null || media is! HeldPictureMedia) return;
    final holder = media as HeldPictureMedia;
    if (now) {
      unawaited(holder.releaseHeld(held));
      return;
    }
    _heldReleasing = held;
    _heldRelease = Timer(const Duration(milliseconds: 250), () {
      _heldRelease = null;
      _heldReleasing = null;
      unawaited(holder.releaseHeld(held));
    });
  }

  /// The stream ended because a remote display change failed or timed out
  /// (the relay ends the session on any Host-side resize failure). The view
  /// reconnects once at the current window size instead of waiting for 재연결.
  bool endedByDisplayChange = false;

  /// The relay ended the stream because it lost the Host's connection
  /// (host_error, host_disconnected, host_timeout, ...). The Host service
  /// reconnects within seconds and restores its display first, so the view
  /// reconnects once and waits quietly for that instead of failing at once.
  bool endedByHostLoss = false;

  /// Another account took the desktop, or somebody unknown did (an older
  /// server does not say who).
  bool takenByOther = false;
  bool _hasPresentedFrame = false;
  bool get hasPresentedFrame => _hasPresentedFrame;
  bool get canRetryInitialPreparation =>
      _closed &&
      !_hasPresentedFrame &&
      canRetry &&
      !_transportRetryBlocked &&
      diagnosticCode == 'host_maintenance';

  /// A continuation only: callers must already be waiting on explicit Host
  /// maintenance. An isolated missing-display failure is not transient proof.
  bool get canRetryInitialDisplayPreparation =>
      _closed &&
      !_hasPresentedFrame &&
      connection.initialViewport != null &&
      canRetry &&
      !_transportRetryBlocked &&
      diagnosticCode == 'virtual_display_required';
  bool _transportRetryBlocked = false;
  bool get canAutomaticallyReconnect =>
      _closed &&
      canRetry &&
      !_transportRetryBlocked &&
      !SessionFailure.blocksAutomaticReconnect(diagnosticCode) &&
      (endedByHostLoss ||
          decoderLost ||
          desktopPictureLost ||
          SessionFailure.transientTransportEnd(diagnosticCode));

  /// This device's video decoder stopped after it had shown the stream: its
  /// service ended, Android gave it to another app, the graphics card was
  /// reset. A new connection starts a new one. Without a first picture the
  /// stream itself may be what the decoder cannot take: that stays an end.
  bool get decoderLost =>
      _closed && _hasPresentedFrame && diagnosticCode == 'decoder_failed';

  /// The same at the other end: the desktop's capture or encoder stopped after
  /// it had sent pictures (its graphics driver was reset or replaced). A new
  /// connection starts both anew. Without a first picture the desktop may not
  /// be able to show its screen at all: that stays an end.
  bool get desktopPictureLost =>
      _closed &&
      _hasPresentedFrame &&
      const {'capture_failed', 'encoder_failed'}.contains(diagnosticCode);
  bool get resizing =>
      _resize != null || _outputChange != null || _capacityPending;
  /// lock-stream-v1: what the Host said last of its Windows' lock. Null before
  /// its first word, and always where the broker passes none on.
  WindowsLock? get windowsLock => _windowsLock;
  WindowsLock? _windowsLock;

  /// The lock screen is in the picture, or the desktop's screens are still
  /// coming back after it ([WindowsLock.holds]): no size and no scale is asked
  /// for, and the mouse lock waits.
  bool get lockHolds => _windowsLock?.holds == true;

  void _lockSaid(WindowsLock lock) {
    if (lock == _windowsLock) return;
    final held = lockHolds;
    _windowsLock = lock;
    if (lockHolds) {
      // A size refused on the way into the lock did not fail: it is asked for
      // again after it.
      resizeError = null;
      // Where the desktop's caret was says nothing about the sign-in field.
      caretUpdates.value = null;
    } else if (held) {
      _afterLock();
    }
    notifyListeners();
  }

  /// What the Host could not take while Windows was locked. The view asks for
  /// its size.
  void _afterLock() {
    final scale = displayScaleWanted;
    if (displayScaleSupported &&
        scale != null &&
        displayScaleApplied?.scale != scale) {
      _send({'type': 'display.scale', 'scale': scale});
    }
    _cursorAfterResume();
  }

  bool get canResizeTracks => connection.profileTracks && _tracks != null;
  bool get canResizeViewport =>
      connection.epochMedia &&
      connection.viewportProvisioning &&
      (connection.initialViewport == null || frameReady) &&
      connection.options.monitor != 'all';
  String? _ping;
  int _pingUs = 0;
  // Adaptive bitrate (bitrate-adaptive-v1): video arrival times for the
  // host's controller, reported every 100 ms only in a session that negotiated
  // it (any other session would treat the report as invalid input).
  Timer? _feedbackTimer;
  final _arrivals = <List<int>>[];
  int _feedbackBytes = 0, _feedbackEpoch = 0, _feedbackSinceUs = 0;

  /// bitrate-adaptive-v1, or bitrate-adaptive-tracks-v1 on independent outputs
  /// (the broker grants that one only with the tracks marker).
  bool get adaptiveBitrate => connection.bitrateAdaptive;
  bool _losslessOffered = false;

  /// 게임 마우스 holds the mouse: no lossless tiles. Its
  /// pings say "lt0-" instead of "lt1-", and the Host drops every tile with
  /// its next video frame; a Host without that keeps them.
  bool get losslessTilesPaused => _losslessPaused;
  bool _losslessPaused = false;

  /// Pauses or resumes the tiles at once with a ping of its own (one ping is
  /// outstanding at a time: RTT then measures with this one). While the
  /// display changes the next periodic ping carries it, as for the opt-in.
  void pauseLosslessTiles(bool paused) {
    if (paused == _losslessPaused) return;
    _losslessPaused = paused;
    if (!_losslessTilesSession ||
        !_losslessOffered ||
        _closed ||
        resizing ||
        _socket == null) {
      return;
    }
    _sendPing(_clock.elapsedMicroseconds);
  }

  bool get _losslessTilesSession =>
      _media is LosslessTileMedia &&
      (_media as LosslessTileMedia).losslessTiles;

  /// tiles-resync-v1: the engine said its tiles are poisoned; the next opt-in
  /// asks the Host to start them again (see [losslessTilesResyncMark]).
  bool _losslessResyncWanted = false;
  int? _losslessResyncAtUs;
  Duration _losslessResyncWait = losslessResyncInterval;

  /// Resync requests sent in this session, and the restarted tile sources
  /// the engine took (stream statistics; null from an engine without them).
  int losslessResyncs = 0;
  int? losslessRestarts;

  /// tiles-keep-v1: packets the engine took that followed an older packet than
  /// its last one (a loss that cost only the tiles the lost packets touched).
  int? losslessRebases;

  void _noteLosslessPoisoned(bool poisoned, int now) {
    if (!poisoned) {
      _losslessResyncWait = losslessResyncInterval;
      return;
    }
    if (!_losslessTilesSession ||
        _losslessPaused ||
        !_losslessOffered ||
        _media is! LosslessResyncMedia ||
        !(_media as LosslessResyncMedia).losslessResync) {
      return;
    }
    final last = _losslessResyncAtUs;
    if (last != null && now - last < _losslessResyncWait.inMicroseconds) {
      return;
    }
    if (last != null) {
      final doubled = _losslessResyncWait * 2;
      _losslessResyncWait = doubled > losslessResyncLongest
          ? losslessResyncLongest
          : doubled;
    }
    _losslessResyncWanted = true;
    // At once with a ping of its own, as a pause is; while the display changes
    // the next periodic ping carries it.
    if (!_closed && !resizing && _socket != null) _sendPing(now);
  }

  void _sendPing(int now) {
    final tiles = _losslessTilesSession;
    // An engine that stopped compositing after the opt-in (Android: a later
    // start without GPU or memory room for its picture) pauses the tiles as
    // 마우스 잠금 does; the Host keeps the opt-in for the whole session
    // otherwise.
    final prefix = tiles
        ? (_losslessPaused ? losslessTilesPausePrefix : losslessTilesPingPrefix)
        : (_losslessOffered ? losslessTilesPausePrefix : '');
    final moves =
        tiles &&
        !_losslessPaused &&
        _media is LosslessMoveMedia &&
        (_media as LosslessMoveMedia).losslessMoves;
    final resync = tiles && !_losslessPaused && _losslessResyncWanted;
    final keep =
        tiles &&
        !_losslessPaused &&
        _media is LosslessKeepMedia &&
        (_media as LosslessKeepMedia).losslessKeep;
    if (resync) {
      _losslessResyncWanted = false;
      _losslessResyncAtUs = now;
      losslessResyncs++;
    }
    _ping =
        '$prefix${moves ? losslessTilesMovesMark : ''}'
        '${resync ? losslessTilesResyncMark : ''}'
        '${keep ? losslessTilesKeepMark : ''}${++_nonce}';
    _pingUs = now;
    _send({'type': 'ping', 'id': _ping!});
  }

  bool get closed => _closed;

  /// The connection is up and the Host is still setting the virtual display
  /// this connection asked for; ends when the stream's size arrives.
  bool get preparingInitialDisplay =>
      !_closed && _initialPreparationDeadlineUs != null;

  // input-latency-v1: only a connection whose broker granted it samples input
  // (independent outputs are not measured by this protocol).
  late final InputLatencyMeter? _latency =
      connection.inputLatency && _tracks == null ? InputLatencyMeter() : null;

  /// Recent input latency of this connection; `supported` is false when the
  /// broker did not grant input-latency-v1 (released broker or host).
  InputLatencySummary get inputLatency =>
      _latency?.summary(
        _clock.elapsedMicroseconds,
        frameSupported: _media is InputFrameWatchMedia,
      ) ??
      InputLatencySummary.unsupported;

  /// p50/p95 (ms) for diagnostics; null when unmeasured or not yet sampled.
  /// Input -> host injection is an ESTIMATE (see InputLatencySummary.toHost);
  /// input -> frame is a decode/texture proxy without display scan-out.
  double? get inputToHostP50Ms => inputLatency.toHost?.p50Ms;
  double? get inputToHostP95Ms => inputLatency.toHost?.p95Ms;
  double? get inputToFrameP50Ms => inputLatency.toFrame?.p50Ms;
  double? get inputToFrameP95Ms => inputLatency.toFrame?.p95Ms;

  /// The client's share of input -> frame: packet arrival -> native engine
  /// accepted it, and accepted -> handed to the texture (p50, ms).
  double? get inputPushP50Ms => inputLatency.framePush?.p50Ms;
  double? get inputDecodeP50Ms => inputLatency.frameDecode?.p50Ms;

  /// The tagged packet's bytes after its tag (InputLatencySummary.transfer,
  /// ms) and its size (bytes, p50).
  double? get inputTransferP50Ms => inputLatency.transfer?.p50Ms;
  double? get inputTransferP95Ms => inputLatency.transfer?.p95Ms;
  double? get inputFrameBytes => inputLatency.frameBytes?.p50Ms;

  /// Per input: the host's tag write -> the packet's arrival here
  /// (InputLatencySummary.downlink, ms).
  double? get inputDownlinkP50Ms => inputLatency.downlink?.p50Ms;
  double? get inputDownlinkP95Ms => inputLatency.downlink?.p95Ms;

  /// cursor-v1 was granted: the host leaves the cursor out of the video and
  /// this PC shows the remote shape as its own cursor (independent outputs
  /// only with cursor-tracks-v1; otherwise they keep the composed cursor).
  bool get cursorSeparated =>
      connection.cursor && (_tracks == null || connection.cursorTracks);

  /// text-input-v1 was granted: committed text may be sent as
  /// textInputMessages() through [input] (independent outputs keep keys).
  bool get textInput => connection.textInput && _tracks == null;

  /// touch-input-v1 was granted: touch frames may be sent with [sendTouch]
  /// (independent outputs never; the broker does not grant it for them).
  bool get touchInput => connection.touchInput && _tracks == null;

  /// edge-grab-v1 was granted: [askEdge] and [takeEdge] may be used, and the
  /// Host's lines come to [onEdgeLine].
  bool get edgeGrab => connection.edgeGrab && touchInput;
  void Function(RemoteEdgeLine line)? onEdgeLine;

  /// pen-input-v1 was granted (independent outputs never): a pen frame
  /// (pen_input.dart) given to [input] is sent. Elsewhere the pen is a mouse.
  bool get penInput => connection.penInput && _tracks == null;

  /// relative-mouse-v1 was granted. Without cursor-v1 nothing says when the
  /// remote cursor is hidden, so nothing can start capture.
  bool get relativeMouse => connection.relativeMouse && cursorSeparated;

  /// cursor-echo-v1 was granted (with cursor-v1 and relative-mouse-v1, one
  /// output): [echoCursor] asks the Host for the VM's real cursor position as
  /// it changes, while 게임 마우스 holds the mouse.
  bool get cursorEcho =>
      connection.cursorEcho && relativeMouse && _tracks == null;
  bool _cursorEchoing = false;
  bool get cursorEchoing => _cursorEchoing;

  /// Starts or stops the Host's cursor echo. False, with nothing sent, when
  /// not granted or not connected; a repeated value sends nothing.
  bool echoCursor(bool on) {
    if (!cursorEcho || _closed || _socket == null) return false;
    if (on == _cursorEchoing) return true;
    _cursorEchoing = on;
    _cursorEchoUsed = true;
    _send(cursorEchoMessage(on));
    return true;
  }

  /// cursor-compose-v1 was granted (with cursor-v1 and relative-mouse-v1):
  /// [composeCursor] asks the Host to draw the VM's real cursor into the
  /// video while 게임 마우스 holds the mouse; preferred over the echo. On
  /// independent outputs (relative-mouse-tracks-v1) the output the cursor is
  /// over draws it, and it is the only way 게임 마우스 shows the cursor there.
  bool get cursorCompose => connection.cursorCompose && relativeMouse;
  bool _cursorComposing = false;
  bool get cursorComposing => _cursorComposing;

  /// Starts or stops the Host's composed cursor. False, with nothing sent,
  /// when not granted or not connected; a repeated value sends nothing.
  bool composeCursor(bool on) {
    if (!cursorCompose || _closed || _socket == null) return false;
    if (on == _cursorComposing) return true;
    _cursorComposing = on;
    _cursorComposeUsed = true;
    _send(cursorComposeMessage(on));
    if (on) {
      _endComposeHold();
    } else {
      _startComposeHold();
    }
    return true;
  }

  /// pointer-hold-v1 was granted (one output; the composed cursor is there for
  /// an application that keeps the pointer on a spot): while 마우스 잠금 is on
  /// the Host brings the desktop's pointer to the places this PC's is at.
  bool get pointerHold =>
      connection.pointerHold && cursorCompose && _tracks == null;
  bool _pointerHolding = false;
  bool get pointerHolding => _pointerHolding;

  /// Every word of the Host on how the desktop's pointer stands meanwhile,
  /// also the same again.
  void Function(PointerStanding word)? onPointerStanding;

  /// The user holds the mouse, or let go of it. False, with nothing sent, when
  /// not granted or not connected; a repeated value sends nothing.
  bool holdPointer(bool on) {
    if (!pointerHold || _closed || _socket == null) return false;
    if (on == _pointerHolding) return true;
    _pointerHolding = on;
    _pointerHoldUsed = true;
    _send(pointerHoldMessage(on));
    return true;
  }

  /// background-video-v1 was granted: [setBackground] tells the Host that the
  /// remote view is hidden (one picture a second) or shown again (every
  /// frame, starting with an IDR).
  bool get backgroundVideo => connection.backgroundVideo;
  bool _background = false, _backgroundHidOnce = false;
  bool get background => _background;

  /// False, with nothing sent, when not granted or closed. A repeated value
  /// sends nothing; the Host starts every session shown. While the socket is
  /// being replaced nothing can be sent: the value is sent again once it is
  /// back ([_backgroundAfterResume]).
  bool setBackground(bool hidden) {
    if (!backgroundVideo || _closed) return false;
    if (hidden == _background) return true;
    _background = hidden;
    if (hidden) _backgroundHidOnce = true;
    _send(backgroundVideoMessage(hidden));
    return true;
  }

  /// gamepad-v1 was granted: [sendGamepad] carries one protocol message
  /// (gamepad.dart's GamepadForwarder makes them) and [gamepadRumble] the
  /// Host's rumble for this session's pads.
  bool get gamepad => connection.gamepad;
  final _gamepadRumble = StreamController<GamepadRumble>.broadcast();
  Stream<GamepadRumble> get gamepadRumble => _gamepadRumble.stream;

  /// False, with nothing sent, when not granted or closed, before the first
  /// picture (the Host takes pads only once its session runs), while the
  /// socket is replaced, or while the Host is away (the broker drops what the
  /// client sends then). [gamepadResync] says when to send them again.
  bool sendGamepad(Map<String, Object?> message) {
    if (!gamepad ||
        _closed ||
        _socket == null ||
        _resumingTransport ||
        _hostResuming ||
        !frameReady) {
      if (gamepad) _gamepadTally.message(message, taken: false);
      return false;
    }
    _send(message);
    _gamepadTally.message(message, taken: true);
    // A state goes only when the pad changed: its user is at the stream.
    if (message['type'] == 'gamepad.state') {
      _lastInputUs = _clock.elapsedMicroseconds;
    }
    return true;
  }

  /// gamepad-v1 counts for the statistics rows (gamepadStatsFields).
  final _gamepadTally = GamepadTally();

  /// gamepad-v1: the stream takes pad states again (its first picture, a
  /// replaced socket, the Host back). Every pad's state is sent again then: one
  /// sent meanwhile may never have reached the Host (the broker set the pads
  /// neutral when the client went away), and a pad that does not change sends
  /// nothing by itself.
  Stream<void> get gamepadResync => _gamepadResync.stream;
  final _gamepadResync = StreamController<void>.broadcast();
  void _resyncGamepads() {
    if (gamepad && !_closed && !_gamepadResync.isClosed) {
      _gamepadResync.add(null);
    }
  }

  /// A request sent just before the socket was lost may never have reached
  /// the Host: a session that ever hid says where it stands again.
  void _backgroundAfterResume() {
    if (backgroundVideo && _backgroundHidOnce && !_closed) {
      _send(backgroundVideoMessage(_background));
    }
  }

  /// The Host keeps a composed cursor, an echo or caret reports until told
  /// otherwise, and a change made while the socket was replaced or the Host
  /// was away never reached it: once back, each one this session ever
  /// changed goes again as it stands now (a repeat changes nothing there).
  /// A held pointer it lets go of meanwhile, and answers when it has it again.
  /// The same after a lock of Windows ([_afterLock]).
  bool _cursorComposeUsed = false,
      _cursorEchoUsed = false,
      _pointerHoldUsed = false,
      _caretWatchUsed = false;
  void _cursorAfterResume() {
    if (_closed) return;
    if (cursorCompose && _cursorComposeUsed) {
      _send(cursorComposeMessage(_cursorComposing));
    }
    if (cursorEcho && _cursorEchoUsed) {
      _send(cursorEchoMessage(_cursorEchoing));
    }
    if (pointerHold && _pointerHoldUsed) {
      _send(pointerHoldMessage(_pointerHolding));
    }
    if (caretSupported && _caretWatchUsed) {
      _send(caretWatchMessage(_caretWatching));
    }
  }

  /// After compose off the video still carries the VM's cursor until the
  /// Host's next tick (one round trip). Meanwhile no local cursor is shown:
  /// cursor records wait here and the view keeps its fallback pointer away.
  /// The Host's first real record (a shape, or a visible state; it composes
  /// only hidden states) names the last composed tick by its PTS; the first
  /// video frame after that tick given to the decoder ends the wait. A cursor
  /// that stays hidden sends nothing, so 250 ms beyond the measured round
  /// trip ends it in any case.
  bool get cursorSettling => _composeHeld != null;
  List<(int, Uint8List)>? _composeHeld;
  int? _composeAckPts;
  int _composeVideoPts = -1;
  Timer? _composeTimer;

  void _startComposeHold() {
    _composeHeld ??= [];
    _composeAckPts = null;
    _composeVideoPts = -1;
    _composeTimer?.cancel();
    final rtt = (rttMs ?? 0).clamp(0, 750).round();
    _composeTimer = Timer(Duration(milliseconds: 250 + rtt), _endComposeHold);
  }

  /// Cursor records of this decoder that came before its key frame: every
  /// shape (ids strictly increase) and the last state.
  final _cursorEarly = <(int, Uint8List)>[];

  void _keepEarlyCursor(int epoch, Uint8List record) {
    if (record[0] == cursorStateRecord) {
      _cursorEarly.removeWhere((kept) => kept.$2[0] == cursorStateRecord);
    }
    if (_cursorEarly.length >= 40) _cursorEarly.removeAt(0);
    _cursorEarly.add((epoch, Uint8List.fromList(record)));
  }

  /// The decoder has its key frame, on whichever path it came.
  void _keyFrameHere() {
    _awaitingKeyFrame = false;
    if (_cursorEarly.isEmpty) return;
    final kept = List.of(_cursorEarly);
    _cursorEarly.clear();
    if (_closed) return;
    final held = _composeHeld;
    if (held != null) {
      held.addAll(kept);
      return;
    }
    // Invoked in order now, as in _endComposeHold.
    for (final (epoch, record) in kept) {
      unawaited(_presentCursor(epoch, record).catchError((Object _) {}));
    }
  }

  /// One cursor record of [pts] while the hold lasts.
  void _holdCursor(int epoch, Uint8List record, int pts) {
    final held = _composeHeld!..add((epoch, record));
    if (record[0] == cursorShapeRecord || record[1] & 1 != 0) {
      _composeAckPts ??= pts;
    }
    final ack = _composeAckPts;
    if ((ack != null && _composeVideoPts > ack) || held.length >= 64) {
      _endComposeHold();
    }
  }

  /// A video frame of [pts] reached the decoder.
  void _composeVideo(int pts) {
    if (_composeHeld == null) return;
    if (pts > _composeVideoPts) _composeVideoPts = pts;
    final ack = _composeAckPts;
    if (ack != null && pts > ack) _endComposeHold();
  }

  void _endComposeHold() {
    final held = _composeHeld;
    _composeTimer?.cancel();
    _composeTimer = null;
    if (held == null) return;
    _composeHeld = null;
    if (_closed) return;
    // Invoked in order now; the platform channel keeps that order with every
    // later record.
    for (final (epoch, record) in held) {
      unawaited(_presentCursor(epoch, record).catchError((Object _) {}));
    }
    notifyListeners();
  }

  /// Sends one touch frame (touch_input.dart) in order with other input.
  /// False, with nothing sent, when touch-input-v1 was not granted, the frame
  /// is invalid, or input is not accepted now (not captured, resizing, closed,
  /// before the first picture). The Host releases every contact on
  /// `input.reset` (capture loss, close) and ignores later move/up/cancel of
  /// released contacts.
  bool sendTouch(List<RemoteTouchContact> contacts) {
    if (!SessionHumanSource.inputAllowed) return false;
    final message = touchInput ? touchInputMessage(contacts) : null;
    if (message == null ||
        _clipboardTransferBlocked ||
        !captured ||
        _closed ||
        resizing ||
        !_inputReady ||
        _socket == null) {
      return false;
    }
    _inputGate.add(message);
    return true;
  }

  /// The contact [id] rests at [point]: is a line that can be dragged within
  /// [reach] (shares of the picture, edge_grab.dart)? In order with the touch
  /// frames, and only where [sendTouch] would send one. False: not asked.
  bool askEdge(int id, Offset point, Size reach) =>
      _sendEdge(edgeAskMessage(id, point, reach));

  /// That contact drags the line the Host named for it from now on.
  bool takeEdge(int id) => _sendEdge(edgeTakeMessage(id));
  bool _sendEdge(Map<String, dynamic>? message) {
    if (!SessionHumanSource.inputAllowed ||
        message == null ||
        !edgeGrab ||
        _clipboardTransferBlocked ||
        !captured ||
        _closed ||
        resizing ||
        !_inputReady ||
        _socket == null) {
      return false;
    }
    _inputGate.add(message);
    return true;
  }

  /// caret-v1 was granted (independent outputs never): [watchCaret] asks the
  /// Host for text-caret reports, which arrive in [caretUpdates]. False for an
  /// older Host or broker, whose clients follow taps instead.
  bool get caretSupported => connection.caret && _tracks == null;

  /// The latest caret report of the Host (stamped with its arrival time), or
  /// null before one / after watching stopped. Listeners fire per report.
  final ValueNotifier<RemoteCaret?> caretUpdates = ValueNotifier(null);
  bool _caretWatching = false;

  /// Starts or stops the Host's caret reports (the soft keyboard opened or
  /// closed). False, with nothing sent, when not supported or not connected.
  bool watchCaret(bool on) {
    if (!caretSupported || _closed || _socket == null) return false;
    if (on == _caretWatching) return true;
    _caretWatching = on;
    _caretWatchUsed = true;
    if (!on) caretUpdates.value = null;
    _send(caretWatchMessage(on));
    return true;
  }

  /// display-scale-v1 was granted: the Host sets the Windows display scale of
  /// the streamed output to [displayScaleWanted] (independent outputs: of
  /// every owned output, only with display-scale-outputs-v1).
  bool get displayScaleSupported =>
      (connection.displayScaleControl || connection.displayScale != null) &&
      (_tracks == null || connection.displayScaleOutputs);

  /// The scale this client asked for last (the connect request's at first).
  late int? displayScaleWanted = displayScaleSupported
      ? connection.displayScale
      : null;

  /// The Host's latest result for this session's output (null until one).
  DisplayScaleApplied? displayScaleApplied;

  /// stream-size-v1 was granted: full-size pictures within this client's
  /// declared decoder limits, portrait outputs up to 2160x3840, mid-epoch
  /// picture changes and `stream.decoder` load reports.
  bool get streamSize => connection.streamSize != null && _tracks == null;

  /// The pointer belongs to the source, even if a decoder restart replaces
  /// its texture during a drag or pan. Other streams still follow the texture.
  /// An actual viewport change also discards input before binding the source.
  int? get pointerSourceId {
    if (textureId == null || !streamSize || _epoch == 0) return textureId;
    return _epoch;
  }

  /// stream-size-v1: the Host's picture scale of the source (per mille) and
  /// why it is smaller; null without the grant or before the Host said.
  int? encodeScale;
  EncodeLimit? encodeLimit;

  /// This client's decoder busy share in the last report (per mille).
  int? decoderBusy;

  /// The picture changes size within the epoch (stream-size-v1) until the
  /// restarted decoder has a frame; input continues (same source).
  bool get pictureChanging => _pictureChanging;
  bool _pictureChanging = false;

  void _readEncodeScale(Map<String, dynamic> event) {
    if (!streamSize) return;
    final scale = event['encodeScale'];
    encodeScale = scale is int && scale >= 1 && scale <= 1000 ? scale : null;
    encodeLimit = EncodeLimit.parse(event['encodeLimit']);
  }

  /// stream-size-v1: the Host restarted its encoder at another scale of the
  /// same source within this epoch (a measured overload, or headroom again).
  /// Only the decoder restarts, at the new size from the next IDR; input
  /// capture and the remote pointer state are kept.
  Future<void> _rescale(Map<String, dynamic> event, int w, int h) async {
    final limits = _activeDecoderLimits!;
    final source = (sourceWidth, sourceHeight);
    if (event['sourceWidth'] != source.$1 ||
        event['sourceHeight'] != source.$2 ||
        event['fpsTarget'] != connection.options.fps ||
        w > (source.$1 ?? 0) ||
        h > (source.$2 ?? 0) ||
        w >
            (connection.streamSizeV2
                ? limits.maxWidth
                : connection.options.maxWidth) ||
        h >
            (connection.streamSizeV2
                ? limits.maxHeight
                : connection.options.maxHeight) ||
        !limits.fits(w, h, connection.options.fps)) {
      throw const FormatException('Invalid picture change.');
    }
    _readEncodeScale(event);
    if (w == width && h == height) {
      notifyListeners();
      return;
    }
    final captureRevision = _captureRevision;
    _mediaRevision++;
    _latency?.resetFrames();
    _pictureChanging = true;
    final media = _media;
    final texture = await _startedMedia(
      media is PictureChangeMedia
          ? (media as PictureChangeMedia).restart(w, h)
          : media.start(w, h),
    );
    if (_closed) {
      try {
        await _media.stop().timeout(const Duration(seconds: 2));
      } catch (_) {}
      return;
    }
    textureId = texture;
    width = w;
    height = h;
    _awaitingKeyFrame = true;
    _cursorEarly.clear();
    decodedFps = receivedMbps = textureFps = null;
    clientDecodeMs = clientDecodeMaxMs = clientQueueMs = null;
    gpuConvertMs = gpuWaitMs = publishDelayMs = null;
    clientQueuePackets = skippedDecodedFrames = null;
    textureWaitMs = textureUploadMs = null;
    textureQueuedFrames = skippedFramesTick = null;
    showTick = null;
    showReading = null;
    _showCounters.reset();
    appCpuPct10 = systemCpuPct10 = gpuDecodePct10 = gpu3dPct10 = null;
    _lastTextures = _lastDecodeCalls = 0;
    _lastDecodeTotalMs = _lastDecodeBusyMs = 0;
    _lastGpuConvertMs = _lastGpuWaitMs = _lastPublishDelayMs = 0;
    _lastPublishDelayFrames = 0;
    _lastUploads = _lastQueued = _lastSkipped = 0;
    _lastWaitTotalMs = _lastUploadTotalMs = 0;
    _lastAudioDropped = 0;
    _audioStats.reset();
    _lastFrames = 0;
    _lastOutputFrames.clear();
    _stallWatch.restart();
    decodedFpsLowest = null;
    _lastMediaUs = _lastVideoUs = _lastDecodedUs = _lastStatsUs =
        _clock.elapsedMicroseconds;
    _lastStatsBytes = receivedBytes;
    // The Host's picture change can release native capture. Restore only the
    // still-current ownership: focus loss, a menu or a fresh capture request
    // while the decoder restarted supersedes this old request. capture()
    // also fences its result against a later release/new owner.
    if (captured && captureRevision == _captureRevision && !_closed) {
      await capture(true);
    }
    if (!_closed) notifyListeners();
  }

  /// Asks the Host for another Windows display scale; false when not granted,
  /// already asked for or the session is over. The Host keeps it across
  /// resizes and puts the previous value back when the session ends.
  bool requestDisplayScale(int percent) {
    if (!displayScaleSupported ||
        _closed ||
        _socket == null ||
        !validDisplayScale(percent) ||
        percent == displayScaleWanted) {
      return false;
    }
    displayScaleWanted = percent;
    _displayScaleAsked = true;
    // A locked Windows takes none: sent once it is unlocked ([_afterLock]).
    if (!lockHolds) _send({'type': 'display.scale', 'scale': percent});
    notifyListeners();
    return true;
  }

  /// A scale chosen while the socket was replaced or the Host was away never
  /// reached it, and choosing it again sends nothing (it is already the
  /// wanted one): once back, the scale chosen in this session goes again
  /// unless the Host's last report already shows it.
  bool _displayScaleAsked = false;
  void _displayScaleAfterResume() {
    final wanted = displayScaleWanted;
    if (_closed ||
        lockHolds ||
        !_displayScaleAsked ||
        !displayScaleSupported ||
        wanted == null ||
        displayScaleApplied?.scale == wanted) {
      return;
    }
    _send({'type': 'display.scale', 'scale': wanted});
  }

  CursorView? _cursorView;
  int? _cursorViewTexture;
  bool _cursorFailureLogged = false;
  bool _cursorStateReady = false;
  int? _cursorStateTexture;
  bool _cursorHidden = false;
  Timer? _cursorRetry;
  int _cursorStateRevision = 0;
  static const _cursorRetryDelays = [
    Duration(milliseconds: 100),
    Duration(milliseconds: 250),
    Duration(milliseconds: 500),
  ];

  void _cancelCursorRetry() {
    _cursorRetry?.cancel();
    _cursorRetry = null;
  }

  /// The current accepted cursor state says hidden. Missing or failed state is
  /// not hidden: only an explicit record is proof.
  bool get remoteCursorHidden => _cursorHidden && !localCursorFallback;

  /// A separated cursor needs one successfully accepted current native state.
  /// Shape-only, missing data and native failures keep a usable local pointer.
  /// A successful explicit-hidden state is ready; baked legacy cursors keep
  /// their existing video-only presentation.
  bool get localCursorFallback =>
      cursorSeparated &&
      (!_cursorStateReady || _cursorStateTexture != textureId);

  /// Picture geometry for the native cursor presenter; repeated identical
  /// geometry for the same decoder is sent once.
  Future<void> cursorView(CursorView view) async {
    final media = _media;
    final texture = textureId;
    if (!cursorSeparated ||
        _closed ||
        media is! RemoteCursorMedia ||
        texture == null ||
        !view.valid ||
        (view == _cursorView && texture == _cursorViewTexture)) {
      return;
    }
    _cursorView = view;
    _cursorViewTexture = texture;
    try {
      await (media as RemoteCursorMedia)
          .cursorView(view)
          .timeout(const Duration(seconds: 2));
    } catch (_) {
      // Retried with the next layout; a cursor view never ends the session.
      if (identical(_cursorView, view)) _cursorView = null;
    }
  }

  Future<void> _presentCursor(int epoch, Uint8List record) async {
    // Compose-off may hold records across an ordinary decoder restart.
    if (_tracks == null && epoch != _epoch) return;
    final media = _media;
    if (media is! RemoteCursorMedia) return;
    final texture = textureId;
    if (texture == null) return;
    final state = record[0] == cursorStateRecord;
    if (state) {
      _cancelCursorRetry();
      _cursorStateRevision++;
    }
    final revision = _cursorStateRevision;
    final mediaRevision = _mediaRevision, mediaEpoch = _epoch;
    final topology = _tracks?.topology;
    bool current({bool retry = false}) =>
        !_closed &&
        _closing == null &&
        texture == textureId &&
        revision == _cursorStateRevision &&
        mediaRevision == _mediaRevision &&
        mediaEpoch == _epoch &&
        topology == _tracks?.topology &&
        (!retry ||
            (!resizing &&
                !_trackDecoderStarting &&
                (_tracks != null || !_awaitingKeyFrame) &&
                !cursorSettling));
    // Only a state may be retried: native shape IDs strictly increase. A
    // replayed position would move the pointer back, so retry visibility and
    // shape identity only, never an old application warp or cursor echo.
    final retryState = state ? Uint8List.fromList(record) : null;
    if (retryState != null) {
      retryState[1] &= 1;
      retryState.fillRange(8, 16, 0);
    }
    Future<void> present(int attempt) async {
      if (!current(retry: attempt != 0)) return;
      try {
        await (media as RemoteCursorMedia)
            .cursor(epoch, attempt == 0 ? record : retryState!)
            .timeout(const Duration(seconds: 2));
        if (!current(retry: attempt != 0)) return;
        if (state) {
          final hidden = record[1] & 1 == 0;
          final changed = localCursorFallback || hidden != _cursorHidden;
          _cursorStateReady = true;
          _cursorStateTexture = texture;
          _cursorHidden = hidden;
          if (changed) notifyListeners();
        }
        return;
      } on PlatformException catch (error) {
        if (!current(retry: attempt != 0)) return;
        if (error.code == 'session_replaced') {
          if (attempt == 0) rethrow;
          diagnosticCode = error.code;
          await _fail(l10n.disconnectedReconnect);
          return;
        }
        _cursorFailed();
      } on TimeoutException {
        if (!current(retry: attempt != 0)) return;
        _cursorFailed();
      }
      if (retryState == null ||
          attempt >= _cursorRetryDelays.length ||
          !current(retry: true)) {
        return;
      }
      _cursorRetry = Timer(_cursorRetryDelays[attempt], () {
        _cursorRetry = null;
        if (!current(retry: true)) return;
        unawaited(present(attempt + 1).catchError((Object _) {}));
      });
    }

    await present(0);
  }

  void _cursorFailed() {
    // The picture/input keep working and Flutter supplies a visible fallback.
    final changed = !localCursorFallback;
    _cursorStateReady = false;
    _cursorStateTexture = null;
    _cursorHidden = false;
    if (changed && !_closed) notifyListeners();
    // Debug text is fixed, never a native exception or clipboard content.
    if (_cursorFailureLogged) return;
    _cursorFailureLogged = true;
    assert(() {
      debugPrint('Remote debug: native cursor presentation failed');
      return true;
    }());
  }

  /// The current view owns move ordering. Revoking an old view cannot remove a
  /// newer view's binding, and resets discard rather than flush stale moves.
  VoidCallback bindPointerOrdering({
    required VoidCallback beforeKey,
    required VoidCallback discard,
  }) {
    _discardPointerInput?.call();
    if (_closed) {
      discard();
      return () {};
    }
    final owner = Object();
    _pointerOrderingOwner = owner;
    _beforeKeyInput = beforeKey;
    _discardPointerInput = discard;
    return () {
      if (!identical(_pointerOrderingOwner, owner)) return;
      _pointerOrderingOwner = null;
      _beforeKeyInput = null;
      _discardPointerInput = null;
      discard();
    };
  }

  ClipboardSession? clipboard;

  /// print-v1: what the VM printed to its Multitap printer, offered for local
  /// printing (null when not granted or before the first picture). Its own
  /// notifications are not repeated here; the view listens to it directly.
  PrintSession? printer;

  /// channel-resume-v1 (channel_redial.dart): the broker granted it, so
  /// printing, shared folders and USB devices that ended for a transient
  /// reason are dialled again in this session, and the Host does the same.
  bool get channelResume => _channelResume;
  bool _channelResume = false;
  late final ChannelRedial _printRedial = _redial(_replacePrint),
      _driveRedial = _redial(_replaceDrive),
      _usbRedial = _redial(_replaceUsb);
  ChannelRedial _redial(Future<bool> Function() dial) => ChannelRedial(
    enabled: () => _channelResume && !_closed,
    away: () => resuming,
    dial: dial,
    changed: _redialChanged,
  );

  /// The ended channel each redial already heard of, and how many print
  /// channels this session dialled (each keeps its documents in its own folder).
  Object? _printSettled, _driveSettled, _usbSettled;
  int _printDials = 0;

  /// A channel is down and coming back by itself (or waits for the stream):
  /// the ended object says so to the views, which then show no "connect
  /// again" notice. It is cleared when nothing more is tried.
  void _redialChanged() {
    if (_closed) return;
    final print = printer, folders = drive, devices = usb;
    if (print != null) {
      final recovering = print.closed && _printRedial.recovering;
      // Nothing takes its place: what waited for the next channel is lost,
      // and counted before the views hear of the end.
      if (identical(print, _printSettled) && !recovering) {
        unawaited(print.abandon());
      }
      print.recovering = recovering;
    }
    if (folders != null) {
      folders.recovering = folders.closed && _driveRedial.recovering;
    }
    if (devices != null) {
      devices.recovering = devices.closed && _usbRedial.recovering;
    }
    notifyListeners();
  }

  /// A side channel ended with [error] (null: this session closed it).
  void _channelEnded(
    ChannelRedial redial,
    String kind,
    String? error,
    bool refused,
  ) {
    if (error == null) return;
    if (!refused && channelEndTransient(kind, error)) {
      redial.ended();
    } else {
      redial.refused();
    }
  }

  void _printerChanged() {
    final current = printer;
    if (_closed || current == null) return;
    if (current.closed) {
      if (identical(current, _printSettled)) return;
      _printSettled = current;
      _channelEnded(_printRedial, 'print', current.error, current.dialRefused);
    } else if (current.ready) {
      _printRedial.paired();
    }
  }

  Future<bool> _replacePrint() async {
    final previous = printer, url = connection.printWebSocketUrl;
    if (_closed || previous == null || !previous.closed || url == null) {
      return true;
    }
    previous.removeListener(_printerChanged);
    final fresh = _printSession(
      url,
      '${connection.sessionId}-r${++_printDials}',
    );
    fresh
      ..inherit(previous)
      ..addListener(_printerChanged);
    printer = fresh;
    notifyListeners();
    // Let both views follow the new printer before the old one stops saying
    // it is recovering. Otherwise a successful redial says to reconnect.
    previous.recovering = false;
    unawaited(fresh.start());
    return true;
  }

  Future<bool> _replaceDrive() async {
    final previous = drive, factory = driveFactory;
    if (_closed || previous == null || !previous.closed || factory == null) {
      return true;
    }
    previous.removeListener(_driveChanged);
    previous.recovering = false;
    // The same folders, ids and names: the desktop maps them as before.
    final fresh = factory(connection, _token)..inherit(previous);
    drive = fresh..addListener(_driveChanged);
    notifyListeners();
    unawaited(fresh.start().catchError((Object _) {}));
    return true;
  }

  Future<bool> _replaceUsb() async {
    final previous = usb, factory = usbFactory;
    if (_closed || previous == null || !previous.closed || factory == null) {
      return true;
    }
    // Never two owners of one device: the ended channel first gives every
    // device back to the PC. A timeout is uncertainty, so nothing is dialled
    // in this attempt.
    try {
      await previous.settled.timeout(const Duration(seconds: 6));
    } on TimeoutException {
      return false;
    }
    if (_closed || !identical(usb, previous)) return true;
    // A Host or client outage can start while native USB ownership drains.
    // Leave this channel in place so ChannelRedial waits for the stream.
    if (resuming) return false;
    previous.removeListener(_usbChanged);
    previous.recovering = false;
    // The devices that were connected then, if they are still plugged in.
    final fresh = factory(connection, _token)..resumeChannel(previous);
    usb = fresh..addListener(_usbChanged);
    notifyListeners();
    unawaited(fresh.start().catchError((Object _) {}));
    return true;
  }

  /// Folders shared with the VM (drive-v1); null when not granted.
  DriveSession? drive;

  /// folders-return-v1: the folder channel of the session that this one
  /// follows in its window (folder_carry.dart). Set before [start].
  DriveSession? driveBefore;

  /// What was shared there goes on here.
  bool get foldersGoOn => _foldersGoOn;
  bool _foldersGoOn = false;
  void _driveChanged() {
    final current = drive;
    if (_closed || current == null) return;
    if (current.closed) {
      if (!identical(current, _driveSettled)) {
        _driveSettled = current;
        _channelEnded(
          _driveRedial,
          'drive',
          current.error,
          current.dialRefused,
        );
      }
    } else if (current.ready) {
      _driveRedial.paired();
    }
    notifyListeners();
  }

  /// USB devices of this PC lent to the VM (usb-v1); null when not granted.
  UsbSession? usb;
  bool _clipboardTransferBlocked = false,
      _clipboardTransferBlockRequested = false;
  bool get clipboardTransferBlocked => _clipboardTransferBlocked;
  bool get preparingClipboardPaste => _inputGate.preparingPaste;

  /// The UI may block new actions while preserving one already authorized
  /// Ctrl+V. Real focus loss still uses capture(false), which revokes it.
  void setClipboardTransferBlocked(bool blocked) {
    _clipboardTransferBlockRequested = blocked;
    _clipboardTransferBlocked =
        blocked || (_clipboardTransferBlocked && _inputGate.preparingPaste);
    _inputGate.setClipboardBlocked(_clipboardTransferBlocked);
  }

  void _clipboardPasteSettled() {
    _clipboardTransferBlocked =
        _clipboardTransferBlockRequested ||
        (_clipboardTransferBlocked && _inputGate.preparingPaste);
    _inputGate.setClipboardBlocked(_clipboardTransferBlocked);
    if (!_closed) notifyListeners();
  }

  void _cancelBlockedClipboardPaste() {
    unawaited(clipboard?.cancelTransfer());
    if (!_closed) notifyListeners();
  }

  void _usbChanged() {
    final current = usb;
    if (_closed || current == null) return;
    if (current.closed) {
      if (!identical(current, _usbSettled)) {
        _usbSettled = current;
        _channelEnded(_usbRedial, 'usb', current.error, current.dialRefused);
      }
    } else if (current.ready) {
      _usbRedial.paired();
    }
    notifyListeners();
  }

  RemoteInputGate? _ownedInputGate;
  RemoteInputGate get _inputGate => _ownedInputGate ??= _makeInputGate();
  RemoteInputGate _makeInputGate() {
    return RemoteInputGate(
      send: _sendInput,
      pasteEnabled: () =>
          !_closed &&
          !resizing &&
          captured &&
          clipboard?.automatic == true &&
          clipboard?.canSend == true,
      preparePaste: () => clipboard?.preparePaste() ?? Future.value(true),
      onPasteBlocked: () => clipboard?.pasteBlocked(),
      onPasteSettled: _clipboardPasteSettled,
      onBlockedEscape: _cancelBlockedClipboardPaste,
      observationEnabled: () => _observabilityEnabled,
      nowUs: () => _clock.elapsedMicroseconds,
      onWaitObserved: (us, queued) {
        if (!_observabilityEnabled || _closed) return;
        _gateWaitCount++;
        if (us > _gateWaitMaxUs) _gateWaitMaxUs = us;
      },
    );
  }

  void _clipboardChanged() {
    if (!_closed) {
      final current = clipboard;
      if (current != null && current.closed) {
        _clipboardSettleTimer?.cancel();
        _clipboardSettleTimer = null;
        // Ended for good: nothing is dialled, and the views' stop notice says so.
        if (!current.canReconnect) _clipboardLost = false;
        _scheduleClipboardReconnect(current);
      } else {
        if (current != null && current.ready) {
          // The clipboard works again; the count starts again only once the
          // pair has lasted.
          _clipboardLost = false;
          if (_clipboardReconnectAttempts > 0) {
            _clipboardSettleTimer ??= Timer(clipboardSettled, () {
              _clipboardSettleTimer = null;
              _clipboardReconnectAttempts = 0;
            });
          }
        }
        unawaited(current?.setSharingActive(captured));
      }
      notifyListeners();
    }
  }

  Future<void> start() => _starting ??= _start();
  Future<void> _start() async {
    if (_closed) return;
    // monitors = independent outputs ("모든 모니터"), so a failing
    // all-monitor session is distinguishable in the diagnostics.
    connectTiming.mark('start', _clock.elapsedMicroseconds);
    connectTiming.facts.addAll(connection.rateFacts);
    ProductLog.instance.record(LogEvent.streamStart, {
      if (connection.trackPlan != null)
        'monitors': connection.trackPlan!.outputs.length,
    });
    try {
      if (_tracks != null && _media is! RemoteTrackMedia) {
        throw PlatformException(code: 'independent_outputs_unavailable');
      }
      final viewport = connection.initialViewport?.viewport;
      final plan = connection.trackPlan;
      _prepareDecoder(
        viewport?.width ?? plan?.outputs.first.width ?? 1920,
        viewport?.height ?? plan?.outputs.first.height ?? 1080,
        viewport?.fps ?? connection.options.fps,
        plan?.outputs.length ?? 1,
      );
      _socket = await _dialer(connection.webSocketUrl, _token);
      connectTiming.mark('socket', _clock.elapsedMicroseconds);
      if (_closed) {
        await _socket!.close();
        return;
      }
      _socket!.pingInterval = const Duration(seconds: 10);
      _input = _media.input.listen((event) {
        if (event['type'] == 'capture.released') {
          _discardPointerInput?.call();
          _captureRevision++;
          leftCaptured = captured && event['left'] == true;
          captured = false;
          _inputGate.reset();
          unawaited(clipboard?.setSharingActive(false));
          _send({'type': 'input.reset'});
          notifyListeners();
        } else {
          if (event['event'] == 'text' &&
              (!textInput ||
                  !validTextInputMessage(event) ||
                  !captured ||
                  _closed ||
                  resizing ||
                  !_inputReady)) {
            return;
          }
          if (event['event'] == 'moveRelative' &&
              (!relativeMouse || lockHolds)) {
            return;
          }
          if (event['type'] == 'input.reset') {
            _discardPointerInput?.call();
          } else if (event['type'] == 'input' &&
              (event['event'] == 'key' || event['event'] == 'text')) {
            _beforeKeyInput?.call();
          }
          if (event['type'] == 'input.reset' ||
              (captured && !_closed && !resizing && _inputReady)) {
            _inputGate.add(event);
          }
        }
      }, onError: (_) => _fail(l10n.couldntPrepareKeyboardInputSo));
      _lastMediaUs = _lastArrivalUs = _clock.elapsedMicroseconds;
      if (connection.initialViewport != null || connection.profileTracks) {
        _initialPreparationDeadlineUs = _lastMediaUs + 90000000;
      }
      _lastVideoUs = _lastDecodedUs = _lastMediaUs;
      _timer = Timer.periodic(
        const Duration(seconds: 1),
        (_) => unawaited(_poll()),
      );
      _frameTally ??= FrameWatch.open();
      if (adaptiveBitrate) {
        _feedbackSinceUs = _clock.elapsedMicroseconds;
        _feedbackTimer = Timer.periodic(
          const Duration(milliseconds: 100),
          (_) => _sendFeedback(),
        );
      }
      status = connection.initialViewport != null
          ? l10n.preparingVirtualDisplayResolution
          : l10n.waitingHostScreen;
      notifyListeners();
      await for (final message in _resumableInbox()) {
        if (_closed) break;
        if (message is String) {
          if (message.length > 65536) throw const FormatException();
          final event = jsonDecode(message) as Map<String, dynamic>;
          assert(() {
            if (event['type'] == 'stream.info') {
              debugPrint(
                'Remote debug: stream.info ${event['width']}x${event['height']}',
              );
            } else if (event['type'] == 'session.ended') {
              final reason = event['reason'];
              final safeReason =
                  reason is String && RegExp(r'^[a-z_]{1,64}$').hasMatch(reason)
                  ? reason
                  : 'unspecified';
              debugPrint('Remote debug: session.ended reason=$safeReason');
            }
            return true;
          }());
          await _control(event);
        } else if (message is List<int>) {
          // Dequeue time: client-side backlog counts as path delay too.
          final arrivedUs = _clock.elapsedMicroseconds;
          if (_tracks != null) {
            final bytes = message is Uint8List
                ? message
                : Uint8List.fromList(message);
            // cursor-tracks-v1 records (TVT1 kind 3) exist only in a granted
            // connection; anywhere else they stay an invalid output packet.
            if (cursorSeparated &&
                bytes.length > 4 &&
                bytes[4] == cursorMediaKind) {
              final record = _tracks.cursorRecord(bytes);
              // Never a position: the pointer is already over its output.
              if (record != null &&
                  (!validCursorRecord(record) ||
                      (record[0] == cursorStateRecord && record[1] & 2 != 0))) {
                throw const FormatException();
              }
              receivedBytes += bytes.length;
              if (record != null) await _presentCursor(0, record);
              continue;
            }
            if (!_tracks.accept(bytes, _clock.elapsedMicroseconds)) continue;
            _lastMediaUs = _clock.elapsedMicroseconds;
            if (bytes[4] == 1) _lastVideoUs = _lastMediaUs;
            receivedBytes += bytes.length;
            // bitrate-adaptive-tracks-v1: a packet is named by its pts and the
            // topology's low 16 bits, as the Host's controller names it.
            if (adaptiveBitrate) _noteTrackArrival(bytes, arrivedUs);
            await _pushMedia(() => _media.push(bytes));
            continue;
          }
          final wireEpoch = message.length >= 4
              ? message[2] | (message[3] << 8)
              : -1;
          // cursor-v1 records (kind 3) exist only in a granted connection;
          // anywhere else they stay an invalid stream message.
          final cursorRecord =
              cursorSeparated &&
              message.isNotEmpty &&
              message[0] == cursorMediaKind;
          if (message.length < 13 ||
              message.length > 4 * 1024 * 1024 ||
              (!connection.epochMedia && wireEpoch != 0) ||
              (cursorRecord
                  ? message[1] != 0
                  : (message[0] == 2
                        ? message[1] != 0
                        : message[1] & ~1 != 0)) ||
              (!cursorRecord && message[0] != 1 && message[0] != 2)) {
            throw const FormatException();
          }
          if (connection.epochMedia &&
              ((_resize != null && !_resize!.decoderStarted) ||
                  wireEpoch < _epoch)) {
            continue;
          }
          if (wireEpoch != _epoch || textureId == null) {
            throw const FormatException();
          }
          if (cursorRecord) {
            // Not video: no key-frame, stall, arrival or latency accounting.
            final bytes = message is Uint8List
                ? message
                : Uint8List.fromList(message);
            final record = Uint8List.sublistView(bytes, 12);
            if (!validCursorRecord(record)) throw const FormatException();
            receivedBytes += message.length;
            // The host starts after the epoch's first key frame. Records are
            // here before it where the broker sends them again after a lost
            // connection, or where the key frame takes the other path (UDP).
            if (_awaitingKeyFrame) {
              _keepEarlyCursor(wireEpoch, record);
              continue;
            }
            if (_composeHeld != null) {
              _holdCursor(wireEpoch, record, _packetPts(bytes));
              continue;
            }
            // cursor-echo-v1: an echoed position (a state with a position
            // that keeps the accepted visibility) is handed on without
            // waiting, so a few hundred a second never hold the video behind
            // them; the platform channel keeps their order with every other
            // record.
            if (_cursorEchoing &&
                record[0] == cursorStateRecord &&
                record[1] & 2 != 0 &&
                _cursorStateReady &&
                _cursorStateTexture == textureId &&
                (record[1] & 1 == 0) == _cursorHidden) {
              unawaited(
                _presentCursor(wireEpoch, record).catchError((Object _) {}),
              );
              continue;
            }
            await _presentCursor(wireEpoch, record);
            continue;
          }
          if (adaptiveBitrate) _noteArrival(message, wireEpoch, arrivedUs);
          if (message[0] == 1) _noteVideoArrival(arrivedUs);
          if (_awaitingKeyFrame) {
            if (message[0] == 2) {
              receivedBytes += message.length;
              _lastMediaUs = _clock.elapsedMicroseconds;
              continue;
            }
            if (message[0] != 1 || (message[1] & 1) == 0) {
              continue;
            }
            _keyFrameHere();
            connectTiming.mark('keyFrame', arrivedUs);
          }
          _lastMediaUs = _clock.elapsedMicroseconds;
          if (message[0] == 1) _lastVideoUs = _lastMediaUs;
          receivedBytes += message.length;
          if (message[0] == 2 && !connection.options.audio) continue;
          final packet = message is Uint8List
              ? message
              : Uint8List.fromList(message);
          // Epoch belongs to the relay envelope. The native codec continues to
          // receive its stable reserved-zero media-v1 input contract.
          if (connection.epochMedia) {
            packet[2] = 0;
            packet[3] = 0;
          }
          // input-latency-v1: the packet the host tagged is pushed with a
          // frame watch; every packet keeps its order and its single push.
          final latency = _latency;
          final media = _media;
          final pts = latency != null && packet[0] == 1
              ? _packetPts(packet)
              : 0;
          if (latency != null &&
              media is InputFrameWatchMedia &&
              packet[0] == 1 &&
              latency.watch(
                pts,
                _clock.elapsedMicroseconds,
                bytes: packet.length,
              )) {
            await _pushMedia(
              () => (media as InputFrameWatchMedia).pushWatched(packet),
            );
            latency.pushed(pts, _clock.elapsedMicroseconds);
          } else {
            await _pushMedia(() => _media.push(packet));
          }
          if (_composeHeld != null && packet[0] == 1) {
            _composeVideo(_packetPts(packet));
          }
          if (_initialFramePending) unawaited(_poll(readinessOnly: true));
          _scheduleViewportFrameCheck();
        } else {
          throw const FormatException();
        }
      }
      if (!_closed) {
        // Only a close the relay sent refuses the transport: its frame always
        // brings a reason ('' when none). A socket failure or a frame Dart
        // could not read ends with Dart's own 1002/1007 and no reason; that
        // is a lost connection, not the relay's refusal.
        final socket = _socket;
        _transportRetryBlocked =
            socket?.closeReason != null &&
            !SessionFailure.transientCloseCode(socket?.closeCode);
        final reason = SessionFailure.transportCloseReason(
          _socket?.closeReason,
        );
        final failure = reason == null
            ? SessionFailure('relay_closed', l10n.disconnectedReconnect)
            : SessionFailure.ended(reason);
        diagnosticCode = relayEndCode(reason, failure.code);
        endedByHostLoss = failure.code == 'host_disconnected';
        takenByOther = failure.code == 'taken_over';
        canRetry = failure.canRetry;
        error = status = failure.message;
        await close(notifyHost: false);
      }
    } catch (failure) {
      if (_closed) return;
      diagnosticCode = failure is PlatformException
          ? failure.code
          : failure is FormatException
          ? 'invalid_stream_message'
          : failure is WebSocketException
          ? 'websocket_handshake_or_transport'
          : _cutByNetwork(failure)
          ? 'network_error'
          : failure is TimeoutException
          ? 'media_timeout'
          : failure.runtimeType.toString();
      // The fixed code reaches the diagnostics as it is (a native code outside
      // the fixed list is recorded as media_platform_error), with the native
      // engine's own error number when it reports one.
      if (failure is PlatformException) {
        if (!diagnosticCodes.contains(diagnosticCode)) {
          diagnosticCode = 'media_platform_error';
        }
        try {
          final native = await _media.stats().timeout(
            const Duration(seconds: 2),
          );
          if (native['error'] is int) _failureError = native['error'] as int;
        } catch (_) {}
      }
      if (!_closed) await _fail(l10n.disconnectedReconnect);
    }
  }

  /// The session socket's messages in order. session-resume-v1: when the socket
  /// is lost (or abandoned after [resumeSilenceUs] of silence) it is replaced
  /// within the broker's grace window and the messages continue; otherwise the
  /// stream ends exactly as it did without resume.
  Stream<dynamic> _resumableInbox() async* {
    while (true) {
      final abandon = _abandonSocket = Completer<void>();
      Object? lost;
      try {
        await for (final message in relayInbox(
          _socket!,
          answer: _answerAtArrival,
          media: _audioAtArrival,
          probe: _inboxProbe = _observabilityEnabled
              ? RelayInboxProbe(() => _clock.elapsedMicroseconds)
              : null,
          until: abandon.future,
        )) {
          _lastArrivalUs = _clock.elapsedMicroseconds;
          _silenceResumed = false;
          _resumeDeadlineUs = null;
          yield message;
        }
      } on WebSocketException catch (error) {
        lost = error;
      } on SocketException catch (error) {
        lost = error;
      } on HttpException catch (error) {
        lost = error;
      }
      if (_closed ||
          !await _resumeTransport(
            abandoned: abandon.isCompleted,
            failed: lost != null,
          )) {
        if (lost != null) throw lost;
        return;
      }
    }
  }

  /// session-resume-v1: dials the session again with the broker's single-use
  /// token. True: [_socket] is the new socket and the stream goes on (the
  /// broker restarts the picture at an IDR). False: the session ends as before;
  /// a socket the broker closed on purpose (with a reason) is never resumed.
  Future<bool> _resumeTransport({
    required bool abandoned,
    required bool failed,
  }) async {
    final token = _resumeToken, old = _socket;
    if (!_resumeEligible ||
        token == null ||
        (!abandoned && !failed && (old?.closeReason ?? '').isNotEmpty)) {
      return false;
    }
    _resumingTransport = true;
    _ping = null;
    notifyListeners();
    // The last new socket was lost before it brought anything: not at once
    // again, and within the window that began then.
    final unheard = _resumeDeadlineUs != null;
    final windowUs = connection.resumeGraceMs * 1000;
    final deadline = _resumeDeadlineUs ??=
        _clock.elapsedMicroseconds + windowUs;
    final silentSince = _lastArrivalUs;
    Future<void> pause() => Future<void>.delayed(
      resumeDialPause(
        Duration(
          microseconds: _clock.elapsedMicroseconds - (deadline - windowUs),
        ),
      ),
    );
    var replaced = false;
    var dials = 0;
    ConnectRaceResult? connected;
    try {
      if (unheard) await pause();
      while (!_closed && _clock.elapsedMicroseconds < deadline) {
        try {
          dials++;
          final socket =
              await (_resumeDialer?.call(
                    connection.webSocketUrl,
                    _token,
                    token,
                  ) ??
                  _dialResume(
                    connection.webSocketUrl,
                    _token,
                    token,
                    _resumeRetry ? resumeAnswerWithin : null,
                    (result) => connected = result,
                  ));
          if (_closed) {
            unawaited(socket.close());
            return false;
          }
          socket.pingInterval = const Duration(seconds: 10);
          _socket = socket;
          // The broker already replaced the old socket; closing it is local.
          if (old != null) unawaited(old.close().catchError((Object _) {}));
          _resumeTally.resumed(
            gapMs: (_clock.elapsedMicroseconds - silentSince) ~/ 1000,
            dials: dials,
            connected: connected,
          );
          _resumeClocks();
          replaced = true;
          _transportResumes++;
          return true;
        } catch (error) {
          // The broker answered (spent token, ended session): never again.
          if (resumeRefused(error)) return false;
          // No network yet: try again within the window.
        }
        await pause();
      }
      return false;
    } finally {
      _resumingTransport = false;
      if (!_closed) {
        if (replaced) {
          _channelsAfterResume();
          _backgroundAfterResume();
          _cursorAfterResume();
          _displayScaleAfterResume();
          _resyncGamepads();
        }
        notifyListeners();
      }
    }
  }

  /// The silence before a resume is not a stall of the stream.
  void _resumeClocks() {
    final now = _clock.elapsedMicroseconds;
    _lastMediaUs = _lastVideoUs = _lastDecodedUs = _lastArrivalUs = now;
    _ping = null;
    // Every output restarts at its own IDR (tracks-resume-v1).
    _tracks?.resumed(now);
  }

  /// Called by the receive inbox for each text message the moment it arrives
  /// (relay_inbox.dart): the answers that need no order with the media. They
  /// are timed on arrival, not when the reader gets to them behind the media
  /// pushes. Anything else (or anything malformed) takes the ordered path.
  bool _answerAtArrival(String message) {
    _lastArrivalUs = _clock.elapsedMicroseconds;
    _silenceResumed = false;
    if (_closed || message.length > 1024) return false;
    final pong = message.startsWith('{"type":"pong"');
    if (!pong && !message.startsWith('{"type":"input.ack"')) return false;
    final Object? event;
    try {
      event = jsonDecode(message);
    } catch (_) {
      return false;
    }
    if (event is! Map<String, dynamic>) return false;
    if (pong) {
      if (_ping != null && event['id'] == _ping) {
        rttMs = (_clock.elapsedMicroseconds - _pingUs) / 1000;
        _ping = null;
        notifyListeners();
      }
    } else if (event['sessionId'] == connection.sessionId) {
      _latency?.acknowledged(event, _clock.elapsedMicroseconds);
    }
    return true;
  }

  /// An audio packet at its arrival, while the reader may still wait for
  /// video room in the decoder (relayInbox): taken only when the reader would
  /// play it as it stands (same epoch, a decoder with its key frame, single
  /// output), with the same accounting. Audio is never a reason to end a
  /// session: a push that fails here (its engine was replaced meanwhile)
  /// drops that packet.
  bool _audioAtArrival(List<int> message) {
    if (_closed ||
        _tracks != null ||
        message.length < 13 ||
        message.length > 4 * 1024 * 1024 ||
        message[0] != 2 ||
        message[1] != 0 ||
        textureId == null ||
        _awaitingKeyFrame) {
      return false;
    }
    final wireEpoch = message[2] | (message[3] << 8);
    if (connection.epochMedia
        ? wireEpoch != _epoch || (_resize != null && !_resize!.decoderStarted)
        : wireEpoch != 0) {
      return false;
    }
    final arrivedUs = _clock.elapsedMicroseconds;
    // session-resume-v1: consumed here, it never reaches _resumableInbox.
    _lastArrivalUs = arrivedUs;
    _silenceResumed = false;
    if (adaptiveBitrate) _noteArrival(message, wireEpoch, arrivedUs);
    _lastMediaUs = arrivedUs;
    receivedBytes += message.length;
    if (!connection.options.audio) return true;
    final packet = message is Uint8List ? message : Uint8List.fromList(message);
    if (connection.epochMedia) {
      packet[2] = 0;
      packet[3] = 0;
    }
    _media.push(packet).then((_) {}, onError: (Object _) {});
    return true;
  }

  /// The native decode queue is bounded. Packets that waited in the network
  /// during a short stall arrive together, faster than they decode; the
  /// engine then answers `media_queue_full`. That is backpressure, not a
  /// failure (it used to end the stream as `media_backpressure`): wait for
  /// room and offer the same packet again. Awaiting here also pauses this
  /// socket reader, so the relay connection applies TCP flow control. Only a
  /// queue that stays full for [mediaQueueWait] ends the stream.
  Future<void> _pushMedia(Future<void> Function() push) async {
    Stopwatch? waiting;
    var delayMs = 1;
    while (true) {
      try {
        await push().timeout(const Duration(seconds: 5));
        return;
      } on PlatformException catch (error) {
        if (error.code != 'media_queue_full' || _closed) rethrow;
        if (waiting == null) {
          waiting = Stopwatch()..start();
          _mediaWaits++;
        }
        if (waiting.elapsed >= mediaQueueWait) {
          throw PlatformException(code: 'media_backpressure');
        }
        await Future<void>.delayed(Duration(milliseconds: delayMs));
        if (delayMs < 8) delayMs *= 2;
      }
    }
  }

  Future<void> _control(Map<String, dynamic> event) async {
    if (_observabilityEnabled &&
        connection.observability &&
        !resizing &&
        event['sessionId'] == connection.sessionId &&
        ((event['type'] == 'stream.stats' &&
                _tracks == null &&
                event['epoch'] == _epoch) ||
            (event['type'] == 'stream.tracks.stats' &&
                _tracks != null &&
                event['topologyEpoch'] == _tracks.topology))) {
      _hostObservation = parseHostObservation(event['observability']);
      _hostObservationAtUs = _clock.elapsedMicroseconds;
      _hostObservationEpoch = _tracks?.topology ?? _epoch;
      if (_tracks != null && event['tracks'] is List) {
        _trackHostObservation.clear();
        for (final raw in event['tracks'] as List) {
          final value = parseOutputObservation(raw);
          if (_tracks.tracks.any(
            (t) => t.id == value['id'] && t.epoch == value['epoch'],
          )) {
            _trackHostObservation[value['id'] as String] = value;
          }
        }
      }
    }
    switch (event['type']) {
      case 'stream.tracks.info':
        final outputs = _tracks;
        if (outputs == null) {
          throw const FormatException('Unnegotiated independent outputs.');
        }
        if (_initialPreparationDeadlineUs != null &&
            _clock.elapsedMicroseconds > _initialPreparationDeadlineUs!) {
          diagnosticCode = 'initial_track_viewport_timeout';
          await _fail(l10n.virtualDisplayTookTooLong);
          return;
        }
        final waitingOutput = _outputChange;
        if (waitingOutput != null &&
            _clock.elapsedMicroseconds > waitingOutput.deadlineUs) {
          diagnosticCode = 'track_resize_timeout';
          endedByDisplayChange = true;
          await _fail(l10n.couldntConfirmVirtualDisplayChange);
          return;
        }
        final restored = outputs.restoreReason;
        if (!outputs.configure(event)) return;
        _closeTrackUdp();
        // The decoder budget starts at metadata receipt, not after a slow
        // native start. Metadata cannot renew an expired hardware deadline.
        final outputMetadataAt = _clock.elapsedMicroseconds;
        connectTiming.mark('info', outputMetadataAt);
        if (waitingOutput != null) {
          waitingOutput.deadlineUs = outputMetadataAt + 15000000;
        }
        _mediaRevision++;
        _trackDecoderStarting = true;
        _videoConfiguration(
          outputs.primary.width,
          outputs.primary.height,
          outputs.fps,
        );
        final textures = await _startedMedia(
          (_media as RemoteTrackMedia).startTracks(outputs.nativeConfiguration),
        );
        if (_closed) {
          try {
            await _media.stop().timeout(const Duration(seconds: 2));
          } catch (_) {}
          return;
        }
        outputs.bindTextures(textures, _clock.elapsedMicroseconds);
        connectTiming.mark('decoder', _clock.elapsedMicroseconds);
        _initialPreparationDeadlineUs = null;
        _trackDecoderStarting = false;
        final outputChange = _outputChange;
        if (outputChange != null) {
          outputChange.restored = restored != null;
          outputChange.metadataReady = true;
        }
        final primary = outputs.primary;
        textureId = textures[primary.id];
        width = sourceWidth = primary.width;
        height = sourceHeight = primary.height;
        appliedFps = outputs.fps;
        appliedBitrate = outputs.tracks.fold<int>(
          0,
          (sum, t) => sum + t.bitrate,
        );
        _lastMediaUs = _lastVideoUs = _lastDecodedUs = _lastStatsUs =
            _clock.elapsedMicroseconds;
        _lastStatsBytes = receivedBytes;
        audioStatus = outputs.audio ? l10n.waiting2 : l10n.off;
        status = l10n.preparingRemoteScreen;
        notifyListeners();
      case 'stream.tracks.resizing':
        final outputs = _tracks;
        if (outputs == null || !connection.profileTracks) {
          throw const FormatException('Unnegotiated output resize.');
        }
        if (outputs.acceptResizing(event, _clock.elapsedMicroseconds)) {
          _closeTrackUdp();
          status = l10n.resizingVirtualDisplay;
          notifyListeners();
        }
      case 'stream.tracks.resize.restored':
        final outputs = _tracks;
        if (outputs == null || !connection.profileTracks) {
          throw const FormatException('Unnegotiated output restore.');
        }
        if (outputs.acceptRestored(event, _clock.elapsedMicroseconds)) {
          status = l10n.restoringPreviousScreenSize;
          notifyListeners();
        }
      case 'stream.tracks.resize.failed':
        final outputChange = _outputChange;
        if (outputChange == null ||
            event['requestId'] != outputChange.requestId) {
          return;
        }
        if (event['unchanged'] == true && _tracks!.rejectUnchanged(event)) {
          _outputChange = null;
          resizeError =
              resolutionFailureMessage(event['reason'], unchanged: true) ??
              keptSizeMessage;
          if (!outputChange.done.isCompleted) outputChange.done.complete(false);
          status = l10n.connected;
          _clipboardAfterResize();
          notifyListeners();
        } else {
          diagnosticCode = 'track_resize_failed';
          endedByDisplayChange = true;
          await _fail(l10n.couldntResizeVirtualDisplayReconnect);
        }
      case 'stream.info':
        connectTiming.mark('info', _clock.elapsedMicroseconds);
        connectTiming.host(event['startStages']);
        if (_initialPreparationDeadlineUs != null &&
            _clock.elapsedMicroseconds > _initialPreparationDeadlineUs!) {
          diagnosticCode = 'initial_viewport_timeout';
          await _fail(l10n.couldntPrepareVirtualDisplayResolution);
          return;
        }
        if (_tracks != null) {
          throw const FormatException('Unexpected composite stream.');
        }
        final w = event['width'], h = event['height'];
        if (event['codec'] != 'h264' ||
            w is! int ||
            h is! int ||
            !encodedPictureSize(w, h, portrait: streamSize)) {
          throw const FormatException();
        }
        // audio-opus-v1: Opus only where this connection was granted it.
        final audioOpus = streamAudioOpus(
          event['audio'],
          granted: connection.audioOpus,
        );
        final infoEpoch = event['epoch'] ?? 0;
        if (infoEpoch is! int || infoEpoch < 0 || infoEpoch > 65535) {
          throw const FormatException();
        }
        final pending = _resize;
        if (infoEpoch == _epoch) _udp?.stream(_epoch);
        if (streamSize &&
            pending == null &&
            textureId != null &&
            infoEpoch == _epoch &&
            infoEpoch > 0 &&
            event['sessionId'] == connection.sessionId) {
          await _rescale(event, w, h);
          return;
        }
        if (connection.epochMedia &&
            (infoEpoch < _epoch ||
                (textureId != null && infoEpoch == _epoch))) {
          return;
        }
        if (pending == null &&
            textureId == null &&
            connection.initialViewport != null &&
            !connection.initialViewport!.matchesInfo(
              event,
              connection.options.maxWidth,
              connection.options.maxHeight,
            )) {
          diagnosticCode = 'initial_viewport_mismatch';
          await _fail(l10n.virtualDisplayOpenedDifferentResolution);
          return;
        }
        if (pending != null) {
          if (event['sessionId'] != connection.sessionId ||
              event['requestId'] != pending.requestId ||
              event['resizeId'] != pending.resizeId ||
              infoEpoch != pending.epoch) {
            return;
          }
          final geometryMatches = connection.viewportEncoderLimits
              ? w >= 16 &&
                    h >= 16 &&
                    w <= pending.width &&
                    h <= pending.height &&
                    w <=
                        (pending.decoderLimits?.maxWidth ??
                            (connection.streamSizeV2
                                ? _activeDecoderLimits!.maxWidth
                                : connection.options.maxWidth)) &&
                    h <=
                        (pending.decoderLimits?.maxHeight ??
                            (connection.streamSizeV2
                                ? _activeDecoderLimits!.maxHeight
                                : connection.options.maxHeight)) &&
                    event['sourceWidth'] == pending.width &&
                    event['sourceHeight'] == pending.height
              : w == pending.width &&
                    h == pending.height &&
                    event['sourceWidth'] == w &&
                    event['sourceHeight'] == h;
          if (!geometryMatches ||
              event['fpsTarget'] != connection.options.fps) {
            throw const FormatException('Resize geometry mismatch.');
          }
        } else if (textureId != null ||
            infoEpoch != (connection.initialViewport != null ? 1 : _epoch)) {
          throw const FormatException('Unexpected stream initialization.');
        }
        final nextLimits = pending?.decoderLimits ?? _activeDecoderLimits;
        if (nextLimits != null &&
            !nextLimits.fits(w, h, connection.options.fps)) {
          throw const FormatException('Decoder size mismatch.');
        }
        if (pending?.decoderLimits != null) {
          _activeDecoderLimits = pending!.decoderLimits;
        }
        if (pending != null) {
          pending.infoUs = _clock.elapsedMicroseconds;
          pending.hostStages = hostResizeStages(event['resizeStages']);
        }
        width = w;
        height = h;
        sourceWidth = (event['sourceWidth'] as num?)?.toInt();
        sourceHeight = (event['sourceHeight'] as num?)?.toInt();
        appliedFps = (event['fpsTarget'] as num?)?.toInt();
        appliedBitrate = (event['bitrate'] as num?)?.toInt();
        final backend = event['captureBackend'];
        captureBackend = ['wgc-warp', 'wgc-d3d11', 'gdi'].contains(backend)
            ? backend as String
            : null;
        _pictureChanging = false;
        _readEncodeScale(event);
        hostTelemetry = null;
        _hostTelemetryUs = null;
        capturedFps = encodedFps = decodedFps = receivedMbps = textureFps =
            null;
        clientDecodeMs = clientDecodeMaxMs = clientQueueMs = null;
        gpuConvertMs = gpuWaitMs = publishDelayMs = null;
        clientQueuePackets = skippedDecodedFrames = null;
        textureWaitMs = textureUploadMs = null;
        textureQueuedFrames = skippedFramesTick = null;
        showTick = null;
        showReading = null;
        _showCounters.reset();
        _lastTextures = _lastDecodeCalls = 0;
        _lastDecodeTotalMs = _lastDecodeBusyMs = 0;
        _lastGpuConvertMs = _lastGpuWaitMs = _lastPublishDelayMs = 0;
        _lastPublishDelayFrames = 0;
        _lastUploads = _lastQueued = _lastSkipped = 0;
        _stallWatch.restart();
        _lastWaitTotalMs = _lastUploadTotalMs = 0;
        _lastAudioDropped = 0;
        _audioStats.reset();
        _mediaRevision++;
        _latency?.resetFrames();
        _discardPointerInput?.call();
        if (!connection.options.audio) {
          audioStatus = l10n.off;
        } else if (event['audio'] is Map) {
          // Windows may have no playback device as the stream begins. The Host
          // brings a speaker then (1.1.123), or there is nothing to send.
          _soundDevice.told(
            (event['audio'] as Map)['available'] != false,
            _clock.elapsedMicroseconds,
          );
          if (remoteAudioMissing) audioStatus = remoteAudioMissingStatus;
        }
        _videoConfiguration(
          sourceWidth ?? w,
          sourceHeight ?? h,
          appliedFps ?? connection.options.fps,
        );
        if (infoEpoch != _epoch) _udp?.stream(infoEpoch);
        final media = _media;
        _streamAudioOpus = audioOpus;
        if (media case final AudioFormatMedia player) {
          player.audioOpus = audioOpus;
        }
        final texture = await _startedMedia(
          pending?.heldTexture != null && media is HeldPictureMedia
              ? (media as HeldPictureMedia).startHolding(w, h)
              : media.start(w, h),
        );
        pending?.decoderUs = _clock.elapsedMicroseconds;
        if (_closed) {
          try {
            await _media.stop().timeout(const Duration(seconds: 2));
          } catch (_) {}
          return;
        }
        textureId = texture;
        connectTiming.mark('decoder', _clock.elapsedMicroseconds);
        _initialPreparationDeadlineUs = null;
        _epoch = infoEpoch;
        _awaitingKeyFrame = true;
        _cursorEarly.clear();
        _lastFrames = 0;
        _lastMediaUs = _clock.elapsedMicroseconds;
        _lastVideoUs = _lastDecodedUs = _lastMediaUs;
        if (pending != null) {
          // An accepted geometry and a registered texture are not a frame.
          // Feed this epoch while keeping input and further resize requests
          // paused until the fresh decoder has published actual RGBA output.
          pending.decoderStarted = true;
          pending.deadlineUs = _lastMediaUs + 15000000;
          status = l10n.preparingScreenNewResolution;
        } else {
          _initialFrameDeadlineUs = _lastMediaUs + 15000000;
          status = l10n.preparingFirstFrame;
        }
        _lastStatsUs = _clock.elapsedMicroseconds;
        _lastStatsBytes = receivedBytes;
        notifyListeners();
      case 'stream.resizing':
        if (_tracks != null) {
          throw const FormatException('Unexpected composite resize.');
        }
        final pending = _resize;
        if (!connection.epochMedia ||
            pending == null ||
            event['requestId'] != pending.requestId) {
          return;
        }
        final epoch = event['epoch'],
            resizeId = event['resizeId'],
            timeout = event['timeoutMs'] ?? 15000;
        if (epoch is! int ||
            epoch <= _epoch ||
            epoch > 65535 ||
            resizeId is! String ||
            !RegExp(r'^[a-zA-Z0-9-]{1,80}$').hasMatch(resizeId) ||
            event['width'] != pending.width ||
            event['height'] != pending.height ||
            timeout is! int ||
            timeout < 1 ||
            timeout > 90000 ||
            event['monitor'] != connection.options.monitor ||
            event['fps'] != connection.options.fps) {
          throw const FormatException('Invalid resize acknowledgement.');
        }
        if (pending.resizeId != null) return;
        pending.resizeId = resizeId;
        pending.epoch = epoch;
        pending.ackUs = _clock.elapsedMicroseconds;
        pending.deadlineUs = _clock.elapsedMicroseconds + timeout * 1000;
        _mediaRevision++;
        _latency?.resetFrames();
        await capture(false);
        final media = _media;
        if (media is HeldPictureMedia &&
            (media as HeldPictureMedia).holdsPicture &&
            textureId != null &&
            !_closed) {
          // The previous picture stays, scaled to the window, until the new
          // size's first frame; its engine receives nothing meanwhile.
          _holdPicture(pending);
        } else {
          if (media case final KeptSoundMedia player) {
            await player.stopPicture();
          } else {
            await media.stop();
          }
          textureId = null;
        }
        status = l10n.changingRemoteScreenResolution;
        notifyListeners();
      case 'stream.resize.failed':
        final pending = _resize;
        if (pending == null || event['requestId'] != pending.requestId) return;
        resizeError = event['unchanged'] == true && pending.resizeId == null
            ? lockHolds
                  ? null
                  : resolutionFailureMessage(event['reason'], unchanged: true) ??
                        keptSizeMessage
            : keptSizeMessage;
        _resize = null;
        if (!pending.done.isCompleted) pending.done.complete(false);
        if (event['unchanged'] != true || pending.resizeId != null) {
          // The relay's fixed reason: without it an SDK resize failure is
          // recorded only as unknown_failure.
          final reason = event['reason'];
          diagnosticCode = reason is String && diagnosticCodes.contains(reason)
              ? reason
              : 'resize_failed';
          // A dispatched change that failed ends the relay session.
          endedByDisplayChange = true;
          await _fail(l10n.couldntResizeRemoteScreenSo);
          return;
        }
        status = l10n.connected;
        _clipboardAfterResize();
        notifyListeners();
      case 'stream.tracks.stats':
        // tracks-v1: the Host's capture/encode rates per output (statistics
        // and diagnostics used to show none for 모든 모니터 사용). Summed like
        // the decoded rate; the lowest output kept apart.
        final outputs = _tracks;
        if (outputs == null ||
            resizing ||
            event['sessionId'] != connection.sessionId ||
            event['topologyEpoch'] != outputs.topology) {
          return;
        }
        final telemetry = HostStreamTelemetry.parseTracks(event);
        if (telemetry == null) return;
        hostTelemetry = telemetry;
        _hostTelemetryUs = _clock.elapsedMicroseconds;
        capturedFps = telemetry.capturedFps;
        encodedFps = telemetry.encodedFps;
        notifyListeners();
      case 'stream.stats':
        if (resizing ||
            (event['sessionId'] != null &&
                event['sessionId'] != connection.sessionId) ||
            (event['epoch'] != null && event['epoch'] != _epoch) ||
            (connection.epochMedia &&
                event['pipeline'] != null &&
                (event['epoch'] != _epoch ||
                    event['sessionId'] != connection.sessionId))) {
          return;
        }
        final telemetry = HostStreamTelemetry.parse(event);
        if (telemetry == null) return;
        hostTelemetry = telemetry;
        _audioStats.host(event, nowUs: _clock.elapsedMicroseconds);
        if (connection.options.audio) {
          _soundDevice.told(event['soundDevice'], _clock.elapsedMicroseconds);
        }
        _stallWatch.host(event, _clock.elapsedMicroseconds);
        _hostLoop.add(HostLoopTally.reading(event));
        final hostRtt = telemetry.relayHostRttMaxMs;
        if (hostRtt != null && hostRtt > (_hostRttMaxMs ?? -1)) {
          _hostRttMaxMs = hostRtt;
        }
        final fpsTarget = event['fpsTarget'];
        hostFpsTarget = fpsTarget is int && fpsTarget > 0 && fpsTarget <= 240
            ? fpsTarget
            : null;
        if (_observabilityEnabled) {
          _lastEncoderFacts
            ..clear()
            ..addAll({
              'encoderBackend':
                  telemetry.encoder?.backend ?? telemetry.legacyEncoder,
              'encoderGpuFallbackCode': telemetry.encoder?.gpuFallbackCode,
              'encoderSoftwareFallbackCode':
                  telemetry.encoder?.softwareFallbackCode,
              'encoderObservedAtMs': _clock.elapsedMicroseconds ~/ 1000,
              'encoderObservedEpoch': _epoch,
            });
        }
        _readEncodeScale(event);
        _hostTelemetryUs = _clock.elapsedMicroseconds;
        capturedFps = telemetry.capturedFps;
        encodedFps = telemetry.encodedFps;
        // ToTBSeamless lossless tiles: how much of the picture
        // is currently pixel-exact and what the tiles cost.
        final lossless = event['lossless'];
        if (lossless is Map && lossless['protocol'] == 'tiles-v1') {
          final tiles = lossless['presentTiles'], kbps = lossless['kbps'];
          final moves = lossless['moves'];
          losslessMoves = moves is int && moves >= 0 ? moves : null;
          losslessTiles = tiles is int && tiles >= 0 ? tiles : null;
          losslessKbps = kbps is num && kbps.isFinite && kbps >= 0
              ? kbps.toDouble()
              : null;
        } else {
          losslessTiles = losslessKbps = null;
          losslessMoves = null;
        }
        notifyListeners();
      case 'pong':
        if (_ping != null && event['id'] == _ping) {
          rttMs = (_clock.elapsedMicroseconds - _pingUs) / 1000;
          _ping = null;
          notifyListeners();
        }
      // input-latency-v1 (only relayed for a granted connection; otherwise ignored).
      case 'input.ack':
        if (event['sessionId'] == connection.sessionId) {
          _latency?.acknowledged(event, _clock.elapsedMicroseconds);
        }
      case 'input.frame':
        if (event['sessionId'] == connection.sessionId &&
            event['epoch'] == _epoch &&
            !resizing &&
            textureId != null) {
          _latency?.tagged(event, _clock.elapsedMicroseconds);
        }
      // gamepad-v1 (only relayed for a granted connection).
      case 'gamepad.rumble':
        if (!gamepad) return;
        final rumble = GamepadRumble.parse(event);
        if (rumble == null) throw const FormatException();
        _gamepadTally.rumble();
        if (!_gamepadRumble.isClosed) _gamepadRumble.add(rumble);
      // pointer-hold-v1 (only relayed for a granted connection).
      case 'pointer.held':
        if (!pointerHold) return;
        final standing = PointerStanding.parse(event);
        if (standing == null) throw const FormatException();
        if (_pointerHolding) onPointerStanding?.call(standing);
      // edge-grab-v1 (only relayed for a granted connection).
      case 'edge.line':
        if (!edgeGrab) return;
        final line = RemoteEdgeLine.parse(event);
        if (line == null) throw const FormatException();
        onEdgeLine?.call(line);
      // lock-stream-v1 (only relayed for a granted connection). May come before
      // the stream's first metadata.
      case 'stream.lock':
        final lock = WindowsLock.parse(event['state']);
        if (connection.lockStream &&
            event['sessionId'] == connection.sessionId &&
            lock != null) {
          _lockSaid(lock);
        }
      // caret-v1 (only relayed for a granted connection).
      case 'caret':
        if (!caretSupported || event['sessionId'] != connection.sessionId) {
          return;
        }
        final caret = RemoteCaret.parse(event);
        if (caret == null) throw const FormatException();
        if (_caretWatching) {
          caretUpdates.value = caret.stamped(_clock.elapsed);
        }
      // display-scale-v1 (only relayed for a granted connection).
      case 'display.scale.applied':
        if (!displayScaleSupported ||
            event['sessionId'] != connection.sessionId) {
          return;
        }
        final applied = DisplayScaleApplied.parse(
          event,
          outputs: _tracks != null,
        );
        if (applied == null) throw const FormatException();
        displayScaleApplied = applied;
        notifyListeners();
      case 'session.ended':
        final failure = SessionFailure.ended(event['reason']);
        diagnosticCode = relayEndCode(
          event['reason'],
          failure.code,
          event['detail'],
        );
        endedByHostLoss = failure.code == 'host_disconnected';
        takenByOther =
            failure.code == 'taken_over' &&
            !const {
              'same_account',
              'console_same_account',
            }.contains(event['detail']);
        canRetry = failure.canRetry;
        // Who took it, when the server says.
        status = failure.code == 'taken_over'
            ? takenOverMessage(event['detail'], event['by'])
            : failure.message;
        await close(notifyHost: false);
      case 'stream.unavailable':
        if (event['sessionId'] != connection.sessionId) {
          throw const FormatException();
        }
        final failure = SessionFailure.ended(event['reason']);
        diagnosticCode = relayEndCode(event['reason'], failure.code);
        canRetry = failure.canRetry;
        await _fail(failure.message);
      case 'udp.tracks.grant':
        _startTrackUdp(event);
      case 'udp.tracks.key':
        final scope = _udpScopes[event['track']];
        if (scope != null &&
            scope.matches(event) &&
            event['sessionId'] == connection.sessionId) {
          _udpTracks[scope.track]?.hostKey(
            event,
            hasKeyFrame: _tracks?.ready == true,
          );
        }
      case 'udp.tracks.peer':
        final scope = _udpScopes[event['track']];
        if (scope != null && scope.matches(event)) {
          _udpTracks[scope.track]?.peer(event);
        }
      case 'udp.grant':
        _startUdp(event);
      case 'udp.key':
        _udpHostKey(event);
      case 'udp.peer':
        _udp?.peer(event);
      // session-resume-v1 (only sent to a session that negotiated it): the
      // token for the next resume, and the Host leaving and coming back.
      case 'session.resume.token' || 'session.resumed':
        if (!connection.sessionResume ||
            event['sessionId'] != connection.sessionId) {
          return;
        }
        final next = resumeToken(event['token']);
        if (next != null) {
          _resumeToken = next;
          _resumeRetry = event['retry'] == true;
          _udpRebinds = event['udpRebindProtocol'] == udpRebindProtocol;
          // Heard on this socket: the earlier token is spent, and nothing
          // still on its way from a failed attempt can take the session.
          if (event['type'] == 'session.resumed' && _ping == null) {
            _sendPing(_clock.elapsedMicroseconds);
          }
        }
        // channel-resume-v1: granted with the first token, for the session.
        if (channelResumeGranted(event)) _channelResume = true;
        if (event['type'] == 'session.resumed' && _hostResuming) {
          _hostResuming = false;
          _resumeClocks();
          _channelsAfterResume();
          // The broker dropped what was sent while the Host was away.
          _backgroundAfterResume();
          _cursorAfterResume();
          _displayScaleAfterResume();
          _resyncGamepads();
          notifyListeners();
        }
      case 'session.resuming':
        if (!connection.sessionResume ||
            event['sessionId'] != connection.sessionId) {
          return;
        }
        _hostResuming = true;
        // The broker ends the session if the Host does not return; this only
        // bounds a broker that never says so.
        _resumeBackstopUs = _clock.elapsedMicroseconds + 75000000;
        _ping = null;
        notifyListeners();
      // notice-v1: see [onBrokerNotices].
      case 'notices':
        onBrokerNotices?.call();
    }
  }

  /// udp-media-v1: a leg beside the stream, started and never awaited. A
  /// malformed grant, or one this session did not ask for, changes nothing. The
  /// Broker grants a leg once more after each resume (udp-rebind-v1): it goes on
  /// with that where the connection is now. One whose key never went out has
  /// nothing to go on with, and where the network before let no UDP through it
  /// is over: a new one asks from here. So does one for another leg
  /// (udp-again-v1): the Broker gives that while no key has reached it, and the
  /// relay does not know the leg before any more.
  void _startUdp(Map<String, dynamic> event) {
    if (!connection.udpMedia || _tracks != null || _closed) return;
    try {
      final grant = UdpGrant.parse(event);
      if (grant == null) return;
      final current = _udp;
      if (current != null && current.keyOffered && current.owns(grant)) {
        return current.rebind(grant);
      }
      current?.close();
      final udp = _udp = UdpMedia(
        grant,
        udpLegFactory?.call() ?? NativeUdpLeg(),
        sessionId: connection.sessionId,
        nowUs: () => _clock.elapsedMicroseconds,
        mediaAllowed: adaptiveBitrate && _media is UdpPathMedia,
        sendKey: (key) => _send({
          'type': 'udp.key',
          'protocol': udpMediaProtocol,
          'publicKey': base64.encode(key),
        }),
        sendLocal: (address, port) => _send({
          'type': 'udp.local',
          'protocol': udpDirectProtocol,
          'address': address,
          'port': port,
        }),
        sendReflexive: (address, port) => _send({
          'type': 'udp.local',
          'protocol': udpDirectProtocol,
          'candidateType': 'srflx',
          'address': address,
          'port': port,
        }),
        inputSequence: _directInputSequence,
        delivered: _udpDelivered,
        keyed: _keyFrameHere,
      );
      udp.start(_epoch);
    } catch (_) {}
  }

  UdpMedia? _inputLeg(Map<String, dynamic> event) {
    if (_tracks == null) return _udp;
    final id = event['track'];
    if (id is String) return _udpTracks[id];
    for (final scope in _udpScopes.values) {
      if (scope.primary) return _udpTracks[scope.track];
    }
    return null;
  }

  void _startTrackUdp(Map<String, dynamic> event) {
    final outputs = _tracks;
    if (_closed ||
        !connection.udpTracks ||
        outputs == null ||
        !outputs.ready ||
        outputs.preparing ||
        event['protocol'] != udpTracksProtocol ||
        event['sessionId'] != connection.sessionId ||
        event['topologyEpoch'] != outputs.topology) {
      return;
    }
    final generation = event['generation'], rows = event['tracks'];
    if (generation is! int ||
        generation <= _udpTrackGeneration ||
        generation > 0x7fffffff ||
        rows is! List ||
        rows.length != outputs.tracks.length) {
      return;
    }
    final parsed = <(UdpTrackScope, UdpGrant)>[];
    final seen = <String>{};
    for (final row in rows) {
      if (row is! Map<String, dynamic>) return;
      final track = outputs.tracks
          .where((t) => t.id == row['track'])
          .firstOrNull;
      final raw = row['grant'];
      if (track == null ||
          !seen.add(track.id) ||
          row['epoch'] != track.epoch ||
          track.epoch < 1 ||
          track.epoch > 65535 ||
          row['primary'] != track.primary ||
          row['bitrateTarget'] != track.bitrate ||
          raw is! Map<String, dynamic>) {
        return;
      }
      final grant = UdpGrant.parse(raw);
      if (grant == null || !grant.keys) return;
      parsed.add((
        UdpTrackScope(
          track.id,
          outputs.topology,
          track.epoch,
          generation,
          track.primary,
        ),
        grant,
      ));
    }
    _closeTrackUdp();
    _udpTrackGeneration = generation;
    for (final (scope, grant) in parsed) {
      _udpScopes[scope.track] = scope;
      void control(String type, String protocol, Map<String, Object> values) =>
          _send({
            'type': type,
            'protocol': protocol,
            'sessionId': connection.sessionId,
            ...scope.fields,
            ...values,
          });
      final leg = UdpMedia(
        grant,
        udpLegFactory?.call() ?? NativeUdpLeg(scope: scope),
        sessionId: connection.sessionId,
        nowUs: () => _clock.elapsedMicroseconds,
        mediaAllowed: _media is RemoteTrackMedia,
        inputSequence: _directInputSequence,
        sendKey: (key) => control('udp.tracks.key', udpMediaProtocol, {
          'publicKey': base64.encode(key),
        }),
        sendLocal: (address, port) => control(
          'udp.tracks.local',
          udpDirectProtocol,
          {'address': address, 'port': port},
        ),
        sendReflexive: (address, port) => control(
          'udp.tracks.local',
          udpDirectProtocol,
          {'address': address, 'port': port, 'candidateType': 'srflx'},
        ),
        delivered: (reading) => _trackUdpDelivered(scope, reading),
        keyed: () {},
      );
      _udpTracks[scope.track] = leg;
      leg.start(scope.epoch);
    }
  }

  void _trackUdpDelivered(UdpTrackScope scope, UdpLegReading reading) {
    if (_closed || !identical(_udpScopes[scope.track], scope)) return;
    final now = _clock.elapsedMicroseconds;
    final arrivals = reading.arrivals;
    // Only real video admission may renew this output's video watchdog.
    if (arrivals.isNotEmpty &&
        _tracks?.observeUdp(scope.track, scope.epoch, now) != true) {
      return;
    }
    final videoBytes = arrivals.fold<int>(0, (sum, frame) => sum + frame.$3);
    receivedBytes += videoBytes + reading.audioBytes;
    if (videoBytes + reading.audioBytes > 0) _lastMediaUs = now;
    if (arrivals.isEmpty) return;
    _lastVideoUs = now;
    _send({
      'type': 'udp.tracks.feedback',
      'protocol': udpTracksProtocol,
      'topologyEpoch': scope.topology,
      'generation': scope.generation,
      'tracks': [
        {
          'track': scope.track,
          'epoch': scope.epoch,
          'pts': arrivals.last.$1,
          'frames': arrivals.length.clamp(1, 240),
          'bytes': videoBytes.clamp(1, 64 * 1024 * 1024),
        },
      ],
    });
  }

  void _udpHostKey(Map<String, dynamic> event) {
    try {
      final hasKeyFrame = textureId != null && !_awaitingKeyFrame;
      if (_udp?.hostKey(event, hasKeyFrame: hasKeyFrame) != true) return;
      (_media as UdpPathMedia).udpPathRule = true;
    } catch (_) {}
  }

  void _closeTrackUdp() {
    for (final leg in _udpTracks.values) {
      leg.close();
    }
    _udpTracks.clear();
    _udpScopes.clear();
  }

  void _closeUdp() {
    _closeTrackUdp();
    _udp?.close();
    final media = _media;
    if (media is UdpPathMedia) (media as UdpPathMedia).udpPathRule = false;
  }

  /// What the leg gave the decoder since its last reading gets the accounting a
  /// WebSocket packet gets. Only delivered media counts: frames the path rule
  /// dropped must not keep a frozen picture past the video watchdog.
  void _udpDelivered(UdpLegReading reading) {
    if (_closed) return;
    final now = _clock.elapsedMicroseconds;
    if (reading.audioBytes > 0) {
      receivedBytes += reading.audioBytes;
      _lastMediaUs = now;
      if (adaptiveBitrate) _noteFeedback(_epoch, reading.audioBytes, null, now);
    }
    if (reading.arrivals.isEmpty) return;
    final latency = _latency;
    for (final (pts, arrivedUs, bytes) in reading.arrivals) {
      receivedBytes += bytes;
      if (adaptiveBitrate) _noteFeedback(_epoch, bytes, pts, arrivedUs);
      _noteVideoArrival(arrivedUs);
      _composeVideo(pts);
      if (latency != null && latency.watch(pts, arrivedUs, bytes: bytes)) {
        latency.pushed(pts, arrivedUs);
      }
    }
    _lastMediaUs = _lastVideoUs = now;
    if (_initialFramePending) unawaited(_poll(readinessOnly: true));
    _scheduleViewportFrameCheck();
  }

  Future<void> _poll({bool readinessOnly = false}) async {
    if (_polling || _closed) return;
    _polling = true;
    final revision = _mediaRevision;
    final observationEpoch = _androidObservation.epoch;
    try {
      final now = _clock.elapsedMicroseconds;
      if (!frameReady || resizing) _observeSnapshot(now);
      // session-resume-v1: while the socket or the Host comes back nothing is
      // a stall. A socket silent for resumeSilenceUs is replaced once (until
      // something arrives again); the broker keeps the stream meanwhile. It
      // says nothing while the Host is away.
      //
      // resume-retry-v1: a new socket brings the broker's answer in one round
      // trip, also while the Host is away. Silent, it lost it, and is
      // replaced for as long as the window lasts.
      final window = _resumeRetry ? _resumeDeadlineUs : null;
      final silentUs = now - _lastArrivalUs;
      final abandon = _abandonSocket;
      if (!_resumingTransport &&
          abandon != null &&
          !abandon.isCompleted &&
          _resumeEligible &&
          (window != null && now < window
              ? silentUs > resumeAnswerWithin.inMicroseconds
              : !_hostResuming &&
                    !_silenceResumed &&
                    silentUs > resumeSilenceUs)) {
        _silenceResumed = true;
        abandon.complete();
        return;
      }
      if (_resumingTransport || _hostResuming) {
        if (_hostResuming && now > _resumeBackstopUs) {
          diagnosticCode = 'host_timeout';
          await _fail(l10n.hostStoppedRespondingSoConnection);
        }
        return;
      }
      final preparing = _initialPreparationDeadlineUs;
      if (preparing != null && textureId == null) {
        if (now > preparing) {
          diagnosticCode = 'initial_viewport_timeout';
          await _fail(l10n.couldntPrepareVirtualDisplayResolution);
        }
        // A bounded hardware transaction precedes capture. WebSocket-level
        // liveness remains active; media/ping deadlines start after metadata.
        return;
      }
      if (_tracks == null &&
          _initialFramePending &&
          _resize == null &&
          _initialFrameDeadlineUs != null &&
          now > _initialFrameDeadlineUs!) {
        diagnosticCode = 'initial_frame_timeout';
        await _fail(l10n.didntReceiveFirstFrameReconnect);
        return;
      }
      final pending = _resize;
      final outputChange = _outputChange;
      if (outputChange != null && now > outputChange.deadlineUs) {
        diagnosticCode = 'track_resize_timeout';
        endedByDisplayChange = true;
        await _fail(l10n.couldntConfirmVirtualDisplayChange);
        return;
      }
      if (pending != null && now > pending.deadlineUs) {
        await _viewportTimedOut(pending);
        return;
      }
      if ((!resizing &&
              _androidObservation.stalled(
                now,
                _lastMediaUs,
                eligible: _androidObservationEligible,
              )) ||
          (_ping != null &&
              _androidObservation.stalled(
                now,
                _pingUs,
                eligible: _androidObservationEligible,
              ))) {
        diagnosticCode = 'host_timeout';
        await _fail(l10n.hostStoppedRespondingSoConnection);
        return;
      }
      if (!resizing &&
          _androidObservation.stalled(
            now,
            _lastVideoUs,
            eligible: _androidObservationEligible,
          )) {
        diagnosticCode = 'video_timeout';
        await _fail(l10n.screenStoppedArrivingSoConnection);
        return;
      }
      if (_tracks?.videoStalled(now) == true) {
        diagnosticCode = 'output_video_timeout';
        await _fail(l10n.oneMonitorsScreenStoppedArriving);
        return;
      }
      final tiles = _losslessTilesSession;
      // A tiles-capable session offers its opt-in with the first media rather
      // than waiting for the periodic ping. No ping while the remote display
      // changes: older Hosts read the opt-in it carries (or, for
      // independent outputs, the ping itself) inside their display-change
      // RPC wait and fail the change, which ends the stream as
      // display_change_failed during rapid window/fullscreen changes.
      // The relay socket keeps its own keep-alive meanwhile.
      if (_ping == null &&
          !resizing &&
          (!readinessOnly ||
              (tiles && !_losslessOffered && textureId != null))) {
        _losslessOffered = _losslessOffered || tiles;
        _sendPing(now);
      }
      if (_tracks?.preparing == true || _trackDecoderStarting) return;
      if (textureId != null) {
        final stats = await _media.stats().timeout(const Duration(seconds: 3));
        if (_closed ||
            !_androidObservation.current(observationEpoch) ||
            (_resize != null && !_resize!.decoderStarted) ||
            _tracks?.preparing == true ||
            _trackDecoderStarting ||
            revision != _mediaRevision) {
          return;
        }
        final statsAt = _clock.elapsedMicroseconds;
        final trackDeadline = _outputChange;
        if (trackDeadline != null && statsAt > trackDeadline.deadlineUs) {
          diagnosticCode = 'track_resize_timeout';
          endedByDisplayChange = true;
          await _fail(l10n.couldntConfirmVirtualDisplayChange);
          return;
        }
        if (_tracks == null &&
            _initialFramePending &&
            _resize == null &&
            _initialFrameDeadlineUs != null &&
            statsAt > _initialFrameDeadlineUs!) {
          diagnosticCode = 'initial_frame_timeout';
          await _fail(l10n.didntReceiveFirstFrameReconnect);
          return;
        }
        final frameDeadline = _resize;
        if (frameDeadline != null && statsAt > frameDeadline.deadlineUs) {
          await _viewportTimedOut(frameDeadline);
          return;
        }
        if ((stats['error'] as num? ?? 0) < 0) {
          diagnosticCode = 'decoder_failed';
          await _fail(l10n.couldntShowScreenSoConnection);
          return;
        }
        _noteLosslessPoisoned(stats['losslessPoisoned'] == true, statsAt);
        final restarts = stats['losslessRestarts'];
        losslessRestarts = restarts is int && restarts >= 0 ? restarts : null;
        final rebases = stats['losslessRebases'];
        losslessRebases = rebases is int && rebases >= 0 ? rebases : null;
        if (_tracks != null) {
          final acknowledgement = _tracks.acknowledge(stats, statsAt);
          if (acknowledgement != null) {
            _hasPresentedFrame = true;
            _send(acknowledgement);
            final change = _outputChange;
            if (change != null) {
              if (!change.metadataReady) {
                throw const FormatException(
                  'Output readiness before metadata.',
                );
              }
              _outputChange = null;
              resizeError = change.restored
                  ? l10n.couldntApplyRequestedSizeSo
                  : null;
              if (!change.done.isCompleted) {
                change.done.complete(!change.restored);
              }
            }
            status = l10n.connected;
            _startClipboard();
            _hasStreamed = true;
            ProductLog.instance.record(LogEvent.streamReady, {
              'ok': true,
              'width': width,
              'height': height,
              'audioFormat': ?audioFormat,
              ...connectTiming.ready(statsAt),
            });
          }
          if (_tracks.decoderStalled(statsAt)) {
            diagnosticCode = 'output_decoder_stalled';
            await _fail(l10n.oneMonitorsDisplayFrozeSo);
            return;
          }
        }
        final frames = (stats['decodedFrames'] as num).toInt();
        // stream-size-v1: the restarted decoder has its first picture.
        if (_pictureChanging && !_awaitingKeyFrame && frames > 0) {
          _pictureChanging = false;
        }
        if (_tracks == null &&
            _initialFramePending &&
            !_awaitingKeyFrame &&
            stats['decodedFrames'] is int &&
            frames > 0) {
          _initialFramePending = false;
          _initialFrameDeadlineUs = null;
          if (_resize == null) {
            _startClipboard();
            _streamReady(stats);
          }
          // A hide made before the socket opened was never sent; pads read
          // before the first picture were not taken (sendGamepad).
          _backgroundAfterResume();
          _resyncGamepads();
        }
        final framePending = _resize;
        if (framePending != null &&
            framePending.decoderStarted &&
            framePending.epoch == _epoch &&
            !_awaitingKeyFrame &&
            stats['decodedFrames'] is int &&
            frames > 0) {
          // RemoteEngine::Start owns a new frame store. published counts
          // complete decoded pixel buffers, independently of whether a
          // minimized Flutter window has consumed its texture yet.
          _resize = null;
          framePending.frameUs = statsAt;
          _releaseHeldPicture();
          if (!framePending.done.isCompleted) framePending.done.complete(true);
          _startClipboard();
          _streamReady(stats);
        }
        // input-latency-v1: every reading forwards its frame reports, the
        // short readiness reads too. An engine may report a frame only once
        // (Android hands them over), and a readiness check armed before the
        // first frame or a resize finished can still run after input resumed.
        _latency?.delivered(stats['inputFrames'], statsAt);
        if (readinessOnly) {
          notifyListeners();
          return;
        }
        if (frames > _lastFrames) _lastDecodedUs = statsAt;
        if (!resizing &&
            _androidObservation.stalled(
              statsAt,
              _lastDecodedUs,
              eligible: _androidObservationEligible,
            )) {
          diagnosticCode = 'decoder_stalled';
          await _fail(l10n.displayFrozeSoConnectionEnded);
          return;
        }
        final elapsed = statsAt - _lastStatsUs;
        decodedFps = elapsed > 0
            ? (frames - _lastFrames) * 1000000 / elapsed
            : null;
        decodedFpsLowest = _tracks != null && elapsed > 0
            ? _lowestOutputRate(stats['tracks'], elapsed)
            : null;
        receivedMbps = elapsed > 0
            ? (receivedBytes - _lastStatsBytes) * 8 / elapsed
            : null;
        final textures = stats['textureFrames'];
        textureFps = textures is int && textures >= _lastTextures && elapsed > 0
            ? (textures - _lastTextures) * 1000000 / elapsed
            : null;
        _samplePacing(stats, textures);
        _sampleShowing(stats, elapsed);
        _sampleBackpressure(stats);
        _sampleStalls(stats, statsAt);
        if (textures is int && textures >= 0) _lastTextures = textures;
        final calls = stats['decodeCalls'],
            total = metricNumber(stats['decodeTotalMs'], 1e12);
        // stream-size-v1: how much of this tick the decoder was busy and how
        // old the oldest waiting packet is, for the Host's scale controller.
        if (streamSize &&
            frameReady &&
            !resizing &&
            !_pictureChanging &&
            elapsed > 0) {
          // The time the decoder was at work: on Android with a frame inside
          // it, on Windows the decoding thread's whole time on pictures, with
          // the lossless tiles over them and every wait for the graphics card
          // (of two monitors the busier one's). The summed decode latency
          // leaves the last two out; it counts only for an engine that does
          // not report the other.
          final busyTotal = metricNumber(stats['decodeBusyMs'], 1e12);
          final report = decoderReport(
            decodeMs: busyTotal != null
                ? (busyTotal >= _lastDecodeBusyMs
                      ? busyTotal - _lastDecodeBusyMs
                      : null)
                : total != null && total >= _lastDecodeTotalMs
                ? total - _lastDecodeTotalMs
                : null,
            elapsedMs: elapsed / 1000,
            backlogMs: metricNumber(stats['queueOldestMs'], 60000),
          );
          final busy = report['busy'] as int;
          decoderBusy = busy >= 0 ? busy : null;
          _send(report);
        }
        clientDecodeMs =
            calls is int &&
                calls > _lastDecodeCalls &&
                total != null &&
                total >= _lastDecodeTotalMs
            ? (total - _lastDecodeTotalMs) / (calls - _lastDecodeCalls)
            : null;
        final converted = metricNumber(stats['gpuConvertTotalMs'], 1e12),
            waited = metricNumber(stats['gpuWaitTotalMs'], 1e12);
        final decodedNow = calls is int && calls > _lastDecodeCalls
            ? calls - _lastDecodeCalls
            : 0;
        gpuConvertMs =
            decodedNow > 0 &&
                converted != null &&
                converted >= _lastGpuConvertMs
            ? (converted - _lastGpuConvertMs) / decodedNow
            : null;
        gpuWaitMs = decodedNow > 0 && waited != null && waited >= _lastGpuWaitMs
            ? (waited - _lastGpuWaitMs) / decodedNow
            : null;
        if (converted != null) _lastGpuConvertMs = converted;
        if (waited != null) _lastGpuWaitMs = waited;
        _samplePublishDelay(stats, elapsed);
        if (calls is int && calls >= 0) _lastDecodeCalls = calls;
        if (total != null) _lastDecodeTotalMs = total;
        final busyNow = metricNumber(stats['decodeBusyMs'], 1e12);
        if (busyNow != null) _lastDecodeBusyMs = busyNow;
        clientDecodeMaxMs = metricNumber(stats['decodeMaxMs'], 60000);
        clientQueueMs = metricNumber(stats['queueOldestMs'], 60000);
        final queued = stats['queuedPackets'],
            skipped = stats['skippedDecodedFrames'];
        clientQueuePackets = queued is int && queued >= 0 && queued <= 8
            ? queued
            : null;
        skippedDecodedFrames = skipped is int && skipped >= 0 ? skipped : null;
        _lastStatsBytes = receivedBytes;
        _lastFrames = frames;
        _lastStatsUs = statsAt;
        final audioError = stats['audioError'];
        audioErrorCode = connection.options.audio && audioError is int
            ? audioError & 0xffffffff
            : null;
        final audioPlayed = stats['audioPlayedFrames'] as num? ?? 0;
        if (audioPlayed > _lastAudioPlayed) {
          _soundDevice.heard();
        } else {
          _soundDevice.look(statsAt);
        }
        _lastAudioPlayed = audioPlayed;
        audioStatus = !connection.options.audio
            ? l10n.off
            : (stats['audioError'] as num? ?? 0) < 0
            ? l10n.soundOutputDeviceIsntAvailable
            : audioPlayed > 0
            ? l10n.playing
            : remoteAudioMissing
            ? remoteAudioMissingStatus
            : l10n.waiting2;
        _sampleStats(statsAt);
        _observeSnapshot(statsAt, native: stats);
        notifyListeners();
      }
    } catch (_) {
      if (!_closed &&
          _androidObservation.current(observationEpoch) &&
          !_androidObservation.deferStatsFailure(
            _clock.elapsedMicroseconds,
            eligible: _androidObservationEligible,
          ) &&
          (_resize == null || _resize!.decoderStarted) &&
          revision == _mediaRevision) {
        diagnosticCode = 'media_status_failed';
        await _fail(l10n.couldntCheckDisplayStateSo);
      }
    } finally {
      _polling = false;
      _scheduleViewportFrameCheck();
    }
  }

  /// decode-path-v1: what the path in use cost the pictures of this reading,
  /// and, while the stream is fast, one more entry in this PC's record of that
  /// path (DecodeSettings.observe). [elapsed]: microseconds since the last
  /// reading. A hidden, held or resizing picture is no measure of a path.
  void _samplePublishDelay(Map<String, dynamic> stats, num elapsed) {
    final total = metricNumber(stats['publishDelayTotalMs'], 1e12);
    final frames = stats['publishDelayFrames'];
    if (total == null || frames is! int || frames < 0) {
      publishDelayMs = null;
      return;
    }
    final pictures = frames - _lastPublishDelayFrames;
    final spent = total - _lastPublishDelayMs;
    _lastPublishDelayFrames = frames;
    _lastPublishDelayMs = total;
    if (pictures <= 0 || spent < 0 || elapsed <= 0) {
      publishDelayMs = null;
      return;
    }
    final delay = publishDelayMs = spent / pictures;
    final seconds = elapsed / 1000000, fps = pictures / seconds;
    final path = stats['texturePath'], tier = stats['decodeTier'];
    // The whole hardware path or the whole CPU path; a mix is neither record's.
    final hardwarePath = path == 1 && (tier == 1 || tier == 2);
    if (!hardwarePath && !(path == 0 && tier == 0)) return;
    if (!frameReady || resizing) return;
    final busy = decoderBusy;
    final decoderBusyNow =
        busy != null && busy >= DecodePathRule.busyShare * 1000;
    // A CPU trial on a PC whose CPU cannot hold a fast stream: the Host slows
    // a busy decoder to 45 or 30 a second, so no reading would be fast and
    // the trial would never end. Its slow seconds with the decoder busy count
    // (as busy), and the rule goes back to the hardware path.
    final overloadedTrial =
        !hardwarePath &&
        decoderBusyNow &&
        DecodeSettings.reason == DecodePathReason.cpuMeasuring;
    if (fps < DecodePathRule.fastFps && !overloadedTrial) return;
    DecodeSettings.observe(
      hardwarePath: hardwarePath,
      seconds: seconds,
      delayMs: delay,
      frameMs: 1000 / fps,
      decoderBusy: decoderBusyNow,
    );
  }

  /// show-rate-v1: what the presenter did with the pictures of this reading,
  /// and, while the stream runs near the rate it asked for, one more entry in
  /// this PC's record of that rate (ShowRateSettings.observe). [elapsed]:
  /// microseconds since the last reading. A hidden, held or resizing picture
  /// is no measure of what the PC shows, and neither is one nobody is at: a
  /// window under another program's, a locked PC or a monitor that went to
  /// sleep can draw slower, so a reading counts only while the user sent the
  /// stream input (keys, pointer, touch, a pad) in the last
  /// [ShowRateRule.presentSeconds]. Called after
  /// [_samplePacing] (which reads the presenter's pace).
  void _sampleShowing(Map<String, dynamic> stats, num elapsed) {
    frameTick = _frameTally?.take();
    final depth = stats['presentDepth'];
    presentDepth = depth is int && depth > 0 && depth <= 64 ? depth : null;
    final tick = showTick = _showCounters.read(stats);
    showReading = null;
    if (tick == null || elapsed <= 0) return;
    if (!frameReady || resizing || _pictureChanging) return;
    if (stats['hidden'] == true) return;
    // A pace that changed inside the reading (another monitor, a dynamic
    // refresh rate) is neither's.
    final paced = _showHz;
    _showHz = displayHz;
    if (paced != displayHz) return;
    if (!ShowRateRule.present(_lastInputUs, _clock.elapsedMicroseconds)) return;
    final path = stats['texturePath'], tier = stats['decodeTier'];
    // The whole hardware path or the whole CPU path; a mix is neither record's.
    final hardwarePath = path == 1 && (tier == 1 || tier == 2);
    if (!hardwarePath && !(path == 0 && tier == 0)) return;
    final rate = appliedFps ?? connection.options.fps;
    final seconds = elapsed / 1000000;
    final reading = showReading = ShowRateRule.read(
      rate: rate,
      displayHz: displayHz,
      seconds: seconds,
      pictures: tick.pictures,
      lost: tick.lost,
      takes: tick.takes,
      timed: tick.timed,
      timedMs: tick.timedMs,
    );
    if (reading == null) return;
    ShowRateSettings.observe(
      hardwarePath: hardwarePath,
      rate: rate,
      seconds: seconds,
      reading: reading,
    );
  }

  /// texture-pacing-v1 and render facts from one engine statistics reading;
  /// lifetime totals become per-tick values (before `_lastTextures` moves).
  void _samplePacing(Map<String, dynamic> stats, Object? textures) {
    final wait = metricNumber(stats['textureWaitTotalMs'], 1e12),
        upload = metricNumber(stats['textureUploadTotalMs'], 1e12);
    final uploads = stats['textureUploads'],
        queued = stats['textureQueued'],
        skipped = stats['skippedDecodedFrames'];
    textureWaitMs =
        textures is int &&
            textures > _lastTextures &&
            wait != null &&
            wait >= _lastWaitTotalMs
        ? (wait - _lastWaitTotalMs) / (textures - _lastTextures)
        : null;
    textureUploadMs =
        uploads is int &&
            uploads > _lastUploads &&
            upload != null &&
            upload >= _lastUploadTotalMs
        ? (upload - _lastUploadTotalMs) / (uploads - _lastUploads)
        : null;
    textureQueuedFrames = queued is int && queued >= _lastQueued
        ? queued - _lastQueued
        : null;
    skippedFramesTick = skipped is int && skipped >= _lastSkipped
        ? skipped - _lastSkipped
        : null;
    if (wait != null) _lastWaitTotalMs = wait;
    if (upload != null) _lastUploadTotalMs = upload;
    if (uploads is int && uploads >= 0) _lastUploads = uploads;
    if (queued is int && queued >= 0) _lastQueued = queued;
    if (skipped is int && skipped >= 0) _lastSkipped = skipped;
    final gpu = stats['gpuHardware'], remote = stats['remoteSession'];
    final path = stats['texturePath'], hz = stats['displayHz'];
    gpuHardware = gpu is bool ? gpu : null;
    clientRemoteSession = remote is bool ? remote : null;
    texturePath = path is int && path >= 0 && path <= 15 ? path : null;
    final tier = stats['decodeTier'], vendor = stats['decodeVendor'];
    decodeTier = tier is int && tier >= 0 && tier <= 2 ? tier : null;
    decodeVendor = vendor is int && vendor >= 0 && vendor <= 0xffff
        ? vendor
        : null;
    final lowLatency = stats['decoderLowLatency'],
        vendorKeys = stats['decoderVendorKeys'];
    decoderLowLatency = lowLatency is int && lowLatency >= 0 && lowLatency <= 31
        ? lowLatency
        : null;
    decoderVendorKeys = vendorKeys is int && vendorKeys >= 0 && vendorKeys <= 15
        ? vendorKeys
        : null;
    displayHz = hz is int && hz > 0 && hz <= 1000 ? hz : null;
    final wlan = stats['wlanMode'], refused = stats['wlanError'];
    final scans = stats['wlanScans'];
    wlanMode = wlan is int && wlan >= 0 && wlan <= 3 ? wlan : null;
    wlanError = refused is int && refused >= 0 && refused <= 0xffffffff
        ? refused
        : null;
    wlanScansTick = scans is int && scans >= 0 && scans <= 100000
        ? scans
        : null;
    int? within(String key, int least, int most) {
      final value = stats[key];
      return value is int && value >= least && value <= most ? value : null;
    }

    wlanChannel = within('wlanChannel', 1, 1000);
    wlanNegDbm = within('wlanNegDbm', 1, 200);
    wlanLinkMbps = within('wlanLinkMbps', 1, 100000);
    wlanLinksTick = within('wlanLinks', 0, 100000);
    wlanHopsTick = within('wlanHops', 0, 100000);
    wlanRearmsTick = within('wlanRearms', 0, 100000);
    wlanScanSetTick = within('wlanScanSet', 0, 3);
    wlanScanLocationTick = within('wlanScanLocation', 0, 2);
    wlanScanLocationMsTick = within('wlanScanLocationMs', 0, 60000);
    wlanAnswerMsTick = within('wlanAnswerMs', 0, 3600000);
    gpuPrepareMsTick = within('gpuPrepareMs', 0, 3600000);
    keyWaitMsTick = within('keyWaitMs', 0, 3600000);
    directTick = _directTally.take(stats);
    heldCallMsTick = within('heldCallMs', 0, 3600000);
    heldCallTick = within('heldCall', 1, 99);
    heldMessageTick = within('heldMessage', 1, 0xffff);
    appCpuPct10 = _tenths(stats['appCpuPct10']);
    systemCpuPct10 = _tenths(stats['systemCpuPct10']);
    gpuDecodePct10 = _tenths(stats['gpuDecodePct10']);
    gpu3dPct10 = _tenths(stats['gpu3dPct10']);
  }

  static int? _tenths(Object? value) =>
      value is int && value >= 0 && value <= 1000 ? value : null;

  /// tracks-v1: the decoded rate of the output that decoded the fewest
  /// pictures since the last reading (decodedFps sums the outputs, which
  /// hides one monitor falling behind). A new engine restarts the counts.
  double? _lowestOutputRate(Object? rows, int elapsedUs) {
    if (rows is! List) return null;
    double? lowest;
    for (final row in rows) {
      if (row is! Map) continue;
      final id = row['id'], count = row['decodedFrames'];
      if (id is! String || count is! int || count < 0) continue;
      final last = _lastOutputFrames[id];
      _lastOutputFrames[id] = count;
      if (last == null || count < last) continue;
      final rate = (count - last) * 1000000 / elapsedUs;
      if (lowest == null || rate < lowest) lowest = rate;
    }
    return lowest;
  }

  /// stream-stall-v1: the engine's new stall records become events once the
  /// Host statistics covering them arrived. Diagnostics never affect the session.
  void _sampleStalls(Map<String, dynamic> stats, int nowUs) {
    try {
      final udp = udpReport;
      _stallWatch.engine(stats['stalls'], udp, nowUs);
      final rtt = rttMs;
      for (final event in _stallWatch.take(
        nowUs,
        rttMs: rtt == null || !rtt.isFinite ? null : rtt.round(),
        decoderBusy: decoderBusy,
        udpActivePath: udp?['udpActivePath'],
      )) {
        stallSink?.call(event);
      }
    } catch (_) {}
  }

  void _sampleBackpressure(Map<String, dynamic> stats) {
    mediaWaitsTick = _mediaWaits - _lastMediaWaits;
    _lastMediaWaits = _mediaWaits;
    videoGapMaxMsTick = _videoGapMaxUs == 0 ? null : _videoGapMaxUs / 1000;
    _videoGapMaxUs = 0;
    final dropped = stats['audioDroppedFrames'];
    audioDroppedTick = dropped is int && dropped >= _lastAudioDropped
        ? dropped - _lastAudioDropped
        : null;
    if (dropped is int && dropped >= 0) _lastAudioDropped = dropped;
    audioTick = _audioStats.read(stats);
    audioPathTick = connection.options.audio ? audioPathValues(stats) : null;
  }

  /// Only steady streaming counts: a resize or the first frame would skew
  /// the window's averages. Independent outputs use the native sums: decoded
  /// FPS is across outputs, not a per-monitor rate. Texture FPS counts Flutter
  /// texture takes only; it does not prove the native companion was presented.
  void _sampleStats(int nowUs) {
    final sink = statsSink;
    if (sink == null || !frameReady || resizing) return;
    final stalls = _stallWatch.takeWindow();
    final size = _statsWindow.size;
    if (size != null && size != (width, height)) _flushStats(nowUs);
    final hostRtt = _hostRttMaxMs;
    _hostRttMaxMs = null;
    _statsWindow.add(
      StreamStatsSample(
        observability: _observabilityEnabled ? _observationValues(nowUs) : null,
        width: width,
        height: height,
        sourceWidth: sourceWidth,
        sourceHeight: sourceHeight,
        decodedFps: decodedFps,
        decodedFpsLowest: decodedFpsLowest,
        textureFps: textureFps,
        receivedMbps: receivedMbps,
        rttMs: rttMs,
        rttHostMaxMs: hostRtt,
        clientDecodeMs: clientDecodeMs,
        gpuConvertMs: gpuConvertMs,
        gpuWaitMs: gpuWaitMs,
        publishDelayMs: publishDelayMs,
        decodeChoice: decodeChoice,
        clientDecodeMaxMs: clientDecodeMaxMs,
        clientQueueMs: clientQueueMs,
        skippedDecodedFrames: skippedDecodedFrames,
        appliedBitrate: appliedBitrate,
        losslessTiles: losslessTiles,
        losslessMoves: losslessMoves,
        losslessResyncs: _losslessOffered ? losslessResyncs : null,
        losslessRestarts: losslessRestarts,
        losslessRebases: losslessRebases,
        losslessKbps: losslessKbps,
        host: hostTelemetryFresh ? hostTelemetry : null,
        inputHostP50Ms: inputToHostP50Ms,
        inputHostP95Ms: inputToHostP95Ms,
        inputFrameP50Ms: inputToFrameP50Ms,
        inputFrameP95Ms: inputToFrameP95Ms,
        inputPushP50Ms: inputPushP50Ms,
        inputDecodeP50Ms: inputDecodeP50Ms,
        inputTransferP50Ms: inputTransferP50Ms,
        inputTransferP95Ms: inputTransferP95Ms,
        inputFrameBytes: inputFrameBytes,
        inputDownlinkP50Ms: inputDownlinkP50Ms,
        inputDownlinkP95Ms: inputDownlinkP95Ms,
        textureWaitMs: textureWaitMs,
        textureUploadMs: textureUploadMs,
        textureQueuedFrames: textureQueuedFrames,
        skippedFrames: skippedFramesTick,
        show: showTick,
        showReading: showReading,
        presentDepth: presentDepth,
        frames: frameTick,
        stalls: stalls.$1,
        stallMaxMs: stalls.$2,
        fpsTarget: hostFpsTarget,
        hostLoop: _hostLoop.take(),
        gpuHardware: gpuHardware,
        remoteSession: clientRemoteSession,
        texturePath: texturePath,
        displayHz: displayHz,
        wlanMode: wlanMode,
        wlanError: wlanError,
        wlanScans: wlanScansTick,
        wlanChannel: wlanChannel,
        wlanNegDbm: wlanNegDbm,
        wlanLinkMbps: wlanLinkMbps,
        wlanLinks: wlanLinksTick,
        wlanHops: wlanHopsTick,
        wlanRearms: wlanRearmsTick,
        wlanScanSet: wlanScanSetTick,
        wlanScanLocation: wlanScanLocationTick,
        wlanScanLocationMs: wlanScanLocationMsTick,
        wlanAnswerMs: wlanAnswerMsTick,
        gpuPrepareMs: gpuPrepareMsTick,
        keyWaitMs: keyWaitMsTick,
        direct: directTick,
        heldCallMs: heldCallMsTick,
        heldCall: heldCallTick,
        heldMessage: heldMessageTick,
        mediaWaits: mediaWaitsTick,
        videoGapMaxMs: videoGapMaxMsTick,
        udpProbe: udpReport,
        audioDroppedFrames: audioDroppedTick,
        audio: audioTick,
        audioFormat: audioFormat,
        audioError: audioErrorCode,
        audioPath: audioPathTick,
        encodeScale: encodeScale,
        encodeLimit: encodeLimit?.code,
        decoderBusy: decoderBusy,
        appCpuPct10: appCpuPct10,
        systemCpuPct10: systemCpuPct10,
        gpuDecodePct10: gpuDecodePct10,
        gpu3dPct10: gpu3dPct10,
        decodeTier: decodeTier,
        decodeVendor: decodeVendor,
        decoderLowLatency: decoderLowLatency,
        decoderVendorKeys: decoderVendorKeys,
      ),
      nowUs,
    );
    if (_statsWindow.due(nowUs)) _flushStats(nowUs);
  }

  /// Sends the current partial window now, e.g. before its window closes
  /// the diagnostics channel (close() alone would run too late for that).
  void flushStats() {
    if (!_closed && _statsWindow.samples >= 3) {
      _flushStats(_clock.elapsedMicroseconds);
    }
    if (!_closed) _flushStallSummary();
  }

  /// stream-stall-v1: the stalls no row carried, as one closing row.
  void _flushStallSummary() {
    try {
      final summary = _stallWatch.summary();
      if (summary != null) stallSink?.call(summary);
    } catch (_) {}
  }

  void _flushStats(int nowUs) {
    final values = _statsWindow.take(nowUs);
    if (values == null) return;
    final report = <String, Object>{
      ...values,
      if (_tracks != null) 'monitors': _tracks.tracks.length,
      ..._gamepadTally.take(granted: gamepad),
      ..._resumeTally.take(),
    };
    assert(
      streamStatsFields.containsAll(report.keys),
      'dropped on the way out: '
      '${report.keys.toSet().difference(streamStatsFields)}',
    );
    try {
      statsSink?.call(report);
    } catch (_) {
      // Diagnostics never affect the session.
    }
  }

  void _scheduleViewportFrameCheck() {
    if (_closed ||
        (_resize?.decoderStarted != true &&
            !(_tracks == null && _initialFramePending && textureId != null) &&
            !_pictureChanging) ||
        _awaitingKeyFrame ||
        _viewportFrameTimer?.isActive == true) {
      return;
    }
    // First-frame and resize readiness do not wait for the statistics tick.
    // Only these bounded decoder-start phases add a short timer.
    _viewportFrameTimer = Timer(const Duration(milliseconds: 50), () {
      _viewportFrameTimer = null;
      unawaited(_poll(readinessOnly: true));
    });
  }

  Future<void> _viewportTimedOut(_ViewportChange pending) {
    diagnosticCode = pending.decoderStarted
        ? 'viewport_frame_timeout'
        : 'viewport_apply_timeout';
    endedByDisplayChange = true;
    return _fail(
      pending.decoderStarted
          ? l10n.couldntPrepareVideoNewResolution
          : l10n.remoteResolutionTookTooLong,
    );
  }

  void _streamReady(Map<String, dynamic> stats) {
    _hasStreamed = true;
    _hasPresentedFrame = true;
    status = l10n.connected;
    final prestarted = stats['decoderPrestarted'];
    ProductLog.instance.record(LogEvent.streamReady, {
      'ok': true,
      'width': width,
      'height': height,
      'audioFormat': ?audioFormat,
      // Windows decoder-prestart-v1: its decoder started before stream.info.
      if (prestarted is bool) 'decoderPrestarted': prestarted,
      ...connectTiming.ready(_clock.elapsedMicroseconds),
    });
  }

  static int _packetPts(List<int> packet) {
    var pts = 0;
    for (var i = 0; i < 8; i++) {
      pts |= packet[4 + i] << (8 * i);
    }
    return pts;
  }

  void _noteTrackArrival(Uint8List packet, int arrivedUs) {
    final header = ByteData.sublistView(packet, 0, 28);
    _noteFeedback(
      header.getUint32(8, Endian.little) & 0xffff,
      packet.length,
      packet[4] == 1 ? header.getUint64(16, Endian.little) : null,
      arrivedUs,
    );
  }

  void _noteArrival(List<int> packet, int epoch, int arrivedUs) =>
      _noteFeedback(
        epoch,
        packet.length,
        packet[0] == 1 ? _packetPts(packet) : null,
        arrivedUs,
      );

  void _noteFeedback(int epoch, int bytes, int? pts, int arrivedUs) {
    if (epoch != _feedbackEpoch || _arrivals.length >= 64) _sendFeedback();
    _feedbackEpoch = epoch;
    _feedbackBytes += bytes;
    if (pts != null && pts >= 0) _arrivals.add([pts, arrivedUs]);
  }

  void _noteVideoArrival(int arrivedUs) {
    _stallWatch.arrival(arrivedUs);
    if (_lastVideoArrivalUs != 0 &&
        arrivedUs - _lastVideoArrivalUs > _videoGapMaxUs) {
      _videoGapMaxUs = arrivedUs - _lastVideoArrivalUs;
    }
    _lastVideoArrivalUs = arrivedUs;
  }

  void _sendFeedback() {
    final now = _clock.elapsedMicroseconds;
    if (_closed || (_arrivals.isEmpty && _feedbackBytes == 0)) {
      // Nothing arrived: the next report covers only its own interval.
      _feedbackSinceUs = now;
      return;
    }
    _send({
      'type': 'stream.feedback',
      'epoch': _feedbackEpoch,
      'frames': List<List<int>>.of(_arrivals),
      'bytes': _feedbackBytes.clamp(0, 1000000000),
      'intervalUs': (now - _feedbackSinceUs).clamp(1, 10000000),
    });
    _arrivals.clear();
    _feedbackBytes = 0;
    _feedbackSinceUs = now;
  }

  void _send(Map<String, dynamic> event) {
    // A socket being replaced (session-resume-v1) takes nothing more.
    if (!_closed && _socket != null && !_resumingTransport) {
      try {
        final observed = event;
        final inputLeg = _inputLeg(event);
        final inputEpoch = _tracks == null
            ? _epoch
            : _udpScopes.entries
                      .where(
                        (entry) => identical(_udpTracks[entry.key], inputLeg),
                      )
                      .firstOrNull
                      ?.value
                      .epoch ??
                  0;
        final direct = inputLeg?.wrapInput(event, inputEpoch);
        _socket!.add(jsonEncode(direct ?? event));
        if (direct != null) inputLeg?.fastInput(direct);
        if ([
          'cursor.compose',
          'cursor.echo',
          'caret.watch',
          'display.scale',
          'stream.resize',
          'stream.tracks.resize',
          'stream.tracks.ready',
        ].contains(event['type'])) {
          final fence = inputLeg?.wrapInput({
            'type': 'input.fence',
          }, inputEpoch);
          if (fence != null) _socket!.add(jsonEncode(fence));
        }
        _inputObservation.observe(observed);
      } catch (_) {
        /* Transport cleanup still releases native input and media. */
      }
    }
  }

  void _sendInput(Map<String, dynamic> event) {
    if (event['type'] == 'input' && !SessionHumanSource.inputAllowed) return;
    if (event['type'] == 'input') _lastInputUs = _clock.elapsedMicroseconds;
    // Recheck at send time too: clipboard preparation can defer a packet.
    if (event['event'] == 'text' &&
        (!textInput ||
            !validTextInputMessage(event) ||
            !captured ||
            _closed ||
            resizing ||
            !_inputReady)) {
      return;
    }
    // A pen frame only where it was granted, and exactly as the relay takes
    // it: anything else there ends the session.
    if (event['event'] == 'pen' &&
        (!penInput ||
            !validPenInputMessage(event) ||
            !captured ||
            _closed ||
            resizing ||
            !_inputReady)) {
      return;
    }
    // The lines beside a finger: the same rule.
    if ((event['event'] == 'edge' || event['event'] == 'edgeTake') &&
        (!edgeGrab ||
            !validEdgeInputMessage(event) ||
            !captured ||
            _closed ||
            resizing ||
            !_inputReady)) {
      return;
    }
    final message = _tracks == null ? event : _tracks.input(event);
    if (message == null) return;
    // A sampled event is the same message with one sequence number; it is sent
    // at the same point in the same order. Its send time is the measurement origin.
    final sample = _closed || _socket == null
        ? null
        : _latency?.sample(message, _clock.elapsedMicroseconds);
    _send(sample == null ? message : {...message, 'sample': sample});
  }

  // print-v1 starts with the first picture, like the clipboard channel.
  void _startPrint() {
    final url = connection.printWebSocketUrl;
    if (url == null || printer != null || _closed) return;
    printer = _printSession(url, null)..addListener(_printerChanged);
    unawaited(printer!.start());
  }

  /// Starts drive-v1 with the first picture, like the clipboard: a separate
  /// socket that never waits for (or delays) video and input.
  void _startDrive() {
    final factory = driveFactory;
    if (factory == null ||
        connection.driveWebSocketUrl == null ||
        drive != null ||
        _closed) {
      return;
    }
    final fresh = factory(connection, _token), before = driveBefore;
    driveBefore = null;
    _foldersGoOn = before != null && fresh.goOnFrom(before);
    drive = fresh..addListener(_driveChanged);
    unawaited(fresh.start().catchError((Object _) {}));
  }

  /// Starts usb-v1 with the first picture, like the clipboard: a separate
  /// socket that never waits for (or delays) video and input.
  void _startUsb() {
    final factory = usbFactory;
    if (factory == null ||
        connection.usbWebSocketUrl == null ||
        usb != null ||
        _closed) {
      return;
    }
    usb = factory(connection, _token)..addListener(_usbChanged);
    unawaited(usb!.start().catchError((Object _) {}));
  }

  /// The channels beside the picture were opened: one that is missing now is
  /// not granted in this session.
  bool get channelsOpened => _channelsOpened;
  bool _channelsOpened = false;

  void _startClipboard() {
    if (!_closed) _channelsOpened = true;
    _startPrint();
    _startDrive();
    _startUsb();
    final url = connection.clipboardWebSocketUrl;
    if (_closed || url == null || !connection.clipboardPolicy.any) {
      return;
    }
    final current = clipboard;
    if (current != null) {
      _scheduleClipboardReconnect(current);
      return;
    }
    clipboard =
        (clipboardFactory?.call(connection, _token) ??
              ClipboardSession(
                url: url,
                token: _token,
                sessionId: connection.sessionId,
                policy: connection.clipboardPolicy,
                syncSupported: connection.clipboardSync,
              ))
          ..addListener(_clipboardChanged);
    unawaited(clipboard!.start().catchError((Object _) {}));
  }

  // A rejected size change keeps the old picture. There is no new first
  // frame to restart a clipboard redial deferred during the resize.
  void _clipboardAfterResize() {
    final current = clipboard;
    if (current != null) _scheduleClipboardReconnect(current);
  }

  // Native cleanup can outlast the transport. Recheck after every wait.
  bool _canReplaceClipboard(ClipboardSession previous) =>
      !_closed &&
      frameReady &&
      !resizing &&
      !resuming &&
      identical(clipboard, previous) &&
      previous.canReconnect;

  void _scheduleClipboardReconnect(ClipboardSession previous) {
    if (clipboardRecovering || !_canReplaceClipboard(previous)) return;
    // clipboard-redial-v1: never the last attempt of a live connection.
    final delay = clipboardRedialDelay(_clipboardReconnectAttempts);
    if (_clipboardReconnectAttempts >= clipboardQuickRedials &&
        !_clipboardLost) {
      _clipboardLost = true;
      notifyListeners();
    }
    _clipboardReconnectTimer = Timer(delay, () {
      _clipboardReconnectTimer = null;
      unawaited(_replaceClipboard(previous));
    });
  }

  /// session-resume-v1: the stream continues (the client's socket was replaced
  /// or the Host came back). A clipboard channel that was lost for a transient
  /// reason starts from the first delay again: the attempts spent in the first
  /// seconds of the outage said nothing about the channel. A narrower grant, a
  /// protocol failure or a failed cleanup ([ClipboardSession.canReconnect]
  /// false) stays closed: the views then show [clipboardStopNotice].
  void _channelsAfterResume() {
    _clipboardAfterResume();
    if (_closed || resuming) return;
    _udp?.resumed();
    for (final leg in _udpTracks.values) {
      leg.resumed();
    }
    // channel-resume-v1: printing, folders and USB that fell with the stream
    // (or ran out of attempts during the outage) are dialled again.
    _printRedial.resumed();
    _driveRedial.resumed();
    _usbRedial.resumed();
  }

  void _clipboardAfterResume() {
    final current = clipboard;
    if (_closed ||
        resuming ||
        current == null ||
        !current.closed ||
        !current.canReconnect) {
      return;
    }
    _clipboardReconnectAttempts = 0;
    _scheduleClipboardReconnect(current);
  }

  Future<void> _replaceClipboard(ClipboardSession previous) async {
    if (!_canReplaceClipboard(previous)) return;
    _clipboardReplacing = true;
    notifyListeners();
    try {
      // Never overlap native owners. A timed-out old cleanup stays retired;
      // its outstanding Windows work cannot be made safe by a new handshake.
      try {
        await previous.close().timeout(const Duration(seconds: 6));
      } finally {
        // A cleanup timeout still backs off. A resize or an outage during
        // either wait has not spent a dial, so keep its current delay.
        if (_canReplaceClipboard(previous) &&
            _clipboardReconnectAttempts < clipboardQuickRedials) {
          _clipboardReconnectAttempts++;
        }
      }
      if (!_canReplaceClipboard(previous)) return;
      previous.removeListener(_clipboardChanged);
      final fresh =
          clipboardFactory?.call(connection, _token) ??
          ClipboardSession(
            url: connection.clipboardWebSocketUrl!,
            token: _token,
            sessionId: connection.sessionId,
            policy: connection.clipboardPolicy,
            syncSupported: connection.clipboardSync,
          );
      fresh.inheritRecoveryFrom(previous);
      _clipboardSettleTimer?.cancel();
      _clipboardSettleTimer = null;
      clipboard = fresh..addListener(_clipboardChanged);
      unawaited(fresh.start().catchError((Object _) {}));
    } catch (_) {
      // A feature's cleanup/construction failure cannot end video or input.
      // Keep the old owner; the remaining bounded attempts still await it.
      if (!_closed && identical(clipboard, previous)) {
        previous.removeListener(_clipboardChanged);
        previous.addListener(_clipboardChanged);
      }
    } finally {
      _clipboardReplacing = false;
      if (!_closed) {
        final current = clipboard;
        if (current != null) _scheduleClipboardReconnect(current);
        notifyListeners();
      }
    }
  }

  void input(Map<String, dynamic> event) {
    if (!SessionHumanSource.inputAllowed) return;
    if (captured && !_closed && !resizing && _inputReady) _inputGate.add(event);
  }

  /// A positioned wheel over a picture that does not hold the input: its
  /// window is not in front, or its input was given back. It holds nothing on
  /// the desktop, so nothing is claimed for it and nothing let go of after it.
  void wheelOver(Map<String, dynamic> event) {
    if (!SessionHumanSource.inputAllowed) return;
    if (!captured && !_closed && !resizing && _inputReady) {
      _inputGate.add(event);
    }
  }

  /// The stream has this size already: nothing to ask for.
  bool showsViewport(int targetWidth, int targetHeight) =>
      (connection.initialViewport != null ||
          (width == targetWidth && height == targetHeight)) &&
      sourceWidth == targetWidth &&
      sourceHeight == targetHeight;

  Future<bool> resizeViewport(
    int targetWidth,
    int targetHeight, {
    bool Function()? isCurrent,
    void Function()? onDispatched,
    // This PC or device itself cannot take the size, or the Host and server
    // are too old for it ([resizeError] says which): nothing was sent.
    void Function()? onRefused,
  }) async {
    if (isCurrent?.call() == false ||
        _clipboardTransferBlocked ||
        _closed ||
        _socket == null ||
        !canResizeViewport ||
        textureId == null ||
        resizing ||
        resuming ||
        !ownedOutputSize(targetWidth, targetHeight, portrait: streamSize)) {
      return false;
    }
    if (showsViewport(targetWidth, targetHeight)) return true;
    if (lockHolds) return false;
    final beganUs = _clock.elapsedMicroseconds;
    // [resuming] again after each wait: a change recorded while the connection
    // is resumed never reaches the Host, and 15 s later it would end the
    // session that came back (as in [resizeTracks]).
    await capture(false);
    if (isCurrent?.call() == false ||
        _clipboardTransferBlocked ||
        _closed ||
        resizing ||
        resuming ||
        lockHolds) {
      return false;
    }
    DecoderLimits? limits;
    if (connection.streamSizeV2) {
      _capacityPending = true;
      notifyListeners();
      try {
        limits = await _probeCapacity([
          StreamSourceSize(targetWidth, targetHeight),
        ], connection.options.fps);
      } on StreamCapacityException catch (error) {
        resizeError = streamCapacityMessage(error.reason);
        onRefused?.call();
        return false;
      } finally {
        _capacityPending = false;
        if (limits == null) _clipboardAfterResize();
        notifyListeners();
      }
      if (isCurrent?.call() == false ||
          _clipboardTransferBlocked ||
          _closed ||
          resizing ||
          resuming ||
          lockHolds ||
          _socket == null) {
        _clipboardAfterResize();
        return false;
      }
    } else if (!legacyOwnedOutputSize(
      targetWidth,
      targetHeight,
      portrait: streamSize,
    )) {
      resizeError = l10n.largerResolutionsNeedHostServer;
      onRefused?.call();
      notifyListeners();
      return false;
    }
    final pending = _ViewportChange(
      'viewport-${++_resizeNonce}',
      targetWidth,
      targetHeight,
      _clock.elapsedMicroseconds + 15000000,
    );
    pending.decoderLimits = limits;
    pending.beganUs = beganUs;
    pending.dispatchedUs = _clock.elapsedMicroseconds;
    _resize = pending;
    ProductLog.instance.record(LogEvent.viewportRequest, {
      'width': targetWidth,
      'height': targetHeight,
    });
    resizeError = null;
    onDispatched?.call();
    _prepareDecoder(targetWidth, targetHeight, connection.options.fps, 1);
    _send({
      'type': 'stream.resize',
      'requestId': pending.requestId,
      'width': targetWidth,
      'height': targetHeight,
      'fps': connection.options.fps,
      'monitor': connection.options.monitor,
      if (limits != null) 'decoderLimits': limits.toJson(),
    });
    notifyListeners();
    final applied = await pending.done.future;
    ProductLog.instance.record(LogEvent.viewportResult, {
      'ok': applied,
      'width': targetWidth,
      'height': targetHeight,
      ...pending.stageValues(),
    });
    return applied;
  }

  /// Resize all already-authorized outputs, keeping input revoked until the
  /// new topology has produced a decoded frame for every output.
  Future<bool> resizeTracks(TrackPlan requested, {int? fps}) async {
    final outputs = _tracks;
    if (_clipboardTransferBlocked ||
        _closed ||
        _socket == null ||
        !canResizeTracks ||
        outputs == null ||
        !outputs.ready ||
        resizing) {
      return false;
    }
    final targetFps = fps ?? outputs.fps;
    if (outputs.plan.matches(requested.toJson()) && targetFps == outputs.fps) {
      return true;
    }
    // While the connection is resumed nothing reaches the Host (the socket
    // takes nothing, a held Host's relay drops it): a change recorded now
    // would wait 90 s for an answer that cannot come, input blocked. The
    // caller asks again once it is back.
    if (resuming) return false;
    await capture(false);
    if (_clipboardTransferBlocked ||
        _closed ||
        resizing ||
        resuming ||
        !outputs.ready) {
      return false;
    }
    DecoderLimits? limits;
    if (connection.streamSizeV2) {
      _capacityPending = true;
      notifyListeners();
      try {
        limits = await _probeCapacity([
          for (final t in requested.outputs)
            StreamSourceSize(t.width, t.height),
        ], targetFps);
      } on StreamCapacityException catch (error) {
        resizeError = streamCapacityMessage(error.reason);
        return false;
      } finally {
        _capacityPending = false;
        if (limits == null) _clipboardAfterResize();
        notifyListeners();
      }
      if (_clipboardTransferBlocked ||
          _closed ||
          resizing ||
          resuming ||
          _socket == null ||
          !outputs.ready) {
        _clipboardAfterResize();
        return false;
      }
    } else if (!requested.legacyCompatible) {
      resizeError = l10n.largerResolutionsNeedHostServer;
      notifyListeners();
      return false;
    }
    final change = _OutputChange(
      'outputs-${++_resizeNonce}',
      _clock.elapsedMicroseconds + 90000000,
    );
    final command = outputs.requestResize(
      requested,
      targetFps,
      change.requestId,
      _clock.elapsedMicroseconds,
      nextDecoderLimits: limits,
    );
    _outputChange = change;
    // Invalidate any stats already in flight for the previous output owner.
    _mediaRevision++;
    resizeError = null;
    status = l10n.resizingVirtualDisplay;
    _prepareDecoder(
      requested.outputs.first.width,
      requested.outputs.first.height,
      targetFps,
      requested.outputs.length,
    );
    _send(command);
    notifyListeners();
    return change.done.future;
  }

  /// User-invoked toolbar shortcuts are scoped to this already authorized session.
  Future<bool> shortcut(String command) async {
    final keys = switch (command) {
      'windows' => const [0x5B],
      'altTab' => const [0xA4, 0x09],
      'taskManager' => const [0xA2, 0xA0, 0x1B],
      _ => const <int>[],
    };
    if (keys.isEmpty ||
        _clipboardTransferBlocked ||
        !_inputReady ||
        _closed ||
        resizing ||
        _socket == null ||
        textureId == null) {
      return false;
    }
    await capture(false);
    if (_clipboardTransferBlocked || _closed) {
      return false;
    }
    _send({'type': 'input.reset'});
    for (final down in [true, false]) {
      for (final key in down ? keys : keys.reversed) {
        _sendInput({
          'type': 'input',
          'event': 'key',
          'vk': key,
          'scan': 0,
          'down': down,
          'extended': key == 0x5B,
        });
      }
    }
    _send({'type': 'input.reset'});
    return !_closed;
  }

  void _releaseCapturedInput() {
    _inputGate.reset();
    unawaited(clipboard?.setSharingActive(false));
    _discardPointerInput?.call();
    captured = false;
    _send({'type': 'input.reset'});
  }

  /// [again]: the window is in front again with the keyboard it was left with
  /// (come-back-keys-v1).
  Future<void> capture(bool enabled, {bool again = false}) async {
    if (enabled && _clipboardTransferBlocked) return;
    if ((_closed || resizing || !_inputReady) && enabled) return;
    leftCaptured = false;
    final revision = ++_captureRevision;
    final clipboardAtRequest = clipboard;
    if (!enabled) {
      _releaseCapturedInput();
      if (!_closed) notifyListeners();
    }
    var accepted = false;
    try {
      final media = _media;
      final claim = enabled && again && media is ReturningCaptureMedia
          ? (media as ReturningCaptureMedia).captureAgain()
          : media.capture(enabled);
      accepted = await claim.timeout(const Duration(seconds: 2));
    } catch (_) {
      // Native errors and timeouts also mean capture was not confirmed.
    }
    if (_closed || revision != _captureRevision) return;
    if (enabled && !accepted && captured) {
      // A failed restoration loses ownership while keys or buttons may still
      // be held on the Host. A first claim has no such ownership to release.
      _releaseCapturedInput();
    } else {
      captured = enabled && accepted;
      unawaited(clipboard?.setSharingActive(captured));
    }
    if (captured && identical(clipboard, clipboardAtRequest)) {
      unawaited(clipboard?.retrySharingInitialization());
    }
    if (!_closed) notifyListeners();
  }

  /// The picture was clicked: the keyboard is the desktop's as after any click.
  void captureUsed() {
    final media = _media;
    if (media is ReturningCaptureMedia) {
      unawaited((media as ReturningCaptureMedia).captureUsed());
    }
  }

  Future<void> _fail(String message) async {
    if (_closed) return;
    error = message;
    status = l10n.connectionEnded2;
    await close();
  }

  /// An observed OS network loss is not the user's explicit disconnect.
  /// Keep an earlier failure authoritative and release only this reservation.
  ///
  /// Where the broker keeps the stream for its next socket (session-resume-v1)
  /// that one is dialled now, on whatever network is left: a phone between
  /// Wi-Fi and mobile data goes on with the same stream, its folders and its
  /// clipboard. Without a network the stream ends once the window is over.
  /// Not with a broker that would go on sending the picture where this device
  /// was (one before udp-rebind-v1): a new connection gets its UDP again.
  Future<void> networkLost() {
    final abandon = _abandonSocket;
    if (_closing == null &&
        _resumeEligible &&
        abandon != null &&
        (_udp == null || _udpRebinds)) {
      if (!_resumingTransport && !abandon.isCompleted) abandon.complete();
      return Future<void>.value();
    }
    if (!_closed && _closing == null && diagnosticCode == null) {
      diagnosticCode = 'network_error';
      error = status = l10n.networkConnectionDropped;
    }
    return close();
  }

  Future<void> close({bool notifyHost = true}) {
    final previous = _closing;
    if (previous != null) return previous;
    _cancelCursorRetry();
    final result = Completer<void>();
    _closing = result.future;
    _close(notifyHost).then(result.complete, onError: result.completeError);
    return result.future;
  }

  Future<void> _close(bool notifyHost) async {
    if (_closed) return;
    // decode-path-v1: what this session measured goes to this PC's records.
    unawaited(DecodeSettings.remember());
    // show-rate-v1: and what it measured of the rates this PC shows.
    unawaited(ShowRateSettings.remember());
    FrameWatch.close(_frameTally);
    _frameTally = null;
    final ordinaryDisconnect =
        diagnosticCode == null && error == null && notifyHost;
    Future<void>? thumbnailRevocation;
    if (!ordinaryDisconnect && _media is RemoteThumbnailPrivacy) {
      // Invoke before stop/notifications can retire the last native frame.
      try {
        thumbnailRevocation = (_media as RemoteThumbnailPrivacy)
            .clearThumbnail();
      } catch (_) {}
    }
    // One cause per session, recorded before auxiliary/native cleanup can hang
    // or report its own errors. EOF and a local stop used to leave no end record.
    if (!_endRecorded) {
      _endRecorded = true;
      final localStop = diagnosticCode == null && error == null && notifyHost;
      diagnosticCode ??= localStop ? 'client_stopped' : 'unknown_failure';
      ProductLog.instance.recordFailure(LogEvent.streamEnd, diagnosticCode, {
        'ok': localStop || normalStreamEnds.contains(diagnosticCode),
        if (connection.trackPlan != null)
          'monitors': connection.trackPlan!.outputs.length,
        'error': ?_failureError,
      });
    }
    // A short session's partial window is still worth one report.
    if (_statsWindow.samples >= 3) _flushStats(_clock.elapsedMicroseconds);
    _flushStallSummary();
    _observeSnapshot(_clock.elapsedMicroseconds, ended: true);
    _inputGate.reset();
    _discardPointerInput?.call();
    _pointerOrderingOwner = null;
    _beforeKeyInput = _discardPointerInput = null;
    _send({'type': 'input.reset'});
    // The server's connection history keeps why the stream ended: an end this
    // app records as a failure (a stalled decoder, no picture, a silent Host)
    // is not the user's own disconnect. Older servers ignore the field.
    if (notifyHost) {
      _send({
        'type': 'session.stop',
        if (diagnosticCode != null &&
            !normalStreamEnds.contains(diagnosticCode))
          'reason': 'client_failed',
      });
    }
    _closed = true;
    unawaited(_gamepadRumble.close());
    unawaited(_gamepadResync.close());
    _mediaRevision++;
    _captureRevision++;
    final pending = _resize;
    _resize = null;
    final outputChange = _outputChange;
    _outputChange = null;
    if (outputChange != null && !outputChange.done.isCompleted) {
      outputChange.done.complete(false);
    }
    if (pending != null && !pending.done.isCompleted) {
      pending.done.complete(false);
    }
    clipboard?.removeListener(_clipboardChanged);
    drive?.removeListener(_driveChanged);
    usb?.removeListener(_usbChanged);
    printer?.removeListener(_printerChanged);
    _printRedial.reset();
    _driveRedial.reset();
    _usbRedial.reset();
    captured = false;
    _caretWatching = false;
    caretUpdates.value = null;
    _timer?.cancel();
    _clipboardReconnectTimer?.cancel();
    _clipboardReconnectTimer = null;
    _clipboardSettleTimer?.cancel();
    _clipboardSettleTimer = null;
    _feedbackTimer?.cancel();
    _viewportFrameTimer?.cancel();
    _releaseHeldPicture(now: true);
    _endComposeHold();
    _closeUdp();
    notifyListeners();
    Future<void> bounded(
      Future<dynamic> Function() cleanup, [
      Duration timeout = const Duration(seconds: 2),
    ]) async {
      try {
        await cleanup().timeout(timeout);
      } catch (_) {}
    }

    // Revoke is ordered before retirement on the same native method channel.
    // Timeout is not proof of disk deletion/native completion.
    final release = notifyHost
        ? bounded(connection.release, const Duration(seconds: 3))
        : null;
    if (thumbnailRevocation != null) await bounded(() => thumbnailRevocation!);
    // Reservation release already started; local retirement follows revocation.
    await Future.wait([
      ?release,
      bounded(() => _media.capture(false)),
      bounded(() async => _socket?.close()),
      bounded(() async => _input?.cancel()),
      bounded(() => _media.stop()),
      // A normal end, told apart from a broken channel in the diagnostics.
      bounded(() async => clipboard?.close(reason: 'clipboard_session_closed')),
      // Unprinted documents of this session are deleted with it.
      bounded(() async => printer?.close()),
      bounded(() async => drive?.close()),
      // Every USB device goes back to this PC (also when the stream broke).
      bounded(() async => usb?.close(), const Duration(seconds: 6)),
    ]);
    notifyListeners();
  }
}

class _OutputChange {
  _OutputChange(this.requestId, this.deadlineUs);
  final String requestId;
  int deadlineUs;
  bool restored = false, metadataReady = false;
  final done = Completer<bool>();
}
