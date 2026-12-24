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
  final rate = PlatformDispatcher.instance.implicitView?.display.refreshRate;
  return rate != null && rate.isFinite ? rate.round() : 60;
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
  const DecoderAdmission(this.limits, this.pictures, {this.hardwareDecode});
  final DecoderLimits limits;
  final List<StreamSourceSize> pictures;
  final bool? hardwareDecode;
}

class StreamCapacityException implements Exception {
  const StreamCapacityException(this.reason);
  final String reason;
}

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
Future<(int, DecoderAdmission)> admitDisplayRefresh(
  List<StreamSourceSize> sources, int preference, int maximum, int displayHz,
  StreamAdmissionQuery query, {
  int cap = 0,
}) async {
  final base = preference == 30 ? 30 : 60;
  final top = math.min(math.min(displayHz, maximum), cap > 0 ? cap : 240).clamp(60, 240);
  if (base == 60 && top > 60) {
    for (final hz in [top, 165, 144, 120, 90, 75].toSet()) {
      if (hz > top) continue;
      try {
        final fast = await query(sources, hz);
        if (fast.pictures.length == sources.length && sources.indexed.every((entry) =>
            fast.pictures[entry.$1].width == entry.$2.width &&
            fast.pictures[entry.$1].height == entry.$2.height)) return (hz, fast);
      } on StreamCapacityException catch (error) {
        if (!const {'unsupported_rate','unsupported_size','decoder_unsupported',
                    'gpu_unsupported','memory_budget'}.contains(error.reason)) rethrow;
      }
    }
  }
  return (base, await query(sources, base));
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
      if (!{
        'unsupported_size',
        'unsupported_rate',
        'memory_budget',
        'decoder_unsupported',
        'gpu_unsupported',
      }.contains(lastReason)) {
        throw StreamCapacityException(lastReason);
      }
      if (fullSizeOnly) throw StreamCapacityException(lastReason);
      upper = scale;
      scale = lower == 0 ? scale / 2 : (lower + upper) / 2;
    }
  }
  if (accepted == null) throw StreamCapacityException(lastReason);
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
  );
}
