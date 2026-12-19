import 'dart:async';

import 'package:flutter/services.dart';

import 'product_log.dart';

/// earlier-ends-v1: how earlier runs of this app ended when they did not end
/// by themselves (windows/runner/earlier_ends.h). An app that crashed cannot
/// say so; the next run reads what Windows recorded about it and tells the
/// server, once, after a sign-in.
///
/// One appStarted record each, numbers only:
///  * `app_crashed`: Windows recorded a crash. endCode (exception code),
///    endModule (a short fixed list), endModuleHash (of its file name),
///    endModuleStamp, endOffset.
///  * `app_hung`: the app was ended while it did not answer.
///  * `app_ended`: the last run of this Windows sign-in left its mark and
///    Windows recorded nothing: it was ended from outside (Task Manager).
/// endAgoMs is the age of the crash or hang, and for `app_ended` the time
/// since that run began; endVersion is the version that ended.
///
/// android-ends-v1 ([EarlierEnds.android], AndroidEarlierEnds.kt): Android 11
/// and later keep the reason of every end. The same codes; `app_ended` is any
/// other end while a desktop was open, as old as endAgoMs says. Fields:
/// endReason and endStatus (Android's numbers), endImportance, endStreaming,
/// and of an error in the app's own code the hashes of its class and of the
/// app class it came from (endTypeHash, endPlaceHash) and the line.
class EarlierEnds {
  EarlierEnds({
    MethodChannel? channel,
    ProductLog? log,
    DateTime Function()? now,
    this.poll = const Duration(seconds: 1),
    this.polls = 30,
  }) : _channel = channel ?? const MethodChannel('multitap/window'),
       _log = log ?? ProductLog.instance,
       _now = now ?? DateTime.now;

  factory EarlierEnds.android() => EarlierEnds(
    channel: const MethodChannel('multitap/android/earlier-ends'),
  );

  final MethodChannel _channel;
  final ProductLog _log;
  final DateTime Function() _now;
  final Duration poll;
  final int polls;
  bool _reported = false;

  static const _most = 8, _maximumMs = 0xffffffff;

  /// Reads and records once per run. [delivered] says whether every record
  /// reached the server; only then are Windows' events marked as reported, so
  /// a failed upload is made good by the next start.
  Future<void> report({required Future<bool> Function() delivered}) async {
    if (_reported) return;
    _reported = true;
    try {
      Object? answer;
      for (var i = 0; i < polls && answer == null; i++) {
        if (i > 0) await Future<void>.delayed(poll);
        answer = await _channel.invokeMethod<Object?>('earlierEnds');
      }
      if (answer is! Map) return;
      final newest = _record(answer);
      if (newest == null || !await delivered()) return;
      await _channel.invokeMethod<void>('earlierEndsReported', newest);
    } catch (_) {
      // Another platform, or a runner without it: nothing to report. And
      // whatever else goes wrong, diagnostics never stand in the way of the app.
    }
  }

  /// Records what [answer] holds; the newest Windows event's time, or null
  /// where there was none.
  int? _record(Map<Object?, Object?> answer) {
    final nowMs = _now().millisecondsSinceEpoch;
    final ends = answer['ends'];
    int? newest;
    // Newest first from the runner; told in the order they happened.
    for (final end
        in (ends is List ? ends : const []).take(_most).toList().reversed) {
      if (end is! Map) continue;
      final at = end['at'], kind = end['kind'];
      if (at is! int || at <= 0 || !const {1, 2, 3}.contains(kind)) continue;
      if (newest == null || at > newest) newest = at;
      _log.recordFailure(
        LogEvent.appStarted,
        const ['app_crashed', 'app_hung', 'app_ended'][(kind as int) - 1],
        {
          'ok': false,
          'endAgoMs': (nowMs - at).clamp(0, _maximumMs),
          'endVersion': ?_number(end['version']),
          'endReason': ?_number(end['reason']),
          'endStatus': ?_number(end['status']),
          'endImportance': ?_number(end['importance']),
          if (end['streaming'] is bool) 'endStreaming': end['streaming'],
          'endTypeHash': ?_number(end['type']),
          'endPlaceHash': ?_number(end['place']),
          'endLine': ?_number(end['line']),
          if (kind == 1) ...{
            'endCode': ?_number(end['code']),
            'endModule': ?_number(end['module']),
            'endModuleHash': ?_number(end['moduleHash']),
            'endModuleStamp': ?_number(end['moduleStamp']),
            'endOffset': ?_number(end['offset']),
          },
        },
      );
    }
    final lost = answer['lost'];
    if (lost is int && (newest == null || newest < lost)) {
      _log.recordFailure(LogEvent.appStarted, 'app_ended', {
        'ok': false,
        if (lost > 0) 'endAgoMs': (nowMs - lost).clamp(0, _maximumMs),
      });
    }
    return newest;
  }

  static int? _number(Object? value) =>
      value is int && value >= 0 && value <= _maximumMs ? value : null;
}
