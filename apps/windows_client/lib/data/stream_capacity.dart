import 'dart:io' show Platform;
import 'dart:math' as math;
import 'dart:ui' show PlatformDispatcher;

import 'package:flutter/services.dart';

import 'decode_settings.dart';
import 'stream_size.dart';
import 'video_geometry.dart';
import '../l10n/l10n.dart';
import '../models/stream_options.dart';

/// The refresh rate of the monitor this window is on (Windows: of the slower
/// of the two monitors with [both], the 모든 모니터 사용 view); 60 where it is
/// not known. Tests replace it.
Future<int> Function(bool both) viewRefreshRate = _viewRefreshRate;
Future<int> _viewRefreshRate(bool both) async {
  if (Platform.isWindows) {
    try {
      // Anything but a number is no answer (a window that does not know the
      // call): 60, as where the call is missing.
      final rate = await const MethodChannel(
        'multitap/window',
      ).invokeMethod<Object?>('viewRefreshHz', both);
      return rate is int ? rate : 60;
    } on MissingPluginException {
      return 60;
    } on PlatformException {
      return 60;
    }
  }
  if (Platform.isAndroid) {
    final said = await _androidScreenRate();
    if (said != null) return said;
  }
  final rate = PlatformDispatcher.instance.implicitView?.display.refreshRate;
  return rate != null && rate.isFinite ? rate.round() : 60;
}

/// What the last look at an Android screen found (screen-rate-v1), for the
/// record of the connection it was for: [connectRateFields]. Empty elsewhere.
Map<String, int> viewRateFacts = const {};

/// screen-rate-v1 (ScreenRate.kt): a tablet's screen stands at 60 Hz while
/// nothing moves on it, whatever it can do, so the app asks it for its fastest
/// rate and answers what it then shows. Null: the app cannot say.
Future<int?> _androidScreenRate() async {
  try {
    final said = await const MethodChannel(
      'multitap/remote',
    ).invokeMethod<Object?>('screenRate');
    final facts = screenRateFacts(said);
    final hz = facts?.remove('hz');
    if (facts == null || hz == null) return null;
    viewRateFacts = facts;
    return hz;
  } on MissingPluginException {
    return null;
  } on PlatformException {
    return null;
  }
}

/// The app's answer in the record's names, with the rate itself as `hz`; null
/// for anything that is no answer.
Map<String, int>? screenRateFacts(Object? said) {
  if (said is! Map) return null;
  int? whole(String key, int most) => switch (said[key]) {
    final int value when value > 0 && value <= most => value,
    _ => null,
  };
  final hz = whole('hz', 1000);
  return hz == null
      ? null
      : {
          'hz': hz,
          'rateBefore': ?whole('before', 1000),
          'rateFastest': ?whole('fastest', 1000),
          'rateLookMs': ?whole('ms', 60000),
        };
}

/// The refresh rate of the fastest of this PC's monitors: the most a desktop
/// opened from the launcher can be shown at, because its window can open on
/// another monitor than the launcher's. Where the PC cannot say (no such
/// call), the rate of the window's own monitor. Tests replace it.
Future<int> Function() fastestRefreshRate = _fastestRefreshRate;
Future<int> _fastestRefreshRate() async {
  if (Platform.isWindows) {
    try {
      final rate = await const MethodChannel(
        'multitap/window',
      ).invokeMethod<Object?>('fastestRefreshHz');
      if (rate is int) return rate;
    } on MissingPluginException {
      // The window's own monitor, below.
    } on PlatformException {
      // The same.
    }
  }
  return viewRefreshRate(false);
}

class StreamSourceSize {
  const StreamSourceSize(this.width, this.height);
  final int width, height;
}

class DecoderAdmission {
  const DecoderAdmission(
    this.limits,
    this.pictures, {
    this.hardwareDecode,
    this.refusal,
    this.facts = const {},
  });
  final DecoderLimits limits;
  final List<StreamSourceSize> pictures;
  final bool? hardwareDecode;

  /// What refused the pictures at their own size, when they were admitted
  /// smaller.
  final StreamRefusal? refusal;

  /// Why the connection asks the rate it asks (connectRateFields,
  /// connect_timing.dart), for its first streamReady record.
  final Map<String, int> facts;

  DecoderAdmission withFacts(Map<String, int> facts) => DecoderAdmission(
    limits,
    pictures,
    hardwareDecode: hardwareDecode,
    refusal: refusal,
    facts: facts,
  );
}

/// One refusal of the PC's decoder check: the reason, the Windows result
/// code and the step of the check that gave it (the runner's `hresult` and
/// `stage`), where it said them.
class StreamRefusal {
  const StreamRefusal(this.reason, {this.hresult, this.stage});
  final String reason;
  final int? hresult;
  final String? stage;
}

class StreamCapacityException implements Exception {
  const StreamCapacityException(this.reason, {this.refusal});
  final String reason;
  final StreamRefusal? refusal;
}

const _reasonCodes = [
  'invalid_request',
  'unsupported_size',
  'unsupported_rate',
  'unsupported_profile',
  'insufficient_instances',
  'memory_budget',
  'capability_unknown',
  'engine_closed',
  'session_replaced',
  'decoder_unavailable',
  'decoder_unsupported',
  'gpu_unsupported',
  'resource_unavailable',
];

/// The rate a connection asked because this PC's measured drawing held it
/// (show-rate-v1), from its rate facts; null when that did not hold it: none
/// learned, a rate the user fixed, or a monitor or desktop that is not
/// faster anyway. The rate asked can be under the learned one (the decoder
/// refused that one).
int? heldShowRate(Map<String, int> facts) {
  final learned = facts['rateLearned'] ?? 0;
  final display = facts['rateDisplay'], ceiling = facts['rateCeiling'];
  final asked = facts['rateAsked'];
  if (learned <= 0 || display == null || ceiling == null || asked == null) {
    return null;
  }
  return learned < display && learned < ceiling && asked <= learned
      ? asked
      : null;
}

/// The diagnostics value of a capacity reason (1..), 0 for an unknown one.
int capacityReasonCode(String reason) => _reasonCodes.indexOf(reason) + 1;

/// The steps of the runner's decoder check (RemoteDecoder's validation
/// stage), in its order.
const _decoderStages = [
  'not_queried',
  'arguments',
  'hardware_budget',
  'create_mft',
  'codec_interface',
  'codec_low_latency',
  'hardware_attributes',
  'hardware_d3d_aware',
  'hardware_manager',
  'hardware_manager_attach',
  'input_media_type',
  'input_type',
  'output_enumerate',
  'output_nv12_missing',
  'output_dimensions',
  'output_type',
  'output_current_type',
  'output_colour_matrix',
  'output_colour_range',
  'types_negotiated',
];

/// The diagnostics value of a decoder check step (1..), 0 for an unknown one.
int decoderStageCode(String? stage) =>
    stage == null ? 0 : _decoderStages.indexOf(stage) + 1;

typedef ExactStreamProbe = Future<Object?> Function(
  Map<String, Object> request,
);
typedef StreamAdmissionQuery = Future<DecoderAdmission> Function(
  List<StreamSourceSize>,
  int,
);

String streamCapacityMessage(String reason) => switch (reason) {
  'memory_budget' => l10n.notEnoughMemoryPrepareScreen,
  'insufficient_instances' => l10n.twoScreensCantShownOnce,
  'unsupported_rate' => l10n.screenSizeFrameRateCant,
  'unsupported_profile' => l10n.videoFormatCantShownHere,
  'unsupported_size' ||
  'decoder_unsupported' ||
  'gpu_unsupported' => l10n.screenSizeCantShownHere,
  _ => l10n.couldntCheckWhichScreenSizes,
};

const _capacityReasons = {
  'invalid_request',
  'unsupported_size',
  'unsupported_rate',
  'unsupported_profile',
  'insufficient_instances',
  'memory_budget',
  'capability_unknown',
  'engine_closed',
  'session_replaced',
  'decoder_unavailable',
  'decoder_unsupported',
  'gpu_unsupported',
  'resource_unavailable',
};
const _reasonAliases = {
  'stream_size_abi': 'invalid_request',
  'stream_memory_unknown': 'capability_unknown',
  'stream_memory_budget': 'memory_budget',
  'stream_texture_unknown': 'capability_unknown',
  'stream_texture_dimension': 'unsupported_size',
  'stream_texture_budget': 'memory_budget',
  'stream_decoder_unavailable': 'decoder_unavailable',
  'stream_decoder_type': 'decoder_unsupported',
};

/// Try the viewing display's rate at the original resolution before accepting
/// a lower rate. Only a definitive format rejection allows another probe.
/// [cap]: the user's ceiling on the frame rate (StreamOptions.rateCap), 0 for none.
/// [learned]: the rate this PC was measured to show (show-rate-v1), 0 for
/// none; it holds a connection only where the user set no ceiling.
/// [screen]: how [displayHz] was found, for the record only.
/// The admission returned carries the connectRateFields (connect_timing.dart).
Future<(int, DecoderAdmission)> admitDisplayRefresh(
  List<StreamSourceSize> sources, int preference, int maximum, int displayHz,
  StreamAdmissionQuery query, {
  int cap = 0,
  int learned = 0,
  Map<String, int> screen = const {},
}) async {
  final base = preference == 30 ? 30 : 60;
  final limit = cap > 0 ? cap : learned > 0 ? learned : 240;
  final top = math.min(math.min(displayHz, maximum), limit).clamp(60, 240);
  final facts = <String, int>{
    'rateDisplay': displayHz,
    'rateCeiling': maximum,
    'rateCap': cap,
    'rateLearned': cap > 0 ? 0 : learned,
    ...screen,
  };
  // The fastest refused rate is the one worth knowing: the next ones are
  // refused for less.
  void refused(int hz, StreamRefusal? refusal, String reason, bool shrunk) {
    if (facts.containsKey('rateRefused')) return;
    facts['rateRefused'] = hz;
    facts['rateRefusedReason'] = capacityReasonCode(refusal?.reason ?? reason);
    final hresult = refusal?.hresult;
    if (hresult != null) facts['rateRefusedHr'] = hresult & 0xffffffff;
    facts['rateRefusedStage'] = decoderStageCode(refusal?.stage);
    if (shrunk) facts['rateShrunk'] = 1;
  }

  (int, DecoderAdmission) asked(int hz, DecoderAdmission admission) =>
      (hz, admission.withFacts({...facts, 'rateAsked': hz}));
  if (base == 60 && top > 60) {
    for (final hz in [top, 165, 144, 120, 90, 75].toSet()) {
      if (hz > top) continue;
      try {
        final fast = await query(sources, hz);
        if (fast.pictures.length == sources.length && sources.indexed.every((entry) =>
            fast.pictures[entry.$1].width == entry.$2.width &&
            fast.pictures[entry.$1].height == entry.$2.height)) return asked(hz, fast);
        refused(hz, fast.refusal, 'unsupported_size', true);
      } on StreamCapacityException catch (error) {
        if (!const {'unsupported_rate','unsupported_size','decoder_unsupported',
                    'gpu_unsupported','memory_budget'}.contains(error.reason)) rethrow;
        refused(hz, error.refusal, error.reason, false);
      }
    }
  }
  return asked(base, await query(sources, base));
}

/// Every returned picture was accepted by the actual selected decoder at the
/// requested FPS. Workspace sizes are always retained, including during fit.
/// This is type/resource admission, never proof of a decoded/displayed frame.
Future<DecoderAdmission> nativeStreamAdmission(
  List<StreamSourceSize> sources,
  int fps, {
  ExactStreamProbe? probe,
  bool fullSizeOnly = false,
  bool? hardware,
}) async {
  if (sources.isEmpty ||
      sources.length > 2 ||
      !validStreamFps(fps) ||
      sources.any(
        (s) => !videoGeometry(
          s.width,
          s.height,
          minimumWidth: 320,
          minimumHeight: 180,
        ),
      )) {
    throw const StreamCapacityException('invalid_request');
  }
  final invoke =
      probe ??
      (Map<String, Object> request) =>
          const MethodChannel('multitap/remote')
              .invokeMethod<Object?>('validateStreamSize', request);
  // decode-path-v1: the launcher decides for the connection it makes, from the
  // records as its session windows last left them.
  if (hardware == null) await DecodeSettings.refresh();
  final useHardware = hardware ?? DecodeSettings.useHardware;
  var lower = 0.0, upper = 1.0, scale = 1.0;
  List<StreamSourceSize>? accepted;
  String lastReason = 'capability_unknown';
  // What refused the pictures at their own size (the first try).
  StreamRefusal? fullSize;
  final seen = <String>{};
  for (var attempt = 0; attempt < 12; attempt++) {
    final pictures = [
      for (final s in sources)
        StreamSourceSize(
          math.max(16, (s.width * scale / 2).floor() * 2),
          math.max(16, (s.height * scale / 2).floor() * 2),
        ),
    ];
    final identity = pictures.map((p) => '${p.width}x${p.height}').join(',');
    if (!seen.add(identity)) break;
    Object? response;
    try {
      response = await invoke({
        'schema': 1,
        'hardware': useHardware,
        'tracks': [
          for (var i = 0; i < sources.length; i++)
            {
              'width': pictures[i].width,
              'height': pictures[i].height,
              'fps': fps,
              'sourceWidth': sources[i].width,
              'sourceHeight': sources[i].height,
            },
        ],
      }).timeout(const Duration(seconds: 5));
    } catch (_) {
      throw const StreamCapacityException('capability_unknown');
    }
    if (response is! Map ||
        response['schema'] is! int ||
        response['schema'] != 1 ||
        response['validation'] != 'exact-candidate' ||
        response['accepted'] is! bool) {
      throw const StreamCapacityException('capability_unknown');
    }
    final tracks = response['tracks'];
    if (tracks is! List || tracks.length != pictures.length) {
      throw const StreamCapacityException('capability_unknown');
    }
    for (var i = 0; i < tracks.length; i++) {
      final t = tracks[i], p = pictures[i];
      if (t is! Map ||
          t['width'] is! int ||
          t['width'] != p.width ||
          t['height'] is! int ||
          t['height'] != p.height ||
          t['fps'] is! int ||
          t['fps'] != fps ||
          t['accepted'] is! bool ||
          (response['accepted'] == true && t['accepted'] != true)) {
        throw const StreamCapacityException('capability_unknown');
      }
    }
    if (response['accepted'] == true) {
      accepted = pictures;
      lower = scale;
      if (scale == 1.0 || upper - lower < 0.001) break;
      scale = (lower + upper) / 2;
    } else {
      final rawReason = response['reason'];
      final reason = _reasonAliases[rawReason] ?? rawReason;
      lastReason = reason is String && _capacityReasons.contains(reason)
          ? reason
          : 'capability_unknown';
      final hresult = response['hresult'], stage = response['stage'];
      final refusal = StreamRefusal(
        lastReason,
        hresult: hresult is int ? hresult : null,
        stage: stage is String && stage.isNotEmpty ? stage : null,
      );
      if (attempt == 0) fullSize = refusal;
      if (!{
        'unsupported_size',
        'unsupported_rate',
        'memory_budget',
        'decoder_unsupported',
        'gpu_unsupported',
      }.contains(lastReason)) {
        throw StreamCapacityException(lastReason, refusal: refusal);
      }
      if (fullSizeOnly) {
        throw StreamCapacityException(lastReason, refusal: refusal);
      }
      upper = scale;
      scale = lower == 0 ? scale / 2 : (lower + upper) / 2;
    }
  }
  if (accepted == null) {
    throw StreamCapacityException(lastReason, refusal: fullSize);
  }
  var width = 16, height = 16, pixels = 256;
  for (final p in accepted) {
    width = math.max(width, p.width);
    height = math.max(height, p.height);
    pixels = math.max(
      pixels,
      ((p.width + 15) ~/ 16) * ((p.height + 15) ~/ 16) * 256,
    );
  }
  if (pixels > maximumWireInteger ~/ fps) {
    throw const StreamCapacityException('invalid_request');
  }
  return DecoderAdmission(
    DecoderLimits(
      maxWidth: width,
      maxHeight: height,
      maxPixels: pixels,
      maxPixelRate: fps > 60 ? pixels * fps : 0,
    ),
    List.unmodifiable(accepted),
    hardwareDecode: useHardware,
    refusal: fullSize,
  );
}
