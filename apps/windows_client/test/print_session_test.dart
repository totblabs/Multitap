// print-v1 on the client: the broker grant (only after a request, stream
// sessions only, the session's own print URL), the connect request only toward
// an advertising inventory, the print socket over a real loopback WebSocket
// (in-order chunks, acknowledgements, digest, cancel, refusals, revocation and
// cleanup of every received file), and the print dialog (printer choice,
// remembered printer, copies, save, failure). No printer of this PC is used.
import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math';

import 'package:crypto/crypto.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_print.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/native_print.dart';
import 'package:multitap_client/data/print_session.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/keyboard_start.dart';
import 'package:multitap_client/ui/print_dialog.dart';
import 'package:multitap_client/ui/print_progress_notice.dart';

import 'power_api_test.dart' show ApiClient;

const _origin = 'https://fixture.invalid';
const _session = 'print-session';
Map<String, dynamic> _desktop(Map<String, Object> capabilities) => {
  'id': 'pve-149',
  'name': 'TESTER',
  'kind': 'vm',
  'description': '',
  'os': 'Windows',
  'status': 'ready',
  'canConnect': true,
  'host': {'connected': true, 'capabilities': capabilities},
};
Map<String, dynamic> _connected({bool granted = false}) => {
  'sessionId': _session,
  'webSocketUrl': 'wss://fixture.invalid/api/v1/sessions/$_session',
  'mode': 'stream',
  'options': const StreamOptions().toJson(),
  if (granted) ...{
    'printProtocol': 'print-v1',
    'printWebSocketUrl':
        'wss://fixture.invalid/api/v1/sessions/$_session/print',
  },
};

/// The relay's side of one print socket, on a real loopback WebSocket.
class FakeRelay {
  late final HttpServer server;
  WebSocket? peer;
  final received = <Map<String, dynamic>>[];
  final _arrivals = StreamController<Map<String, dynamic>>.broadcast();
  final _connected = Completer<WebSocket>();

  Future<void> start() async {
    server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
    server.listen((request) async {
      expect(
        request.headers.value(HttpHeaders.authorizationHeader),
        'Bearer print-token',
      );
      final socket = await WebSocketTransformer.upgrade(request);
      peer = socket;
      _connected.complete(socket);
      socket.listen((message) {
        final value = jsonDecode(message as String) as Map<String, dynamic>;
        received.add(value);
        _arrivals.add(value);
      }, onDone: () {});
    });
  }

  Future<WebSocket> get connected => _connected.future;
  void send(Map<String, Object?> value) => peer!.add(jsonEncode(value));
  Future<Map<String, dynamic>> next(bool Function(Map<String, dynamic>) test) {
    final index = received.indexWhere(test);
    if (index >= 0) return Future.value(received.removeAt(index));
    return _arrivals.stream
        .firstWhere(test)
        .then((value) {
          received.remove(value);
          return value;
        })
        .timeout(const Duration(seconds: 5));
  }

  Future<void> close() async {
    await peer?.close();
    await server.close(force: true);
    await _arrivals.close();
  }
}

Map<String, Object?> _ready({
  int chunk = 1024,
  int window = 2,
  int max = 1 << 20,
}) => {
  'type': 'print.ready',
  'sessionId': _session,
  'protocol': 'print-v1',
  'limits': {'chunkBytes': chunk, 'windowChunks': window, 'maxJobBytes': max},
};

Future<void> _until(bool Function() done) async {
  for (var i = 0; i < 400 && !done(); i++) {
    await Future<void>.delayed(const Duration(milliseconds: 10));
  }
  expect(done(), isTrue);
}

List<int> _bytes(int length, int seed) {
  final random = Random(seed);
  return List.generate(length, (_) => random.nextInt(256));
}

void main() {
  test('the broker grant is exact and only follows a request', () {
    final origin = Uri.parse(_origin);
    final granted = BrokerConnection.fromJson(
      _connected(granted: true),
      origin,
      requestedPrint: true,
    );
    expect(
      granted.printWebSocketUrl.toString(),
      'wss://fixture.invalid/api/v1/sessions/$_session/print',
    );
    expect(
      BrokerConnection.fromJson(_connected(), origin).printWebSocketUrl,
      isNull,
    );
    expect(
      BrokerConnection.fromJson(
        _connected(),
        origin,
        requestedPrint: true,
      ).printWebSocketUrl,
      isNull,
      reason: 'requested from a denied or released Host: an ordinary session',
    );
    for (final (data, requested) in [
      (_connected(granted: true), false),
      ({..._connected(granted: true), 'printProtocol': 'print-v2'}, true),
      ({..._connected(), 'printProtocol': 'print-v1'}, true),
      (
        {
          ..._connected(),
          'printWebSocketUrl':
              'wss://fixture.invalid/api/v1/sessions/$_session/print',
        },
        true,
      ),
      (
        {
          ..._connected(granted: true),
          'printWebSocketUrl':
              'wss://other.invalid/api/v1/sessions/$_session/print',
        },
        true,
      ),
      (
        {
          ..._connected(granted: true),
          'printWebSocketUrl':
              'wss://fixture.invalid/api/v1/sessions/other/print',
        },
        true,
      ),
      (
        {
          ..._connected(granted: true),
          'printWebSocketUrl':
              'wss://fixture.invalid/api/v1/sessions/$_session/print?x=1',
        },
        true,
      ),
    ]) {
      expect(
        () => BrokerConnection.fromJson(
          data,
          origin,
          requestedPrint: requested,
        ),
        throwsA(isA<BrokerException>()),
        reason: '$data',
      );
    }
    expect(
      BrokerDesktop.fromJson(_desktop({'printProtocol': 'print-v1'})).print,
      isTrue,
    );
    expect(BrokerDesktop.fromJson(_desktop({})).print, isFalse);
    // Why the VM cannot print / share folders: only the two fixed reasons.
    for (final reason in [
      'print_spooler_unavailable',
      'print_driver_unavailable',
    ]) {
      expect(
        BrokerDesktop.fromJson(_desktop({'printUnavailableReason': reason}))
            .printUnavailable,
        reason,
      );
    }
    expect(
      BrokerDesktop.fromJson(_desktop({'printUnavailableReason': 'anything'}))
          .printUnavailable,
      isNull,
    );
    expect(BrokerDesktop.fromJson(_desktop({})).printUnavailable, isNull);
    expect(
      BrokerDesktop.fromJson(
        _desktop({'driveUnavailableReason': 'drive_webclient_unavailable'}),
      ).driveUnavailable,
      'drive_webclient_unavailable',
    );
    expect(
      BrokerDesktop.fromJson(_desktop({'driveUnavailableReason': 'other'}))
          .driveUnavailable,
      isNull,
    );
    expect(
      BrokerDesktop.fromJson(_desktop({'printProtocol': 'print-v2'})).print,
      isFalse,
    );
  });

  test(
    'HTTP: requested only by a printing client from an advertising inventory',
    () async {
      Future<(Map, BrokerConnection)> run(
        Map<String, Object> caps,
        Map<String, dynamic> reply, {
        bool requestPrint = true,
      }) async {
        final client = ApiClient()
          ..responses.add((
            200,
            {
              'desktops': [_desktop(caps)],
            },
          ))
          ..responses.add((200, reply));
        final api = HttpBrokerApi(
          origin: Uri.parse(_origin),
          client: client,
          requestPrint: requestPrint,
        );
        await api.desktops('fixture');
        final connection = await api.connect('fixture', 'pve-149');
        return (
          jsonDecode(client.requests.last.body.toString()) as Map,
          connection,
        );
      }

      const released = {'service': true, 'streaming': true};
      final legacy = await run(released, _connected());
      expect(legacy.$1.containsKey('printProtocol'), isFalse);
      expect(legacy.$2.printWebSocketUrl, isNull);
      const capable = {...released, 'printProtocol': 'print-v1'};
      final printing = await run(capable, _connected(granted: true));
      expect(printing.$1['printProtocol'], 'print-v1');
      expect(printing.$2.printWebSocketUrl, isNotNull);
      final other = await run(capable, _connected(), requestPrint: false);
      expect(other.$1.containsKey('printProtocol'), isFalse);
      // A released broker's preflight refusal: retried without the field.
      final client = ApiClient()
        ..responses.add((
          200,
          {
            'desktops': [_desktop(capable)],
          },
        ))
        ..responses.add((
          400,
          {
            'error': {'code': 'unexpected_field'},
          },
        ))
        ..responses.add((200, _connected()));
      final api = HttpBrokerApi(
        origin: Uri.parse(_origin),
        client: client,
        requestPrint: true,
      );
      await api.desktops('fixture');
      final retried = await api.connect('fixture', 'pve-149');
      expect(
        (jsonDecode(client.requests.last.body.toString()) as Map).containsKey(
          'printProtocol',
        ),
        isFalse,
      );
      expect(retried.printWebSocketUrl, isNull);
    },
  );

  group('print socket', () {
    late FakeRelay relay;
    late Directory storage;
    late PrintSession session;

    setUp(() async {
      relay = FakeRelay();
      await relay.start();
      storage = await Directory.systemTemp.createTemp('multitap-print-test-');
      session = PrintSession(
        url: Uri.parse('wss://fixture.invalid/api/v1/sessions/$_session/print'),
        token: 'print-token',
        sessionId: _session,
        storage: storage,
        dialer: (_, token) => WebSocket.connect(
          'ws://127.0.0.1:${relay.server.port}/print',
          headers: {HttpHeaders.authorizationHeader: 'Bearer $token'},
        ),
      );
    });
    tearDown(() async {
      await session.close();
      await relay.close();
      if (await storage.exists()) await storage.delete(recursive: true);
    });

    Future<void> open() async {
      final started = session.start();
      await relay.connected;
      relay.send(_ready());
      await started;
      expect(session.ready, isTrue);
    }

    Future<List<int>> transfer(
      String id,
      List<int> pdf, {
      String title = '보고서.docx',
      int chunk = 1024,
      bool whole = true,
    }) async {
      relay.send({
        'type': 'print.job',
        'jobId': id,
        'format': 'pdf',
        'size': pdf.length,
        'title': title,
      });
      var offset = 0;
      while (offset < pdf.length) {
        final end = min(offset + chunk, pdf.length);
        relay.send({
          'type': 'print.chunk',
          'jobId': id,
          'offset': offset,
          'data': base64.encode(pdf.sublist(offset, end)),
        });
        offset = end;
        // The last piece is acknowledged once the whole document is verified.
        if (end == pdf.length) break;
        final ack = await relay.next(
          (v) => v['type'] == 'print.ack' && v['jobId'] == id,
        );
        expect(ack, {'type': 'print.ack', 'jobId': id, 'offset': end});
      }
      expect(
        relay.received.where(
          (v) => v['type'] == 'print.ack' && v['jobId'] == id,
        ),
        isEmpty,
      );
      relay.send({
        'type': 'print.end',
        'jobId': id,
        'sha256': sha256.convert(pdf).toString(),
      });
      if (!whole) return pdf;
      expect(
        await relay.next((v) => v['type'] == 'print.ack' && v['jobId'] == id),
        {'type': 'print.ack', 'jobId': id, 'offset': pdf.length},
      );
      return pdf;
    }

    // print-hold-v1: the channel is lost and the session's next one follows.
    Future<void> lose([String reason = 'print_transport_closed']) async {
      relay.send({'type': 'print.error', 'reason': reason});
      await _until(() => session.closed);
      await pumpEventQueue();
    }

    var dials = 0;
    Future<void> next({bool queue = true}) async {
      final previous = session, lost = relay;
      relay = FakeRelay();
      await relay.start();
      final fresh = relay;
      session = PrintSession(
        url: previous.url,
        token: 'print-token',
        sessionId: _session,
        folderName: '$_session-r${++dials}',
        storage: storage,
        resendTimeout: const Duration(milliseconds: 300),
        dialer: (_, token) => WebSocket.connect(
          'ws://127.0.0.1:${fresh.server.port}/print',
          headers: {HttpHeaders.authorizationHeader: 'Bearer $token'},
        ),
      )..inherit(previous);
      await lost.close();
      await open();
      if (queue) {
        relay.send({'type': 'print.queue', 'state': 'ready'});
        await _until(() => session.queueReady);
      }
    }

    test('print-hold: waiting documents go on to the next channel, are finished there without a word to its Host, and leave no folder', () async {
      await open();
      final shown = await transfer('shown', _bytes(1500, 1));
      final second = await transfer('second', _bytes(1200, 2));
      await transfer('third', _bytes(50, 3));
      final held = session.pending.first, old = session;
      session.hold(held);
      await lose();
      expect(old.pending, isEmpty);
      expect(old.waiting, 2);
      expect(old.lostDocuments, 0);
      // A dial that fails keeps them, too.
      await next(queue: false);
      expect(session.pending.map((d) => d.jobId), ['second', 'third']);
      await lose('print_stream_away');
      await next();
      expect(session.pending.map((d) => d.jobId), ['second', 'third']);
      expect(await held.file.readAsBytes(), shown);
      expect(await session.pending.first.file.readAsBytes(), second);
      // The Host did not hear that one had arrived: it comes again, declined.
      relay.send({
        'type': 'print.job',
        'jobId': 'second',
        'format': 'pdf',
        'size': second.length,
        'title': 'x',
      });
      expect(await relay.next((v) => v['type'] == 'print.cancel'), {
        'type': 'print.cancel',
        'jobId': 'second',
      });
      await transfer('new', _bytes(40, 4));
      expect(session.pending, hasLength(3));
      expect(session.skipped, isNull);
      for (final document in List.of(session.pending)) {
        await session.finish(document, PrintOutcome.printed);
        expect(await document.file.exists(), isFalse);
      }
      expect(
        await relay.next((v) => v['type'] == 'print.result'),
        {'type': 'print.result', 'jobId': 'new', 'result': 'printed'},
      );
      expect(relay.received, isEmpty);
      final first = Directory(
        '${storage.path}${Platform.pathSeparator}$_session',
      );
      expect(first.existsSync(), isTrue, reason: 'one is still shown');
      await old.finish(held, PrintOutcome.saved);
      expect(first.existsSync(), isFalse);
      await session.close();
      expect(storage.listSync(), isEmpty);
    });

    test('print-hold: an interrupted document that comes again is whole and says nothing; one that does not is said once', () async {
      await open();
      Future<void> interrupted(String id) async {
        relay.send({
          'type': 'print.job',
          'jobId': id,
          'format': 'pdf',
          'size': 5000,
          'title': '',
        });
        relay.send({
          'type': 'print.chunk',
          'jobId': id,
          'offset': 0,
          'data': base64.encode(_bytes(1024, 4)),
        });
        await relay.next((v) => v['type'] == 'print.ack');
        await lose();
        expect(session.lostDocuments, 0);
        expect(session.receiving, isFalse);
      }

      await interrupted('half');
      await next();
      final whole = await transfer('half', _bytes(5000, 5));
      expect(await session.pending.single.file.readAsBytes(), whole);
      await Future<void>.delayed(const Duration(milliseconds: 400));
      expect(session.skipped, isNull);
      // Never again: the printer is ready and nothing comes.
      await interrupted('gone');
      await next();
      expect(session.skipped, isNull);
      await _until(() => session.skipped != null);
      expect(session.skipped, 'print_job_failed');
      session.clearSkipped();
      await Future<void>.delayed(const Duration(milliseconds: 400));
      expect(session.skipped, isNull, reason: 'said once');
      // Another document comes first: the interrupted one is not behind it.
      await interrupted('gone2');
      await next();
      await transfer('later', _bytes(10, 6));
      expect(session.skipped, 'print_job_failed');
      session.clearSkipped();
      // The VM cannot make the printer any more.
      await interrupted('gone3');
      await next(queue: false);
      relay.send({
        'type': 'print.queue',
        'state': 'unavailable',
        'reason': 'print_setup_failed',
      });
      await _until(() => session.skipped != null);
      expect(session.pending.map((d) => d.jobId), ['half', 'later']);
    });

    test('print-hold: without a next channel the documents are counted as lost and deleted, at the end of the session, too', () async {
      await open();
      await transfer('one', _bytes(10, 1));
      await transfer('two', _bytes(10, 2));
      await lose();
      final counted = session.abandon();
      expect(session.lostDocuments, 2, reason: 'counted at once');
      await counted;
      expect(session.waiting, 0);
      expect(storage.listSync(), isEmpty);
      await session.abandon();
      expect(session.lostDocuments, 2);
      await next();
      expect(session.pending, isEmpty);
      await transfer('three', _bytes(10, 3));
      await lose();
      await session.close();
      expect(session.lostDocuments, 1);
      expect(storage.listSync(), isEmpty);
      // A revoked permission keeps nothing.
      await next();
      await transfer('four', _bytes(10, 4));
      await lose('print_policy_changed');
      expect(session.waiting, 0);
      expect(session.lostDocuments, 1);
      await _until(() => storage.listSync().isEmpty);
    });

    test('what closing would delete: the documents that wait and the one on its way, also while that one has to come again', () async {
      Future<void> begin(String id) async {
        relay.send({
          'type': 'print.job',
          'jobId': id,
          'format': 'pdf',
          'size': 5000,
          'title': '',
        });
        relay.send({
          'type': 'print.chunk',
          'jobId': id,
          'offset': 0,
          'data': base64.encode(_bytes(1024, 4)),
        });
        await relay.next((v) => v['type'] == 'print.ack');
      }

      await open();
      expect(session.unprinted, 0);
      await begin('first');
      expect((session.waiting, session.unprinted), (0, 1));
      relay.send({'type': 'print.cancel', 'jobId': 'first'});
      await _until(() => !session.receiving);
      expect(session.unprinted, 0);
      await transfer('second', _bytes(100, 2));
      expect((session.waiting, session.unprinted), (1, 1));
      await begin('third');
      expect((session.waiting, session.unprinted), (1, 2));
      // The printer's channel is lost: the third comes again, first of all.
      await lose();
      expect(session.receiving, isFalse);
      expect((session.waiting, session.unprinted), (1, 2));
      await next(queue: false);
      expect((session.waiting, session.unprinted), (1, 2));
      // It does not: said once, and nothing is left of it.
      relay.send({'type': 'print.queue', 'state': 'ready'});
      await _until(() => session.skipped != null);
      expect(session.unprinted, 1);
      await session.finish(session.pending.single, PrintOutcome.printed);
      expect(session.unprinted, 0);
    });

    for (final phase in ['open', 'write', 'close']) {
      test('ending the session during PDF $phase joins the receiver', () async {
        final io = _PrintIo(phase);
        var returned = false, lateChanges = 0, lateOffers = 0;
        session.addListener(() {
          if (returned) lateChanges++;
          if (session.closed && session.pending.isNotEmpty) lateOffers++;
        });
        await IOOverrides.runWithIOOverrides(() async {
          await open();
          final data = _bytes(128, 92);
          relay.send({
            'type': 'print.job',
            'jobId': 'slow',
            'format': 'pdf',
            'size': data.length,
            'title': 'delayed',
          });
          relay.send({
            'type': 'print.chunk',
            'jobId': 'slow',
            'offset': 0,
            'data': base64.encode(data),
          });
          relay.send({
            'type': 'print.end',
            'jobId': 'slow',
            'sha256': sha256.convert(data).toString(),
          });
          await io.blocked.future.timeout(const Duration(seconds: 4));
          expect(session.unprinted, 1);
          final stopped = session.close().then((_) {
            returned = true;
          });
          await pumpEventQueue();
          final tooEarly = returned;
          io.release.complete();
          await stopped.timeout(const Duration(seconds: 5));
          await pumpEventQueue();
          expect(session.closed, isTrue);
          expect(
            tooEarly,
            isFalse,
            reason: 'close returned while a file operation was outstanding',
          );
          expect(session.receiving, isFalse);
          expect(session.pending, isEmpty);
          expect(session.lostDocuments, 1);
          expect(lateOffers, 0);
          expect(lateChanges, 0);
          expect(io.opens, 1);
          expect(io.closes, 1);
          expect(storage.listSync(), isEmpty);
          expect(
            relay.received.where((m) => m['type'] == 'print.result'),
            isEmpty,
          );
        }, io);
      });
    }
    test(
      'a replacement print channel keeps its document when a late PDF closes',
      () async {
        final io = _PrintIo('close');
        await IOOverrides.runWithIOOverrides(open, io);
        await transfer('same-job', _bytes(78, 1), whole: false);
        await io.blocked.future.timeout(const Duration(seconds: 5));
        final stopping = session.close();
        final replacement = FakeRelay();
        await replacement.start();
        final next = PrintSession(
          url: session.url,
          token: 'print-token',
          sessionId: _session,
          folderName: '$_session-new',
          storage: storage,
          dialer: (_, token) => WebSocket.connect(
            'ws://127.0.0.1:${replacement.server.port}/print',
            headers: {HttpHeaders.authorizationHeader: 'Bearer $token'},
          ),
        );
        try {
          final starting = next.start();
          await replacement.connected;
          replacement.send(_ready());
          await starting;
          final data = _bytes(160, 8);
          replacement.send({
            'type': 'print.job',
            'jobId': 'same-job',
            'format': 'pdf',
            'size': data.length,
            'title': 'new',
          });
          replacement.send({
            'type': 'print.chunk',
            'jobId': 'same-job',
            'offset': 0,
            'data': base64.encode(data),
          });
          replacement.send({
            'type': 'print.end',
            'jobId': 'same-job',
            'sha256': sha256.convert(data).toString(),
          });
          await _until(() => next.pending.isNotEmpty);
          io.release.complete();
          await stopping.timeout(const Duration(seconds: 5));
          expect(session.lostDocuments, 1);
          expect(session.pending, isEmpty);
          expect(next.closed, isFalse);
          final document = next.pending.single;
          expect(await document.file.readAsBytes(), data);
          await next.finish(document, PrintOutcome.printed);
          final result = await replacement.next(
            (m) => m['type'] == 'print.result',
          );
          expect(result['result'], 'printed');
          await next.finish(document, PrintOutcome.printed);
          await next.close();
          for (final peer in [relay, replacement]) {
            expect(
              peer.received.where((m) => m['type'] == 'print.result'),
              isEmpty,
            );
          }
        } finally {
          if (!io.release.isCompleted) io.release.complete();
          await next.close();
          await replacement.close();
          await stopping;
        }
      },
    );

    test('a document arrives in order, is verified, waits for the user and is deleted after the choice', () async {
      await open();
      relay.send({'type': 'print.queue', 'state': 'ready'});
      await _until(() => session.queueReady);
      final pdf = [...utf8.encode('%PDF-1.7\n'), ..._bytes(3000, 1)];
      await transfer('job1', pdf);
      await _until(() => session.pending.isNotEmpty);
      final document = session.pending.single;
      expect(document.title, '보고서.docx');
      expect(document.size, pdf.length);
      expect(await document.file.readAsBytes(), pdf);
      expect(document.file.path, startsWith(storage.path));
      expect(document.suggestedName, '보고서.docx.pdf');
      await session.finish(document, PrintOutcome.printed);
      expect(await relay.next((v) => v['type'] == 'print.result'), {
        'type': 'print.result',
        'jobId': 'job1',
        'result': 'printed',
      });
      expect(await document.file.exists(), isFalse);
      expect(session.pending, isEmpty);
      // The end of the session removes its folder.
      final second = [...utf8.encode('%PDF-1.4\n'), ..._bytes(10, 2)];
      await transfer('job2', second, title: '');
      await _until(() => session.pending.isNotEmpty);
      expect(session.pending.single.suggestedName, 'Multitap 인쇄.pdf');
      final kept = session.pending.single.file;
      await session.close();
      expect(await kept.exists(), isFalse);
      expect(
        await Directory('${storage.path}${Platform.pathSeparator}$_session')
            .exists(),
        isFalse,
      );
    });

    test('a digest mismatch is never offered; a cancel deletes the partial file; notices are fixed codes', () async {
      await open();
      relay.send({
        'type': 'print.queue',
        'state': 'unavailable',
        'reason': 'print_name_conflict',
      });
      await _until(() => session.queueReason == 'print_name_conflict');
      final pdf = _bytes(1500, 3);
      relay.send({
        'type': 'print.job',
        'jobId': 'bad',
        'format': 'pdf',
        'size': pdf.length,
        'title': '',
      });
      relay.send({
        'type': 'print.chunk',
        'jobId': 'bad',
        'offset': 0,
        'data': base64.encode(pdf.sublist(0, 1024)),
      });
      relay.send({
        'type': 'print.chunk',
        'jobId': 'bad',
        'offset': 1024,
        'data': base64.encode(pdf.sublist(1024)),
      });
      relay.send({'type': 'print.end', 'jobId': 'bad', 'sha256': '0' * 64});
      expect(await relay.next((v) => v['type'] == 'print.result'), {
        'type': 'print.result',
        'jobId': 'bad',
        'result': 'failed',
      });
      expect(session.pending, isEmpty);
      expect(session.skipped, 'print_job_failed');
      session.clearSkipped();
      relay.send({
        'type': 'print.job',
        'jobId': 'part',
        'format': 'pdf',
        'size': 5000,
        'title': '',
      });
      relay.send({
        'type': 'print.chunk',
        'jobId': 'part',
        'offset': 0,
        'data': base64.encode(_bytes(1024, 4)),
      });
      await relay.next((v) => v['type'] == 'print.ack' && v['jobId'] == 'part');
      relay.send({'type': 'print.cancel', 'jobId': 'part'});
      await _until(() => !session.receiving);
      final folder = Directory(
        '${storage.path}${Platform.pathSeparator}$_session',
      );
      // The session stops receiving first, then closes and deletes the file
      // (print_session.dart _abortReceive): wait for the delete itself. A full
      // run under load once looked before it finished (2026-11-30).
      await _until(() => folder.listSync().whereType<File>().isEmpty);
      expect(
        folder.listSync().whereType<File>(),
        isEmpty,
        reason: 'the partial file is gone',
      );
      // The Host gave the document up: the user is told it will not come.
      await _until(() => session.skipped == 'print_job_failed');
      relay.send({'type': 'print.skipped', 'reason': 'print_job_too_large'});
      await _until(() => session.skipped == 'print_job_too_large');
      // A document above the relay's limit is refused before any byte.
      relay.send({
        'type': 'print.job',
        'jobId': 'huge',
        'format': 'pdf',
        'size': (1 << 20) + 1,
        'title': '',
      });
      expect(await relay.next((v) => v['type'] == 'print.cancel'), {
        'type': 'print.cancel',
        'jobId': 'huge',
      });
      await transfer('after', [...utf8.encode('%PDF-'), 1, 2, 3]);
      await _until(() => session.pending.length == 1);
      expect(session.closed, isFalse);
    });

    test(
      'a broken order ends printing and deletes what was received',
      () async {
        await open();
        final pdf = _bytes(2048, 5);
        await transfer('kept', [...utf8.encode('%PDF-'), ...pdf]);
        await _until(() => session.pending.length == 1);
        final kept = session.pending.single.file;
        relay.send({
          'type': 'print.job',
          'jobId': 'x',
          'format': 'pdf',
          'size': 100,
          'title': '',
        });
        relay.send({
          'type': 'print.chunk',
          'jobId': 'x',
          'offset': 7,
          'data': base64.encode(_bytes(10, 6)),
        });
        await _until(() => session.closed);
        expect(session.error, 'print_out_of_order');
        expect(session.pending, isEmpty);
        await _until(() => !kept.existsSync());
      },
    );

    test(
      'revocation: the relay error closes printing with its reason',
      () async {
        await open();
        await transfer('waiting', [...utf8.encode('%PDF-'), 9, 9]);
        await _until(() => session.pending.length == 1);
        final waiting = session.pending.single.file;
        relay.send({'type': 'print.error', 'reason': 'print_policy_changed'});
        await _until(() => session.closed);
        expect(session.error, 'print_policy_changed');
        expect(session.pending, isEmpty);
        await _until(() => !waiting.existsSync());
        expect(printCodeMessage('print_policy_changed'), contains('관리자'));
      },
    );

    test('the channel ends while the person is choosing: that document stays until finished, the others are counted as lost', () async {
      await open();
      await transfer('shown', [...utf8.encode('%PDF-'), 1, 2]);
      await transfer('queued', [...utf8.encode('%PDF-'), 3, 4]);
      await _until(() => session.pending.length == 2);
      final shown = session.pending.first, queued = session.pending.last;
      session.hold(shown);
      relay.send({'type': 'print.error', 'reason': 'print_transport_closed'});
      await _until(() => session.closed);
      expect(session.pending, isEmpty);
      await session.abandon();
      expect(session.lostDocuments, 1, reason: 'only the one not on screen');
      // `closed` is set before the shutdown closes the socket and deletes
      // the files, so wait for the deletion itself (a busy PC failed the
      // immediate check, 2026-12-18), then look at the held file: it must
      // outlive the whole shutdown, not only its first step.
      await _until(() => !queued.file.existsSync());
      expect(await shown.file.exists(), isTrue, reason: 'still printable');
      // Printing it afterwards deletes the file and its folder; the Host
      // is gone, so nothing is sent.
      await session.finish(shown, PrintOutcome.printed);
      expect(await shown.file.exists(), isFalse);
      expect(
        await Directory('${storage.path}${Platform.pathSeparator}$_session')
            .exists(),
        isFalse,
      );
    });

    test(
      'a document still arriving when the channel ends counts as lost too',
      () async {
        await open();
        relay.send({
          'type': 'print.job',
          'jobId': 'half',
          'format': 'pdf',
          'size': 5000,
          'title': '',
        });
        relay.send({
          'type': 'print.chunk',
          'jobId': 'half',
          'offset': 0,
          'data': base64.encode(_bytes(1024, 4)),
        });
        await relay.next((v) => v['type'] == 'print.ack');
        relay.send({'type': 'print.error', 'reason': 'print_transport_closed'});
        await _until(() => session.closed);
        await session.abandon();
        expect(session.lostDocuments, 1);
      },
    );

    test('no room to keep a document: it is declined with its own reason, the printer and the next documents stay', () async {
      await open();
      // A file where the session's folder must be: nothing can be stored.
      final blocker = File('${storage.path}${Platform.pathSeparator}$_session');
      await blocker.writeAsString('in the way');
      relay.send({
        'type': 'print.job',
        'jobId': 'nospace',
        'format': 'pdf',
        'size': 100,
        'title': '',
      });
      expect(await relay.next((v) => v['type'] == 'print.cancel'), {
        'type': 'print.cancel',
        'jobId': 'nospace',
      });
      expect(session.skipped, 'print_local_storage_failed');
      expect(session.closed, isFalse, reason: 'not a protocol error');
      expect(printCodeMessage('print_local_storage_failed'), contains('저장 공간'));
      session.clearSkipped();
      await blocker.delete();
      await transfer('next', [...utf8.encode('%PDF-'), 5]);
      await _until(() => session.pending.length == 1);
      expect(session.pending.single.jobId, 'next');
    });

    test('Android silently accepts a ready queue; skipped and lost documents stay actionable', () async {
      await open();
      final notices = <String>[];
      final offers = AndroidPrintOffers(
        bridge: FakeAndroidPrint(),
        onNotice: notices.add,
      )..watch(session);
      addTearDown(offers.dispose);
      relay.send({'type': 'print.queue', 'state': 'ready'});
      await _until(() => session.queueReady);
      expect(notices, isEmpty);
      relay.send({'type': 'print.skipped', 'reason': 'print_job_too_large'});
      await _until(() => notices.length == 1);
      expect(notices.last, printCodeMessage('print_job_too_large'));
      relay.send({'type': 'print.error', 'reason': 'print_transport_closed'});
      await _until(() => notices.length == 2);
      expect(notices.last, contains('연결이 끊겼어요'));
      // The same session never repeats a notice.
      await Future<void>.delayed(const Duration(milliseconds: 50));
      expect(notices, hasLength(2));
    });

    test(
      'Android: each document goes to the system print dialog, one at a time',
      () async {
        await open();
        final bridge = FakeAndroidPrint();
        final offers = AndroidPrintOffers(bridge: bridge)..watch(session);
        addTearDown(offers.dispose);
        await transfer('a1', [...utf8.encode('%PDF-'), 1]);
        await transfer('a2', [...utf8.encode('%PDF-'), 2]);
        await _until(() => bridge.offered.length == 1);
        expect(
          bridge.offered.single,
          'a1',
          reason: 'the second waits for the first',
        );
        bridge.answer.complete(true);
        expect(await relay.next((v) => v['type'] == 'print.result'), {
          'type': 'print.result',
          'jobId': 'a1',
          'result': 'printed',
        });
        await _until(() => bridge.offered.length == 2);
        bridge.answer.complete(false);
        expect(await relay.next((v) => v['type'] == 'print.result'), {
          'type': 'print.result',
          'jobId': 'a2',
          'result': 'cancelled',
        });
        await _until(() => session.pending.isEmpty);
      },
    );

    test(
      'Android native launch failures notify and report failed, not cancelled',
      () async {
        await open();
        final bridge = FakeAndroidPrint();
        final notices = <String>[];
        final offers = AndroidPrintOffers(bridge: bridge, onNotice: notices.add)
          ..watch(session);
        addTearDown(offers.dispose);
        await transfer('native-failure', [...utf8.encode('%PDF-'), 1]);
        await _until(() => bridge.offered.isNotEmpty);
        final file = session.pending.single.file;
        bridge.answer.completeError(
          const AndroidPrintFailure('print_document_invalid'),
        );
        expect(await relay.next((v) => v['type'] == 'print.result'), {
          'type': 'print.result',
          'jobId': 'native-failure',
          'result': 'failed',
        });
        await _until(() => session.pending.isEmpty);
        await _until(() => !file.existsSync());
        expect(notices, ['받은 인쇄 문서를 열지 못했어요. 데스크톱에서 다시 인쇄하세요.']);
        expect(bridge.offered, [
          'native-failure',
        ], reason: 'no silent retry loop');
      },
    );

    test(
      'a late native failure does not notify a different Android session',
      () async {
        await open();
        final bridge = FakeAndroidPrint();
        final notices = <String>[];
        final offers = AndroidPrintOffers(bridge: bridge, onNotice: notices.add)
          ..watch(session);
        addTearDown(offers.dispose);
        await transfer('retired', [...utf8.encode('%PDF-'), 1]);
        await _until(() => bridge.offered.isNotEmpty);
        offers.watch(null);
        bridge.answer.completeError(
          const AndroidPrintFailure('print_unavailable'),
        );
        expect(await relay.next((v) => v['type'] == 'print.result'), {
          'type': 'print.result',
          'jobId': 'retired',
          'result': 'failed',
        });
        expect(notices, isEmpty);
      },
    );

    test('malformed or foreign messages close the channel', () async {
      await open();
      relay.send({
        'type': 'print.job',
        'jobId': 'bad id',
        'format': 'pdf',
        'size': 10,
        'title': '',
      });
      await _until(() => session.closed);
      expect(session.error, 'print_invalid_message');
    });

    testWidgets('the receive notice shows bytes, percent and no guessed ETA', (
      tester,
    ) async {
      await tester.runAsync(() async {
        await open();
        relay.send({
          'type': 'print.job',
          'jobId': 'big',
          'format': 'pdf',
          'size': 512 * 1024,
          'title': '',
        });
        relay.send({
          'type': 'print.chunk',
          'jobId': 'big',
          'offset': 0,
          'data': base64.encode(_bytes(1024, 3)),
        });
        await _until(() => session.receivedBytes == 1024);
      });
      expect(session.receiving, isTrue);
      var now = Duration.zero;
      await tester.pumpWidget(
        MaterialApp(
          theme: buildAppTheme(brightness: Brightness.dark),
          home: Scaffold(
            body: PrintReceiveNotice(printer: session, clock: () => now),
          ),
        ),
      );
      expect(find.text('인쇄 문서를 받는 중'), findsOneWidget);
      expect(find.text('1 KB / 512 KB · 0%'), findsOneWidget);
      expect(
        tester
            .widget<LinearProgressIndicator>(
              find.byKey(const Key('print-receive-bar')),
            )
            .value,
        closeTo(1024 / (512 * 1024), 1e-9),
      );
      // Too early for a trustworthy estimate.
      expect(find.byKey(const Key('print-receive-eta')), findsNothing);
      now = const Duration(seconds: 1);
      await tester.pump(const Duration(milliseconds: 300));
      expect(find.byKey(const Key('print-receive-eta')), findsNothing);
      await tester.pumpWidget(const SizedBox());
    });
  });

  group('dialog', () {
    Future<(Future<PrintOutcome>, FakeLocalPrint)> show(
      WidgetTester tester, {
      List<LocalPrinter> printers = const [
        LocalPrinter('Office'),
        LocalPrinter('Laser', isDefault: true),
      ],
      String? remembered,
      LocalPrintResult printResult = const LocalPrintResult(true, pages: 2),
      LocalPrintResult saveResult = const LocalPrintResult(true),
      Map<String, String> statuses = const {},
      int waiting = 0,
      Completer<void>? listing,
      bool paused = true,
      ValueChanged<Future<void> Function()?>? onRunning,
      ValueChanged<String>? onFailedLater,
    }) async {
      final bridge = FakeLocalPrint(printers, printResult, saveResult)
        ..listing = listing
        ..statuses.addAll(statuses);
      final memory = FakeMemory(remembered);
      late Future<PrintOutcome> outcome;
      await tester.pumpWidget(
        MaterialApp(
          theme: buildAppTheme(brightness: Brightness.dark),
          home: Builder(
            builder: (context) => Scaffold(
              body: TextButton(
                onPressed: () => outcome = showPrintDialog(
                  context,
                  document: PrintDocument(
                    jobId: 'j',
                    title: '분기 보고서',
                    size: 123456,
                    file: File('C:/not-read/job.pdf'),
                  ),
                  machine: 'TESTER',
                  bridge: bridge,
                  memory: memory,
                  waiting: waiting,
                  onRunning: onRunning,
                  onFailedLater: onFailedLater,
                ),
                child: const Text('open'),
              ),
            ),
          ),
        ),
      );
      await tester.tap(find.text('open'));
      // The bar of printers still being listed never comes to rest.
      await (listing == null
          ? tester.pumpAndSettle()
          : tester.pump(const Duration(milliseconds: 300)));
      if (paused) await tester.pump(KeyboardStart.pause);
      return (outcome, bridge);
    }

    // The dialog comes up by itself, a moment after printing on the desktop:
    // nobody has clicked in it yet.
    final windows = TargetPlatformVariant.only(TargetPlatform.windows);
    // An outcome is awaited only once the dialog is gone: with it still open
    // the wait would never end.
    void closed() =>
        expect(find.byKey(const Key('print-dialog')), findsNothing);
    testWidgets('Enter prints without a click before it', (tester) async {
      final (outcome, bridge) = await show(tester);
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pumpAndSettle();
      closed();
      expect(await outcome, PrintOutcome.printed);
      expect(bridge.printed.single.$1, 'Laser');
    }, variant: windows);

    // Someone prints and goes on writing: the words after it are the
    // document's, not an answer to a window that has just come up.
    testWidgets('typing on as the dialog comes up presses nothing in it', (
      tester,
    ) async {
      final (outcome, bridge) = await show(tester, paused: false);
      for (final key in [
        LogicalKeyboardKey.keyA,
        LogicalKeyboardKey.space,
        LogicalKeyboardKey.enter,
        LogicalKeyboardKey.escape,
        LogicalKeyboardKey.enter,
      ]) {
        await tester.sendKeyEvent(key);
        await tester.pump(const Duration(milliseconds: 400));
      }
      expect(find.byKey(const Key('print-dialog')), findsOneWidget);
      expect(bridge.printed, isEmpty);
      await tester.pump(KeyboardStart.pause);
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pumpAndSettle();
      closed();
      expect(await outcome, PrintOutcome.printed);
      expect(bridge.printed, hasLength(1));
    }, variant: windows);

    testWidgets('Esc cancels without a click before it, also while the '
        'printers are listed', (tester) async {
      for (final listing in [null, Completer<void>()]) {
        final (outcome, bridge) = await show(tester, listing: listing);
        await tester.sendKeyEvent(LogicalKeyboardKey.escape);
        await tester.pump();
        await tester.pump(const Duration(milliseconds: 500));
        closed();
        expect(await outcome, PrintOutcome.cancelled);
        expect(bridge.printed, isEmpty);
        listing?.complete();
      }
    }, variant: windows);

    testWidgets('Enter saves where no printer is installed', (tester) async {
      final (outcome, bridge) = await show(tester, printers: const []);
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pumpAndSettle();
      closed();
      expect(await outcome, PrintOutcome.saved);
      expect(bridge.saved, hasLength(1));
    }, variant: windows);

    testWidgets('after a print that failed Enter tries again', (tester) async {
      final (outcome, bridge) = await show(
        tester,
        printResult: const LocalPrintResult(false, code: 'print_failed'),
      );
      bridge.hold = Completer<void>();
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pump();
      // Under way: another Enter neither prints again nor stops it.
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pump(const Duration(milliseconds: 300));
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      expect(bridge.printed, hasLength(1));
      expect(bridge.cancels, 0);
      expect(find.byKey(const Key('print-dialog')), findsOneWidget);
      bridge.hold!.complete();
      await tester.pumpAndSettle();
      expect(find.byKey(const Key('print-error')), findsOneWidget);
      bridge.printResult = const LocalPrintResult(true, pages: 2);
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pumpAndSettle();
      closed();
      expect(await outcome, PrintOutcome.printed);
      expect(bridge.printed, hasLength(2));
    }, variant: windows);

    testWidgets('a button the user went to keeps the keyboard', (tester) async {
      final listing = Completer<void>();
      final (outcome, bridge) = await show(tester, listing: listing);
      await tester.sendKeyEvent(LogicalKeyboardKey.tab);
      await tester.pump();
      final chosen = FocusManager.instance.primaryFocus;
      listing.complete();
      await tester.pumpAndSettle();
      expect(FocusManager.instance.primaryFocus, same(chosen));
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pumpAndSettle();
      closed();
      // PDF로 저장: the first of the stacked buttons that is on by then.
      expect(await outcome, PrintOutcome.saved);
      expect(bridge.printed, isEmpty);
    }, variant: windows);

    testWidgets('after a closed save window Enter does not print', (
      tester,
    ) async {
      final (outcome, bridge) = await show(
        tester,
        saveResult: const LocalPrintResult(false, code: 'print_cancelled'),
      );
      bridge.hold = Completer<void>();
      await tester.tap(find.byKey(const Key('print-save')));
      await tester.pump();
      bridge.hold!.complete();
      await tester.pumpAndSettle();
      expect(find.byKey(const Key('print-dialog')), findsOneWidget);
      bridge.saveResult = const LocalPrintResult(true);
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pumpAndSettle();
      closed();
      expect(await outcome, PrintOutcome.saved);
      expect(bridge.printed, isEmpty);
    }, variant: windows);

    // A focus in a window behind another one would bring that window up over
    // what the user is typing in.
    testWidgets('behind another window the keyboard waits', (tester) async {
      final binding = tester.binding;
      addTearDown(
        () => binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed),
      );
      binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
      final (outcome, _) = await show(tester);
      final dialog = tester.element(find.byKey(const Key('print-dialog')));
      bool inDialog() {
        final focused = FocusManager.instance.primaryFocus?.context;
        var found = false;
        focused?.visitAncestorElements((e) => !(found = identical(e, dialog)));
        return found;
      }

      expect(inDialog(), isFalse);
      binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await tester.pump(KeyboardStart.pause);
      await tester.pumpAndSettle();
      expect(inDialog(), isTrue);
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pumpAndSettle();
      closed();
      expect(await outcome, PrintOutcome.printed);
    }, variant: windows);

    testWidgets(
      'an offline or paused printer is named, never blocks printing, and the warning follows the choice',
      (tester) async {
        final (outcome, bridge) = await show(
          tester,
          statuses: const {
            'Laser': 'print_printer_offline',
            'Office': 'print_printer_attention',
          },
        );
        expect(find.byKey(const Key('print-printer-status')), findsOneWidget);
        expect(
          find.text(printCodeMessage('print_printer_offline')),
          findsOneWidget,
        );
        expect(
          tester
              .widget<FilledButton>(find.byKey(const Key('print-confirm')))
              .onPressed,
          isNotNull,
          reason: 'the job waits in the printer queue; the person decides',
        );
        await tester.tap(find.byKey(const Key('print-printer')));
        await tester.pumpAndSettle();
        await tester.tap(find.text('Office').last);
        await tester.pumpAndSettle();
        expect(
          find.text(printCodeMessage('print_printer_offline')),
          findsNothing,
        );
        expect(
          find.text(printCodeMessage('print_printer_attention')),
          findsOneWidget,
        );
        await tester.tap(find.byKey(const Key('print-printer')));
        await tester.pumpAndSettle();
        await tester.tap(find.text('Laser (기본)').last);
        await tester.pumpAndSettle();
        await tester.tap(find.byKey(const Key('print-confirm')));
        await tester.pumpAndSettle();
        expect(await outcome, PrintOutcome.printed);
        expect(bridge.printed.single.$1, 'Laser');
      },
    );

    testWidgets('a healthy printer shows no warning line', (tester) async {
      await show(tester);
      expect(find.byKey(const Key('print-printer-status')), findsNothing);
    });

    testWidgets(
      'closing the printer\'s own dialog (Print to PDF asks where to save) is a cancel, not an error',
      (tester) async {
        final (outcome, bridge) = await show(
          tester,
          printResult: const LocalPrintResult(false, code: 'print_cancelled'),
        );
        await tester.tap(find.byKey(const Key('print-confirm')));
        await tester.pumpAndSettle();
        expect(find.byKey(const Key('print-dialog')), findsOneWidget);
        expect(find.byKey(const Key('print-error')), findsNothing);
        bridge.printResult = const LocalPrintResult(true, pages: 2);
        await tester.tap(find.byKey(const Key('print-confirm')));
        await tester.pumpAndSettle();
        expect(await outcome, PrintOutcome.printed);
      },
    );

    testWidgets(
      'documents waiting behind this one are counted; the defaults hint is shown',
      (tester) async {
        await show(tester, waiting: 2);
        expect(find.textContaining('대기 2개 더'), findsOneWidget);
        expect(find.textContaining('프린터의 기본 설정을 따라요'), findsOneWidget);
        await tester.tap(find.byKey(const Key('print-cancel')));
        await tester.pumpAndSettle();
      },
    );

    testWidgets('prints on the remembered printer with the chosen copies', (
      tester,
    ) async {
      final (outcome, bridge) = await show(tester, remembered: 'Office');
      expect(find.text('분기 보고서'), findsOneWidget);
      expect(find.textContaining('2페이지'), findsOneWidget);
      expect(
        find.text('Office'),
        findsOneWidget,
        reason: 'the remembered printer, not the default',
      );
      await tester.tap(find.byKey(const Key('print-copies-more')));
      await tester.tap(find.byKey(const Key('print-copies-more')));
      await tester.pump();
      expect(find.text('3'), findsOneWidget);
      await tester.tap(find.byKey(const Key('print-confirm')));
      await tester.pumpAndSettle();
      expect(await outcome, PrintOutcome.printed);
      expect(bridge.printed, [('Office', 3, '분기 보고서')]);
    });

    testWidgets(
      'defaults to the PC default printer; a failure keeps the dialog with its reason',
      (tester) async {
        final (_, bridge) = await show(
          tester,
          printResult: const LocalPrintResult(
            false,
            code: 'print_printer_unavailable',
          ),
        );
        expect(find.text('Laser (기본)'), findsOneWidget);
        await tester.tap(find.byKey(const Key('print-confirm')));
        await tester.pumpAndSettle();
        expect(find.byKey(const Key('print-error')), findsOneWidget);
        expect(
          find.text(printCodeMessage('print_printer_unavailable')),
          findsOneWidget,
        );
        expect(bridge.printed.single.$1, 'Laser');
        await tester.tap(find.byKey(const Key('print-cancel')));
        await tester.pumpAndSettle();
        expect(find.byKey(const Key('print-dialog')), findsNothing);
      },
    );

    testWidgets(
      'without printers: saving only; a closed save dialog keeps this one',
      (tester) async {
        final (outcome, bridge) = await show(
          tester,
          printers: const [],
          saveResult: const LocalPrintResult(false, code: 'print_cancelled'),
        );
        expect(find.byKey(const Key('print-no-printers')), findsOneWidget);
        expect(
          tester
              .widget<FilledButton>(find.byKey(const Key('print-confirm')))
              .onPressed,
          isNull,
        );
        await tester.tap(find.byKey(const Key('print-save')));
        await tester.pumpAndSettle();
        expect(find.byKey(const Key('print-dialog')), findsOneWidget);
        expect(find.byKey(const Key('print-error')), findsNothing);
        bridge.saveResult = const LocalPrintResult(true);
        await tester.tap(find.byKey(const Key('print-save')));
        await tester.pumpAndSettle();
        expect(await outcome, PrintOutcome.saved);
        expect(bridge.saved, ['분기 보고서.pdf', '분기 보고서.pdf']);
      },
    );

    testWidgets('printing shows page progress only after 1.2 s, then done', (
      tester,
    ) async {
      final (outcome, bridge) = await show(tester);
      bridge.hold = Completer<void>();
      await tester.tap(find.byKey(const Key('print-confirm')));
      await tester.pump(const Duration(milliseconds: 300));
      // A short job never flashes a bar.
      expect(find.byKey(const Key('print-progress-bar')), findsNothing);
      expect(find.text('프린터로 보내는 중…'), findsOneWidget);
      bridge.shown = const LocalPrintProgress(3, 20);
      await tester.pump(const Duration(milliseconds: 1000));
      expect(find.text('인쇄 중 · 페이지 3/20'), findsOneWidget);
      final bar = tester.widget<LinearProgressIndicator>(
        find.byKey(const Key('print-progress-bar')),
      );
      expect(bar.value, closeTo(0.15, 1e-9));
      bridge.shown = const LocalPrintProgress(20, 20);
      await tester.pump(const Duration(milliseconds: 300));
      // Every page is with the print control: now the spooler takes over.
      expect(find.text('프린터로 보내는 중…'), findsOneWidget);
      expect(
        tester
            .widget<LinearProgressIndicator>(
              find.byKey(const Key('print-progress-bar')),
            )
            .value,
        isNull,
      );
      bridge.hold!.complete();
      await tester.pumpAndSettle();
      expect(await outcome, PrintOutcome.printed);
    });

    VoidCallback? cancelButton(WidgetTester tester) => tester
        .widget<TextButton>(find.byKey(const Key('print-cancel')))
        .onPressed;
    for (final key in [true, false]) {
      testWidgets(
        '${key ? 'Esc' : '취소'} stops a print that runs, and its document stays for another choice',
        (tester) async {
          final (outcome, bridge) = await show(tester);
          bridge.hold = Completer<void>();
          bridge.page = Completer<void>();
          bridge.shown = const LocalPrintProgress(3, 20);
          await tester.tap(find.byKey(const Key('print-confirm')));
          await tester.pump(const Duration(milliseconds: 1500));
          expect(find.text('인쇄 중 · 페이지 3/20'), findsOneWidget);
          Future<void> cancel() => key
              ? tester.sendKeyEvent(LogicalKeyboardKey.escape)
              : tester.tap(find.byKey(const Key('print-cancel')));
          await cancel();
          await tester.pump();
          expect(bridge.cancels, 1);
          // The page under way still goes out; asking again changes nothing.
          expect(find.text('인쇄를 멈추는 중…'), findsOneWidget);
          expect(cancelButton(tester), isNull);
          await tester.sendKeyEvent(LogicalKeyboardKey.escape);
          await tester.pump(const Duration(milliseconds: 300));
          expect(bridge.cancels, 1);
          bridge.page.complete();
          await tester.pumpAndSettle();
          expect(find.byKey(const Key('print-dialog')), findsOneWidget);
          expect(find.byKey(const Key('print-stopped')), findsOneWidget);
          expect(find.byKey(const Key('print-error')), findsNothing);

          // Printed again whole, as asked for: nothing is left of the line.
          bridge.hold = Completer<void>();
          bridge.printResult = const LocalPrintResult(true, pages: 20);
          await tester.sendKeyEvent(LogicalKeyboardKey.enter);
          await tester.pump(const Duration(milliseconds: 300));
          expect(bridge.printed, hasLength(2));
          expect(find.byKey(const Key('print-stopped')), findsNothing);
          bridge.page = Completer<void>()..complete();
          await cancel();
          await tester.pumpAndSettle();
          expect(find.byKey(const Key('print-stopped')), findsOneWidget);
          // With nothing running it closes the dialog.
          await cancel();
          await tester.pumpAndSettle();
          closed();
          expect(await outcome, PrintOutcome.cancelled);
        },
        variant: windows,
      );
    }

    testWidgets('a stop that comes too late: the print is done, not cancelled', (
      tester,
    ) async {
      final (outcome, bridge) = await show(tester);
      bridge.hold = Completer<void>();
      bridge.late = true;
      await tester.tap(find.byKey(const Key('print-confirm')));
      await tester.pump(const Duration(milliseconds: 100));
      await tester.tap(find.byKey(const Key('print-cancel')));
      await tester.pump();
      await tester.pump();
      expect(bridge.cancels, 1);
      expect(find.text('프린터로 보내는 중…'), findsOneWidget);
      // Every page is out: there is nothing to press for.
      bridge.shown = const LocalPrintProgress(2, 2);
      await tester.pump(const Duration(milliseconds: 300));
      expect(cancelButton(tester), isNull);
      bridge.hold!.complete();
      await tester.pumpAndSettle();
      closed();
      expect(await outcome, PrintOutcome.printed);
    });

    testWidgets('a print that fails after the dialog closed is told once', (
      tester,
    ) async {
      final report = Completer<String>();
      final failed = <String>[];
      final (outcome, _) = await show(
        tester,
        printResult: LocalPrintResult(
          true,
          code: 'print_in_progress',
          pages: 2,
          report: report.future,
        ),
        onFailedLater: failed.add,
      );
      await tester.tap(find.byKey(const Key('print-confirm')));
      await tester.pumpAndSettle();
      closed();
      expect(await outcome, PrintOutcome.printed);
      expect(failed, isEmpty);
      report.complete('print_failed');
      await tester.pump();
      expect(failed, ['print_failed']);
    });

    testWidgets('a window that closes is told how to stop the print', (
      tester,
    ) async {
      final running = <Future<void> Function()?>[];
      final (_, bridge) = await show(tester, onRunning: running.add);
      bridge.hold = Completer<void>();
      await tester.tap(find.byKey(const Key('print-confirm')));
      await tester.pump();
      expect(running, hasLength(1));
      unawaited(running.single!());
      await tester.pumpAndSettle();
      expect(bridge.cancels, 1);
      expect(running, [isNotNull, isNull]);
    });

    testWidgets('a short print finishes without ever showing a bar', (
      tester,
    ) async {
      final (outcome, bridge) = await show(tester);
      bridge.shown = const LocalPrintProgress(1, 2);
      await tester.tap(find.byKey(const Key('print-confirm')));
      await tester.pumpAndSettle();
      expect(await outcome, PrintOutcome.printed);
      expect(find.byKey(const Key('print-progress-bar')), findsNothing);
    });

    testWidgets('a failed print drops the bar and keeps the reason', (
      tester,
    ) async {
      final (_, bridge) = await show(
        tester,
        printResult: const LocalPrintResult(false, code: 'print_failed'),
      );
      bridge.hold = Completer<void>();
      bridge.shown = const LocalPrintProgress(2, 9);
      await tester.tap(find.byKey(const Key('print-confirm')));
      await tester.pump(const Duration(milliseconds: 1500));
      expect(find.byKey(const Key('print-progress-bar')), findsOneWidget);
      bridge.hold!.complete();
      await tester.pumpAndSettle();
      expect(find.byKey(const Key('print-progress-bar')), findsNothing);
      expect(find.byKey(const Key('print-error')), findsOneWidget);
      expect(find.byKey(const Key('print-confirm')), findsOneWidget);
    });
  });
}

// Complete the real disk operation, then delay its result so session
// shutdown can run while the socket receiver is still waiting for it.
final class _PrintIo extends IOOverrides {
  _PrintIo(this.step);
  final String step;
  final blocked = Completer<void>(), release = Completer<void>();
  int opens = 0, closes = 0;
  Future<void> pause(String phase) async {
    if (step != phase || blocked.isCompleted) return;
    blocked.complete();
    await release.future;
  }

  @override
  File createFile(String path) {
    final file = super.createFile(path);
    return path.endsWith('.pdf') ? _DelayedPdf(file, this) : file;
  }
}

class _DelayedPdf extends Fake implements File {
  _DelayedPdf(this.file, this.io);
  final File file;
  final _PrintIo io;
  @override
  File get absolute => file.absolute;
  @override
  Directory get parent => file.parent;
  @override
  String get path => file.path;
  @override
  Future<FileSystemEntity> delete({bool recursive = false}) =>
      file.delete(recursive: recursive);
  @override
  Future<RandomAccessFile> open({FileMode mode = FileMode.read}) async {
    final handle = await file.open(mode: mode);
    io.opens++;
    await io.pause('open');
    return _DelayedHandle(handle, io);
  }
}

class _DelayedHandle extends Fake implements RandomAccessFile {
  _DelayedHandle(this.file, this.io);
  final RandomAccessFile file;
  final _PrintIo io;
  @override
  Future<RandomAccessFile> writeFrom(
    List<int> buffer, [
    int start = 0,
    int? end,
  ]) async {
    await file.writeFrom(buffer, start, end);
    await io.pause('write');
    return this;
  }

  @override
  Future<void> close() async {
    await file.close();
    io.closes++;
    await io.pause('close');
  }
}

class FakeAndroidPrint implements AndroidPrintBridge {
  final offered = <String>[];
  var answer = Completer<bool>();
  @override
  Future<bool> print(PrintDocument document) async {
    expect(await document.file.exists(), isTrue);
    offered.add(document.jobId);
    final result = await answer.future;
    answer = Completer<bool>();
    return result;
  }
}

class FakeMemory extends PrintMemory {
  FakeMemory(this.printer) : super(File('unused-print-memory.json'));
  String? printer;
  @override
  Future<String?> load() async => printer;
  @override
  Future<void> save(String printer) async => this.printer = printer;
}

class FakeLocalPrint implements LocalPrintBridge {
  FakeLocalPrint(this.list, this.printResult, this.saveResult);
  final List<LocalPrinter> list;
  LocalPrintResult printResult, saveResult;
  final printed = <(String, int, String)>[];
  final saved = <String>[];

  /// What the spooler reports per printer name ('' = fine).
  final statuses = <String, String>{};
  @override
  Future<String> status(String printer) async => statuses[printer] ?? '';

  /// When set, print() and save() wait for it; progress() answers [shown].
  Completer<void>? hold;
  LocalPrintProgress? shown;
  @override
  Future<LocalPrintProgress?> progress() async => shown;

  /// A stop ends the held print as cancelled once [page] is out, or changes
  /// nothing where every page was sent already ([late]).
  Completer<void> page = Completer<void>()..complete();
  bool late = false;
  int cancels = 0;
  @override
  Future<void> cancel() async {
    cancels++;
    if (late) return;
    await page.future;
    printResult = const LocalPrintResult(false, code: 'print_cancelled');
    if (hold?.isCompleted == false) hold!.complete();
    // The print's own answer comes first.
    await Future<void>.delayed(Duration.zero);
  }

  /// When set, printers() waits for it.
  Completer<void>? listing;
  @override
  Future<List<LocalPrinter>> printers() async {
    await listing?.future;
    return list;
  }

  @override
  Future<int?> pages(String path) async => 2;
  @override
  Future<LocalPrintResult> print(
    String path, {
    required String printer,
    required int copies,
    required String title,
  }) async {
    printed.add((printer, copies, title));
    await hold?.future;
    return printResult;
  }

  @override
  Future<LocalPrintResult> save(
    String path, {
    required String suggestedName,
  }) async {
    saved.add(suggestedName);
    await hold?.future;
    return saveResult;
  }
}
