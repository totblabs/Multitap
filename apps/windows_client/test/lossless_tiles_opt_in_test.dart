import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_media.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/models/stream_options.dart';

import 'remote_session_test.dart' show SessionSocket, SessionMedia, flush;
import 'track_stream_test.dart' show configured, packet;

/// A media fake whose native engine composites ToTBSeamless tiles-v1.
class TileMedia extends SessionMedia implements LosslessTileMedia {
  TileMedia({super.expectedWidth, super.expectedHeight});
  @override
  bool get losslessTiles => true;
}

/// The Windows engine: its compositor also takes moves (tiles-v2).
class MoveMedia extends TileMedia implements LosslessMoveMedia {
  @override
  bool get losslessMoves => true;
}

/// The Windows engine whose tiles a lost packet poisoned (tiles-resync-v1);
/// `restarts` counts the restarted sources it took. `takesRestarts` false is
/// an engine like Android's, which reports poison but cannot start over.
class PoisonedMoveMedia extends MoveMedia implements LosslessResyncMedia {
  PoisonedMoveMedia({this.takesRestarts = true});
  final bool takesRestarts;
  @override
  bool get losslessResync => takesRestarts;
  bool poisoned = false;
  int restarts = 0;
  @override
  Future<Map<String, dynamic>> stats() async => {
    ...await super.stats(),
    'losslessPoisoned': poisoned,
    'losslessRestarts': restarts,
  };
}

/// The Windows engine as it is now: its compositor also takes a packet that
/// names the one it follows (tiles-keep-v1); `rebases` counts those it took.
class KeepMedia extends PoisonedMoveMedia implements LosslessKeepMedia {
  KeepMedia({this.keeps = true});
  final bool keeps;
  @override
  bool get losslessKeep => keeps;
  int? rebases;
  @override
  Future<Map<String, dynamic>> stats() async => {
    ...await super.stats(),
    'losslessRebases': ?rebases,
  };
}

/// An engine that keeps but takes neither moves nor restarts.
class KeepTileMedia extends TileMedia implements LosslessKeepMedia {
  @override
  bool get losslessKeep => true;
}

/// Android's engine: composites tiles only while its current start can.
class SwitchingTileMedia extends SessionMedia implements LosslessTileMedia {
  bool composite = true;
  @override
  bool get losslessTiles => composite;
}

RemoteSession session(SessionSocket socket, SessionMedia media) =>
    RemoteSession(
      connection: BrokerConnection(
        sessionId: 'test-session',
        webSocketUrl: Uri.parse(
          'wss://cloud.example.com/api/v1/sessions/test-session',
        ),
        options: const StreamOptions(),
      ),
      token: 'test-session-token',
      media: media,
      dialer: (uri, token) async => socket,
    );

const info = {
  'type': 'stream.info',
  'codec': 'h264',
  'width': 1280,
  'height': 720,
};
Uint8List idr() =>
    Uint8List.fromList([1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0x65]);
// A tiles-v1 payload inside an ordinary non-key video envelope.
Uint8List tiles() => Uint8List.fromList([
  1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, //
  84, 83, 76, 49, 0, 5, 208, 2, 1, 0, 0, 0,
]);

void main() {
  test('Only a tile-compositing engine opts in, through the RTT ping nonce', () async {
    for (final lossless in [true, false]) {
      final socket = SessionSocket();
      final media = lossless ? TileMedia() : SessionMedia();
      final remote = session(socket, media);
      unawaited(remote.start());
      await flush();
      socket.incoming.add(jsonEncode(info));
      await flush();
      socket.incoming.add(idr());
      await Future<void>.delayed(const Duration(milliseconds: 1050));
      final ping = socket.sent.firstWhere((event) => event['type'] == 'ping');
      final id = ping['id'] as String;
      expect(id.startsWith(losslessTilesPingPrefix), lossless);
      expect(id.length, lessThanOrEqualTo(64)); // relay bound for ping ids
      // Released hosts just echo it: RTT still measures.
      socket.incoming.add(jsonEncode({'type': 'pong', 'id': id}));
      await flush();
      expect(remote.rttMs, greaterThanOrEqualTo(0));
      await remote.close();
      await media.events.close();
    }
  });

  test('The opt-in is offered with the first media, ordinary pings keep their cadence', () async {
    for (final lossless in [true, false]) {
      final socket = SessionSocket();
      final media = lossless ? TileMedia() : SessionMedia();
      final remote = session(socket, media);
      unawaited(remote.start());
      await flush();
      socket.incoming.add(jsonEncode(info));
      await flush();
      socket.incoming.add(idr());
      await flush();
      final pings = socket.sent.where((event) => event['type'] == 'ping');
      expect(pings.length, lossless ? 1 : 0);
      if (lossless) {
        expect(
          (pings.single['id'] as String).startsWith(losslessTilesPingPrefix),
          isTrue,
        );
      }
      await remote.close();
      await media.events.close();
    }
  });

  test('마우스 잠금 pauses the tiles at once (lt0-) and every ping says so until the release', () async {
    for (final lossless in [true, false]) {
      final socket = SessionSocket();
      final media = lossless ? TileMedia() : SessionMedia();
      final remote = session(socket, media);
      unawaited(remote.start());
      await flush();
      socket.incoming.add(jsonEncode(info));
      await flush();
      socket.incoming.add(idr());
      await flush();
      List<String> pings() => [
        for (final event in socket.sent)
          if (event['type'] == 'ping') event['id'] as String,
      ];
      expect(pings(), hasLength(lossless ? 1 : 0)); // the opt-in offer
      remote.pauseLosslessTiles(true);
      expect(remote.losslessTilesPaused, isTrue);
      await flush();
      if (lossless) {
        expect(pings(), hasLength(2), reason: 'sent at once');
        expect(pings().last.startsWith(losslessTilesPausePrefix), isTrue);
        expect(pings().last.length, lessThanOrEqualTo(64));
        // Its pong measures RTT like any other.
        socket.incoming.add(jsonEncode({'type': 'pong', 'id': pings().last}));
        await flush();
        expect(remote.rttMs, greaterThanOrEqualTo(0));
      } else {
        expect(pings(), isEmpty, reason: 'nothing to pause');
      }
      // The periodic ping keeps the pause (a plain one without tiles).
      await Future<void>.delayed(const Duration(milliseconds: 1050));
      expect(pings(), isNotEmpty);
      expect(pings().last.startsWith(losslessTilesPausePrefix), lossless);
      expect(pings().last.startsWith(losslessTilesPingPrefix), isFalse);
      final before = pings().length;
      remote.pauseLosslessTiles(true); // a repeated value sends nothing
      await flush();
      expect(pings(), hasLength(before));
      remote.pauseLosslessTiles(false);
      await flush();
      expect(pings(), hasLength(lossless ? before + 1 : before));
      if (lossless) {
        expect(pings().last.startsWith(losslessTilesPingPrefix), isTrue);
      }
      await remote.close();
      await media.events.close();
    }
  });

  test('Engines that cannot composite tiles never opt in', () {
    expect(NativeRemoteMedia().losslessTiles, isFalse);
    // Android: not before its engine said it draws them (stats below).
    expect(AndroidRemoteMedia().losslessTiles, isFalse);
    expect(NativeRemoteMedia(losslessTiles: true).losslessTiles, isTrue);
  });

  test('Android opts in while its engine reports losslessComposite', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    const channel = MethodChannel('multitap/remote');
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    var composite = true;
    int? restarts;
    messenger.setMockMethodCallHandler(channel, (call) async {
      if (call.method == 'start') return 70;
      if (call.method == 'stats') {
        return <String, dynamic>{
          'losslessComposite': composite,
          'losslessRestarts': ?restarts,
        };
      }
      return null;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    final media = AndroidRemoteMedia();
    await media.start(1280, 720);
    expect(media.losslessTiles, isFalse, reason: 'nothing reported yet');
    await media.stats();
    expect(media.losslessTiles, isTrue);
    expect(media.losslessResync, isFalse);
    restarts = 0;
    await media.stats();
    expect(media.losslessResync, isTrue);
    // A later start this device cannot draw tiles for (no GL, GPU or memory room).
    composite = false;
    await media.start(1920, 1080);
    await media.stats();
    expect(media.losslessTiles, isFalse);
    expect(media.losslessResync, isFalse);
    composite = true;
    await media.stats();
    expect(media.losslessTiles, isTrue);
    await media.stop();
    expect(media.losslessTiles, isFalse);
    media.dispose();
  });

  test('Android asks for restarts it can read: no keep mark from its engine', () async {
    // Field 2026-12-07 to 12-19: AndroidRemoteMedia inherited the keep mark of
    // the Windows runner, so the Host numbered a restarted source on (TSL2)
    // and the Kotlin compositor, which only starts over with packet 1, showed
    // plain video for the rest of the session after one loss or resize.
    TestWidgetsFlutterBinding.ensureInitialized();
    const channel = MethodChannel('multitap/remote');
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    var poisoned = false;
    var decoded = 0;
    int? rebases;
    messenger.setMockMethodCallHandler(channel, (call) async {
      if (call.method == 'start') return 70;
      if (call.method == 'stats') {
        return <String, dynamic>{
          'decodedFrames': ++decoded,
          'error': 0,
          'audioError': -1,
          'audioPlayedFrames': 0,
          'losslessComposite': true,
          'losslessRestarts': 0,
          'losslessPoisoned': poisoned,
          'losslessRebases': ?rebases,
        };
      }
      return null;
    });
    messenger.setMockDecodedMessageHandler<ByteData?>(
      androidMediaChannel,
      (message) async => ByteData(1),
    );
    addTearDown(() {
      messenger.setMockMethodCallHandler(channel, null);
      messenger.setMockDecodedMessageHandler<ByteData?>(
        androidMediaChannel,
        null,
      );
    });
    final socket = SessionSocket();
    final media = AndroidRemoteMedia();
    final remote = RemoteSession(
      connection: BrokerConnection(
        sessionId: 'test-session',
        webSocketUrl: Uri.parse(
          'wss://cloud.example.com/api/v1/sessions/test-session',
        ),
        options: const StreamOptions(),
      ),
      token: 'test-session-token',
      media: media,
      dialer: (uri, token) async => socket,
    );
    unawaited(remote.start());
    await flush();
    socket.incoming.add(jsonEncode(info));
    await flush();
    socket.incoming.add(idr());
    await flush();
    List<String> pings() => [
      for (final event in socket.sent)
        if (event['type'] == 'ping') event['id'] as String,
    ];
    // Pictures keep coming and every ping is answered.
    var answered = 0;
    Future<void> run(int ms) async {
      final end = DateTime.now().add(Duration(milliseconds: ms));
      while (DateTime.now().isBefore(end)) {
        socket.incoming.add(idr());
        for (final id in pings().skip(answered)) {
          socket.incoming.add(jsonEncode({'type': 'pong', 'id': id}));
          answered++;
        }
        await Future<void>.delayed(const Duration(milliseconds: 100));
      }
    }

    await run(2200);
    expect(media.losslessTiles, isTrue);
    expect(media.losslessKeep, isFalse);
    expect(pings().last, matches(RegExp(r'^lt1-m\d+$')));
    poisoned = true;
    await run(2200);
    final asked = pings().where((id) => id.startsWith('lt1-mr')).toList();
    expect(asked, hasLength(1), reason: pings().join(' '));
    expect(
      asked.single,
      matches(RegExp(r'^lt1-mr\d+$')),
      reason: 'a restart numbered from packet 1',
    );
    // An engine that takes such packets says so with its counter.
    rebases = 0;
    await media.stats();
    expect(media.losslessKeep, isTrue);
    await remote.close();
    media.dispose();
  });

  test('A downscaled start opts in when its engine composites at the source size', () async {
    // Field row: a 1264x1000 desktop the Host encodes at 1088x862.
    final socket = SessionSocket();
    final media = TileMedia(expectedWidth: 1088, expectedHeight: 862);
    final remote = session(socket, media);
    unawaited(remote.start());
    await flush();
    socket.incoming.add(
      jsonEncode({
        ...info,
        'width': 1088,
        'height': 862,
        'sourceWidth': 1264,
        'sourceHeight': 1000,
      }),
    );
    await flush();
    socket.incoming.add(idr());
    await flush();
    expect(remote.closed, isFalse);
    expect(remote.width, 1088);
    expect(remote.sourceWidth, 1264);
    final pings = [
      for (final event in socket.sent)
        if (event['type'] == 'ping') event['id'] as String,
    ];
    expect(pings.single.startsWith(losslessTilesPingPrefix), isTrue);
    await remote.close();
    await media.events.close();
  });

  test('Android: a downscaled start reports its source-size texture', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    const channel = MethodChannel('multitap/remote');
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    Map<String, dynamic> reading = {};
    final starts = <Map<Object?, Object?>>[];
    messenger.setMockMethodCallHandler(channel, (call) async {
      if (call.method == 'start') {
        starts.add(call.arguments as Map<Object?, Object?>);
        return 70;
      }
      if (call.method == 'stats') return reading;
      return null;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    final media = AndroidRemoteMedia();
    // The engine learns the source size with the start (LosslessOutput.plan).
    media.videoConfiguration(3840, 2160, 60, true);
    await media.start(2730, 1536);
    expect(starts.single['width'], 2730);
    expect(starts.single['sourceWidth'], 3840);
    expect(starts.single['sourceHeight'], 2160);
    expect(media.texturePixels(70), isNull, reason: 'nothing reported yet');
    reading = {
      'losslessComposite': true,
      'losslessScaledSource': false,
      'losslessTextureId': 70,
      'losslessTextureWidth': 3840,
      'losslessTextureHeight': 2160,
    };
    await media.stats();
    expect(media.losslessTiles, isTrue);
    expect(media.texturePixels(70), const Size(3840, 2160));
    expect(media.texturePixels(71), isNull, reason: 'another texture');
    // No GPU or memory room for the source size: plain video, no opt-in.
    reading = {'losslessComposite': false};
    await media.stats();
    expect(media.losslessTiles, isFalse);
    expect(media.texturePixels(70), isNull);
    reading = {
      'losslessComposite': true,
      'losslessTextureId': 70,
      'losslessTextureWidth': 3840,
      'losslessTextureHeight': 2160,
    };
    await media.stats();
    await media.stop();
    expect(media.texturePixels(70), isNull);
    media.dispose();
  });

  test('An engine that stops compositing after the opt-in pauses the tiles (lt0-)', () async {
    final socket = SessionSocket(), media = SwitchingTileMedia();
    final remote = session(socket, media);
    unawaited(remote.start());
    await flush();
    socket.incoming.add(jsonEncode(info));
    await flush();
    socket.incoming.add(idr());
    await flush();
    List<String> pings() => [
      for (final event in socket.sent)
        if (event['type'] == 'ping') event['id'] as String,
    ];
    expect(pings().single.startsWith(losslessTilesPingPrefix), isTrue);
    socket.incoming.add(jsonEncode({'type': 'pong', 'id': pings().last}));
    await flush();
    media.composite = false;
    await Future<void>.delayed(const Duration(milliseconds: 1050));
    expect(pings().last.startsWith(losslessTilesPausePrefix), isTrue);
    socket.incoming.add(jsonEncode({'type': 'pong', 'id': pings().last}));
    await flush();
    media.composite = true;
    await Future<void>.delayed(const Duration(milliseconds: 1050));
    expect(pings().last.startsWith(losslessTilesPingPrefix), isTrue);
    await remote.close();
    await media.events.close();
  });

  test('An engine that takes moves marks its opt-in (lt1-m); the others keep lt1-', () async {
    for (final moves in [true, false]) {
      final socket = SessionSocket();
      final media = moves ? MoveMedia() : TileMedia();
      final remote = session(socket, media);
      unawaited(remote.start());
      await flush();
      socket.incoming.add(jsonEncode(info));
      await flush();
      socket.incoming.add(idr());
      await flush();
      final id =
          socket.sent.firstWhere((event) => event['type'] == 'ping')['id']
              as String;
      // A Host without moves reads the tiles-v1 opt-in in either.
      expect(id.startsWith(losslessTilesPingPrefix), isTrue);
      expect(
        RegExp(
          moves ? r'^lt1-m\d+$' : r'^lt1-\d+$',
        ).hasMatch(id),
        isTrue,
        reason: id,
      );
      // The pong still matches: the round trip is measured.
      socket.incoming.add(jsonEncode({'type': 'pong', 'id': id}));
      await flush();
      await remote.close();
      await media.events.close();
    }
  });

  // Field case 2026-11-20: over UDP a lost tile packet poisoned the engine's
  // tiles; the screen stayed plain video while the Host counted every tile.
  test('Poisoned tiles ask the Host to start them again (lt1-mr), at most every '
      '3 s, and stop asking once restarted', () async {
    final socket = SessionSocket(), media = PoisonedMoveMedia();
    final remote = session(socket, media);
    unawaited(remote.start());
    await flush();
    socket.incoming.add(jsonEncode(info));
    await flush();
    socket.incoming.add(idr());
    await flush();
    List<String> pings() => [
      for (final event in socket.sent)
        if (event['type'] == 'ping') event['id'] as String,
    ];
    Future<void> answer() async {
      socket.incoming.add(jsonEncode({'type': 'pong', 'id': pings().last}));
      await flush();
    }

    // Pictures keep coming (a session without them ends) and every ping is answered.
    Future<void> run(int ms) async {
      final end = DateTime.now().add(Duration(milliseconds: ms));
      while (DateTime.now().isBefore(end)) {
        socket.incoming.add(idr());
        await Future<void>.delayed(const Duration(milliseconds: 200));
        await answer();
      }
    }

    await answer();
    // Healthy tiles: plain opt-ins only.
    await run(1050);
    expect(pings().every((id) => RegExp(r'^lt1-m\d+$').hasMatch(id)), isTrue);
    expect(remote.losslessResyncs, 0);
    // Poisoned: the next ping asks again, the moves mark first.
    media.poisoned = true;
    await run(2100);
    final asked = pings().where((id) => id.startsWith('lt1-mr')).toList();
    expect(asked, hasLength(1), reason: pings().join(' '));
    expect(RegExp(r'^lt1-mr\d+$').hasMatch(asked.single), isTrue);
    expect(asked.single.length, lessThanOrEqualTo(64));
    expect(remote.losslessResyncs, 1);
    // Still poisoned 1 s later: not again yet (one request per 3 s).
    await run(1050);
    expect(pings().where((id) => id.startsWith('lt1-mr')), hasLength(1));
    // Still poisoned after 3 s: asked once more.
    await run(3100);
    expect(pings().where((id) => id.startsWith('lt1-mr')), hasLength(2));
    // Still poisoned: the next wait is twice as long (6 s), so none 2.5 s on
    // (without the doubling one would come about 3 s after the last).
    await run(2500);
    expect(pings().where((id) => id.startsWith('lt1-mr')), hasLength(2));
    // The Host restarted the source: no more requests, the count is reported.
    media
      ..poisoned = false
      ..restarts = 1;
    await run(4200);
    expect(pings().where((id) => id.startsWith('lt1-mr')), hasLength(2));
    expect(remote.losslessResyncs, 2);
    expect(remote.losslessRestarts, 1);
    // 마우스 잠금 pauses: a poisoned engine does not ask while paused.
    media.poisoned = true;
    remote.pauseLosslessTiles(true);
    await flush();
    await answer();
    await run(4200);
    expect(pings().where((id) => id.startsWith('lt1-mr')), hasLength(2));
    expect(pings().last.startsWith(losslessTilesPausePrefix), isTrue);
    await remote.close();
    await media.events.close();
  }, timeout: const Timeout(Duration(seconds: 60)));

  // tiles-keep-v1: the mark comes last, so a Host that does not know it reads
  // the opt-in, the moves and the restart request as before.
  test('An engine that keeps tiles through a loss says so last in its opt-in '
      '(lt1-mk, lt1-mrk, lt1-k), never in a pause', () async {
    final socket = SessionSocket(), media = KeepMedia();
    final remote = session(socket, media);
    unawaited(remote.start());
    await flush();
    socket.incoming.add(jsonEncode(info));
    await flush();
    socket.incoming.add(idr());
    await flush();
    List<String> pings() => [
      for (final event in socket.sent)
        if (event['type'] == 'ping') event['id'] as String,
    ];
    Future<void> answer() async {
      socket.incoming.add(jsonEncode({'type': 'pong', 'id': pings().last}));
      await flush();
    }

    Future<void> run(int ms) async {
      final end = DateTime.now().add(Duration(milliseconds: ms));
      while (DateTime.now().isBefore(end)) {
        socket.incoming.add(idr());
        await Future<void>.delayed(const Duration(milliseconds: 200));
        await answer();
      }
    }

    await answer();
    await run(1050);
    expect(pings().length, greaterThan(1));
    expect(
      pings().every((id) => RegExp(r'^lt1-mk\d+$').hasMatch(id)),
      isTrue,
      reason: pings().join(' '),
    );
    // The pong of a marked ping is still its own: the round trip is measured.
    expect(remote.losslessRebases, isNull);
    // What the engine counted reaches the session.
    media.rebases = 3;
    // Poisoned all the same (a lost packet whose answer was lost too): the restart request keeps the mark.
    media.poisoned = true;
    await run(2100);
    final asked = pings().where((id) => id.startsWith('lt1-mr')).toList();
    expect(asked, hasLength(1), reason: pings().join(' '));
    expect(RegExp(r'^lt1-mrk\d+$').hasMatch(asked.single), isTrue);
    expect(asked.single.length, lessThanOrEqualTo(64));
    expect(remote.losslessRebases, 3);
    media.poisoned = false;
    // A pause carries no mark; the opt-in after it does again.
    final before = pings().length;
    remote.pauseLosslessTiles(true);
    await flush();
    await answer();
    await run(1050);
    final paused = pings().sublist(before);
    expect(paused, isNotEmpty);
    expect(
      paused.every((id) => RegExp(r'^lt0-\d+$').hasMatch(id)),
      isTrue,
      reason: paused.join(' '),
    );
    remote.pauseLosslessTiles(false);
    await flush();
    await answer();
    expect(RegExp(r'^lt1-mr?k\d+$').hasMatch(pings().last), isTrue, reason: pings().last);
    await remote.close();
    await media.events.close();
  }, timeout: const Timeout(Duration(seconds: 60)));

  test('The keep mark follows the engine: alone after the prefix, absent when '
      'the engine does not keep', () async {
    for (final (media, pattern) in <(SessionMedia, String)>[
      (KeepTileMedia(), r'^lt1-k\d+$'),
      (KeepMedia(keeps: false), r'^lt1-m\d+$'),
      (MoveMedia(), r'^lt1-m\d+$'),
      (TileMedia(), r'^lt1-\d+$'),
    ]) {
      final socket = SessionSocket();
      final remote = session(socket, media);
      unawaited(remote.start());
      await flush();
      socket.incoming.add(jsonEncode(info));
      await flush();
      socket.incoming.add(idr());
      await flush();
      final id =
          socket.sent.firstWhere((event) => event['type'] == 'ping')['id']
              as String;
      expect(id.startsWith(losslessTilesPingPrefix), isTrue);
      expect(RegExp(pattern).hasMatch(id), isTrue, reason: '$id / $pattern');
      await remote.close();
      await media.events.close();
    }
  });

  test('An engine that cannot start its tiles over never asks for it', () async {
    final socket = SessionSocket(),
        media = PoisonedMoveMedia(takesRestarts: false)..poisoned = true;
    final remote = session(socket, media);
    unawaited(remote.start());
    await flush();
    socket.incoming.add(jsonEncode(info));
    await flush();
    socket.incoming.add(idr());
    for (var n = 0; n < 4; ++n) {
      await Future<void>.delayed(const Duration(milliseconds: 1050));
      final last = socket.sent.lastWhere((event) => event['type'] == 'ping');
      socket.incoming.add(jsonEncode({'type': 'pong', 'id': last['id']}));
      await flush();
    }
    final ids = [
      for (final event in socket.sent)
        if (event['type'] == 'ping') event['id'] as String,
    ];
    expect(ids.length, greaterThan(2));
    expect(ids.any((id) => id.startsWith('lt1-mr')), isFalse, reason: ids.join(' '));
    expect(remote.losslessResyncs, 0);
    await remote.close();
    await media.events.close();
  });

  test('A media that never composited sends plain pings', () async {
    final socket = SessionSocket(), media = SwitchingTileMedia()
      ..composite = false;
    final remote = session(socket, media);
    unawaited(remote.start());
    await flush();
    socket.incoming.add(jsonEncode(info));
    await flush();
    socket.incoming.add(idr());
    await Future<void>.delayed(const Duration(milliseconds: 1050));
    final ids = [
      for (final event in socket.sent)
        if (event['type'] == 'ping') event['id'] as String,
    ];
    expect(ids, isNotEmpty);
    expect(ids.every((id) => !id.startsWith('lt')), isTrue);
    await remote.close();
    await media.events.close();
  });

  test('A tile packet reaches the native engine unchanged as ordinary non-key video', () async {
    final socket = SessionSocket(), media = TileMedia();
    final remote = session(socket, media);
    unawaited(remote.start());
    await flush();
    socket.incoming.add(jsonEncode(info));
    await flush();
    socket.incoming.add(idr());
    socket.incoming.add(tiles());
    await flush();
    expect(remote.closed, isFalse);
    expect(media.packets, hasLength(2));
    expect(media.packets.last, tiles());
    await remote.close();
    await media.events.close();
  });

  test('Track streams accept tile packets between strictly increasing video timestamps', () {
    final stream = configured();
    expect(stream.accept(packet(0, pts: 100), 0), isTrue);
    // The host sends a tile packet at pts T-1 before its video frame T.
    final payload = [84, 83, 76, 49, 128, 2, 104, 1, 1, 0, 0, 0];
    final tile = Uint8List(28 + payload.length)
      ..setRange(0, 28, packet(0, pts: 199, key: false))
      ..setRange(28, 28 + payload.length, payload);
    ByteData.sublistView(tile).setUint32(24, payload.length, Endian.little);
    expect(stream.accept(tile, 1), isTrue);
    expect(stream.accept(packet(0, pts: 200, key: false), 2), isTrue);
    expect(
      () => stream.accept(packet(0, pts: 200, key: false), 3),
      throwsFormatException,
    );
  });
}
