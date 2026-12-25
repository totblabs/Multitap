// phone-save-v1: what was copied on the desktop is saved on this device when
// the person asks ("복사한 파일 받기"). Here: the Dart side over a fake of
// AndroidSaves.kt and of the relay. Writing the files is in SavedFilesTest.kt;
// the storage itself needs a device.
import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'package:crypto/crypto.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_save.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_share.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/clipboard_limits.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/native_clipboard.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/app_theme.dart';

import '../clipboard_drop_test.dart' show dropReady;
import '../clipboard_session_test.dart' as base;
import '../remote_session_test.dart' show SessionSocket;
import 'android_session_contract_test.dart' show AndroidNativeFake;

const _clipboard = MethodChannel('multitap/clipboard');
const _pen = MethodChannel('multitap/pen-input');
const _url = 'wss://fixture.invalid/api/v1/sessions/${base.sessionId}';
TestDefaultBinaryMessenger get _messenger =>
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;

/// AndroidSaves.kt: one save, one file after another, in memory.
class _SavesFake {
  _SavesFake() {
    _messenger.setMockMethodCallHandler(_clipboard, call);
  }
  void dispose() => _messenger.setMockMethodCallHandler(_clipboard, null);

  final calls = <String>[], names = <String>[];
  final files = <List<int>>[];
  PlatformException? permission, opening;

  /// The platform refuses the bytes of a file (and has not ended the save by itself).
  bool refusesBytes = false;
  String? _wanted, _offer;
  List<Map<String, Object?>>? _items;
  BytesBuilder _part = BytesBuilder();
  int _range = 0, _index = -1;

  Future<void> _event(String method, Map<String, Object?> arguments) =>
      _messenger.handlePlatformMessage(
        _clipboard.name,
        _clipboard.codec.encodeMethodCall(MethodCall(method, arguments)),
        (_) {},
      );
  void _pull(String kind, {int range = 0, int? index, int? offset, int? end, String? reason}) =>
      unawaited(_event('pull', {
        'kind': kind,
        'rangeId': range,
        'offerId': _offer,
        'index': index,
        'offset': offset,
        'end': end,
        'reason': reason,
      }));

  List<Map<String, Object?>> _list(Object? items) => [
    for (final item in items! as List) (item as Map).cast<String, Object?>(),
  ];

  /// The room on the device is looked at on another thread: the question for the first file follows the answer to the call.
  void _soon() => Timer.run(_next);

  void _next() {
    final wanted = _items!.where((item) => item['kind'] != 'dir').toList();
    if (++_index == wanted.length) return over(null);
    _part = BytesBuilder();
    _pull('request', range: ++_range, index: _index, offset: 0);
  }

  void over(String? failure, {String? offer}) {
    final total = _items?.where((item) => item['kind'] != 'dir').length ?? 0;
    final id = offer ?? _offer;
    if (_offer != null) _pull('operation', range: 1, reason: 'end');
    _offer = null;
    unawaited(_event('saved', {
      'offerId': id,
      'saved': files.length,
      'total': offer == null ? total : 1,
      'name': names.firstOrNull,
      'folder': false,
      'failure': failure,
      'shareable': files.isNotEmpty,
    }));
  }

  Future<Object?> call(MethodCall call) async {
    final args = (call.arguments as Map).cast<String, Object?>();
    calls.add(call.method);
    // AndroidClipboard.kt refuses a call that does not say whose it is; the bytes of a file are named by their range alone.
    if (!const {'pullData', 'pullEnd', 'pullFail'}.contains(call.method) && args['owner'] is! String) {
      throw PlatformException(code: 'clipboard_transfer_failed');
    }
    final offer = args['offerId'], request = args['requestId'];
    switch (call.method) {
      case 'watch':
        return {'sequence': 1};
      case 'saveAllowed':
        if (permission != null) throw permission!;
        return null;
      case 'saveNext':
        _wanted = request! as String;
        return null;
      case 'publishOffer':
        if (offer != _wanted) throw PlatformException(code: 'unsupported_clipboard_format');
        _wanted = null;
        _offer = offer! as String;
        _index = -1;
        _items = args['deferred'] == true ? null : _list(args['items']);
        return {'sequence': 1};
      case 'saveStart':
        _pull('operation', range: 1, reason: 'start');
        if (_items == null) {
          _pull('manifest');
        } else {
          _soon();
        }
        return null;
      case 'manifestDeliver':
        _items = _list(args['items']);
        _soon();
        return null;
      case 'manifestFail':
        over(args['reason']! as String);
        return null;
      case 'pullData':
        if (refusesBytes) throw PlatformException(code: 'clipboard_transfer_failed');
        final bytes = args['bytes']! as Uint8List;
        _part.add(bytes);
        _pull('ack', range: args['rangeId']! as int, index: _index, end: _part.length);
        return null;
      case 'pullEnd':
        final bytes = _part.toBytes();
        expect(args['digest'], sha256.convert(bytes).toString());
        files.add(bytes);
        names.add(_items!.where((item) => item['kind'] != 'dir').elementAt(_index)['name']! as String);
        scheduleMicrotask(_next);
        return null;
      case 'pullFail':
        if (_offer != null) over(args['reason']! as String);
        return null;
      case 'pullAbort':
        if (_offer != null) over('clipboard_cancelled');
        return null;
      case 'pullShutdown':
        if (_offer != null) over(args['reason']! as String);
        return null;
      case 'begin':
        if (args['format'] == 'image' && request != _wanted) throw PlatformException(code: 'unsupported_clipboard_format');
        _part = BytesBuilder();
        return null;
      case 'append':
        _part.add(args['bytes']! as Uint8List);
        return null;
      case 'commit':
        if (request == _wanted) {
          files.add(_part.toBytes());
          names.add('Multitap_20261226_060000.png');
          over(null, offer: request! as String);
        }
        return {'sequence': 1};
      case 'openSaved':
        if (opening != null) throw opening!;
        calls.add('open:${args['how']}');
        return null;
      case 'dropOffers':
        return <String>[];
      default:
        return null;
    }
  }
}

ClipboardSession _channel(base.ClipboardSocket socket, {ClipboardPolicy policy = const ClipboardPolicy.all()}) => ClipboardSession(
  url: Uri.parse('$_url/clipboard'),
  token: 'test-token',
  sessionId: base.sessionId,
  policy: policy,
  syncSupported: true,
  bridge: NativeClipboardBridge(allowedText: true, allowedFiles: true, android: true),
  dialer: (_, _) async => socket,
  pullLinger: Duration.zero,
);

Map<String, Object?> _entry(String path, int size) =>
    {'path': path, 'kind': 'file', 'size': size, 'attrs': 0, 'mtime': 1798243200000};

/// The desktop answers the read: a copy of [files] without its list, as a Host announces files.
Future<String> _deferredCopy(base.ClipboardSocket relay) async {
  final read = await relay.nextMessage('clipboard.read');
  final id = read['requestId'] as String;
  relay.emit({'type': 'clipboard.offer', 'requestId': id, 'format': 'tree', 'deferred': true});
  await relay.nextMessage('clipboard.applied');
  relay.emit({'type': 'clipboard.complete', 'requestId': id});
  return id;
}

Future<void> _list(base.ClipboardSocket relay, String offer, Map<String, List<int>> files) async {
  final asked = await relay.nextMessage('clipboard.manifest');
  expectSync(asked['offerId'], offer);
  relay.emit({
    'type': 'clipboard.manifest.begin',
    'requestId': asked['requestId'],
    'offerId': offer,
    'entries': files.length,
    'files': files.length,
    'bytes': files.values.fold<int>(0, (sum, bytes) => sum + bytes.length),
    'tops': files.length,
    'skipped': 0,
  });
  relay.emit({
    'type': 'clipboard.entries',
    'requestId': asked['requestId'],
    'start': 0,
    'entries': [for (final file in files.entries) _entry(file.key, file.value.length)],
  });
}

Future<Map<String, dynamic>> _serve(base.ClipboardSocket relay, List<int> bytes, {bool end = true}) async {
  final pull = await relay.nextMessage('clipboard.pull');
  relay.emit({
    'type': 'clipboard.chunk',
    'requestId': pull['requestId'],
    'index': pull['index'],
    'offset': 0,
    'data': base64Encode(bytes),
  });
  final ack = await relay.nextMessage('clipboard.chunk.ack');
  expectSync((ack['requestId'], ack['index'], ack['offset']), (pull['requestId'], pull['index'], bytes.length));
  if (end) {
    relay.emit({
      'type': 'clipboard.item.end',
      'requestId': pull['requestId'],
      'index': pull['index'],
      'sha256': sha256.convert(bytes).toString(),
    });
  }
  return pull;
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final one = utf8.encode('the first file'), two = utf8.encode('and the second');

  group('a copy of the desktop', () {
    late _SavesFake phone;
    late base.ClipboardSocket relay;
    late ClipboardSession session;
    Future<void> connect({ClipboardPolicy policy = const ClipboardPolicy.all(), Map<String, dynamic>? ready}) async {
      relay = base.ClipboardSocket();
      session = _channel(relay, policy: policy);
      final starting = session.start();
      await base.settle();
      relay.emit(ready ?? dropReady());
      await starting;
    }

    setUp(() {
      phone = _SavesFake();
    });
    tearDown(() async {
      await session.close();
      phone.dispose();
    });

    test('is listed, read file by file and saved', () async {
      await connect();
      expect(session.savesCopies, isTrue);
      final saving = session.saveCopied();
      final offer = await _deferredCopy(relay);
      await _list(relay, offer, {'보고서.pdf': one, '표.xlsx': two});
      await _serve(relay, one);
      await base.settle();
      expect(session.userWaiting, isTrue, reason: 'between two files it still runs');
      expect((session.progress!.sending, session.progress!.total), (false, one.length + two.length));
      await _serve(relay, two);
      final saved = await saving;
      expect((saved.saved, saved.total, saved.failure), (2, 2, null));
      expect(phone.names, ['보고서.pdf', '표.xlsx']);
      expect(phone.files, [one, two]);
      await base.settle();
      expect(session.userWaiting, isFalse);
      expect(session.ready, isTrue);
      expect(session.takePasteNotice(), isNull);
      // Nothing was put on this device's clipboard, and the next copy is taken as before.
      expect(phone.calls, isNot(contains('commit')));
      // Again: the same way.
      phone.files.clear();
      final again = session.saveCopied();
      await _list(relay, await _deferredCopy(relay), {'보고서.pdf': one});
      await _serve(relay, one);
      expect((await again).saved, 1);
    });

    test('that was listed at once needs no question for the list', () async {
      await connect();
      final saving = session.saveCopied();
      final id = (await relay.nextMessage('clipboard.read'))['requestId'];
      relay.emit({'type': 'clipboard.offer', 'requestId': id, 'format': 'tree', 'entries': 1, 'files': 1, 'bytes': one.length, 'tops': 1, 'skipped': 0});
      relay.emit({'type': 'clipboard.entries', 'requestId': id, 'start': 0, 'entries': [_entry('a.txt', one.length)]});
      await relay.nextMessage('clipboard.applied');
      expect(phone.calls, isNot(contains('saveStart')), reason: 'the relay knows the offer only when it says so');
      relay.emit({'type': 'clipboard.complete', 'requestId': id});
      await _serve(relay, one);
      expect((await saving).saved, 1);
      expect(relay.sent.where((m) => m['type'] == 'clipboard.manifest'), isEmpty);
    });

    test('that is a picture sent at once is a file too', () async {
      await connect();
      final saving = session.saveCopied();
      final id = (await relay.nextMessage('clipboard.read'))['requestId'];
      relay.emit({'type': 'clipboard.begin', 'requestId': id, 'format': 'image', 'items': [{'kind': 'png', 'size': one.length, 'width': 4, 'height': 3}]});
      relay.emit({'type': 'clipboard.chunk', 'requestId': id, 'index': 0, 'offset': 0, 'data': base64Encode(one)});
      relay.emit({'type': 'clipboard.item.end', 'requestId': id, 'index': 0, 'sha256': sha256.convert(one).toString()});
      relay.emit({'type': 'clipboard.commit', 'requestId': id});
      await relay.nextMessage('clipboard.applied');
      relay.emit({'type': 'clipboard.complete', 'requestId': id});
      final saved = await saving;
      expect((saved.saved, saved.total, saved.failure), (1, 1, null));
      expect(phone.files, [one]);
    });

    test('that holds no file is told as that, text included', () async {
      await connect();
      for (final reason in ['clipboard_empty', 'unsupported_clipboard_format']) {
        final saving = session.saveCopied();
        final id = (await relay.nextMessage('clipboard.read'))['requestId'];
        relay.emit({'type': 'clipboard.error', 'requestId': id, 'reason': reason});
        expect((await saving).failure, 'clipboard_empty');
      }
      final saving = session.saveCopied();
      final id = (await relay.nextMessage('clipboard.read'))['requestId'];
      relay.emit({'type': 'clipboard.begin', 'requestId': id, 'format': 'text', 'size': one.length});
      relay.emit({'type': 'clipboard.chunk', 'requestId': id, 'index': 0, 'offset': 0, 'data': base64Encode(one)});
      relay.emit({'type': 'clipboard.item.end', 'requestId': id, 'index': 0, 'sha256': sha256.convert(one).toString()});
      relay.emit({'type': 'clipboard.commit', 'requestId': id});
      await relay.nextMessage('clipboard.applied');
      relay.emit({'type': 'clipboard.complete', 'requestId': id});
      expect((await saving).failure, 'clipboard_empty');
      expect(session.savedFailure('clipboard_empty'), l10n.saveNothingCopied);
      expect(session.ready, isTrue);
    });

    test('can be given up, and the desktop is told', () async {
      await connect();
      final saving = session.saveCopied();
      await _list(relay, await _deferredCopy(relay), {'a.bin': one, 'b.bin': two});
      await _serve(relay, one);
      final pull = await _serve(relay, two, end: false);
      await session.cancelTransfer();
      final saved = await saving;
      expect((saved.saved, saved.total, saved.failure), (1, 2, 'clipboard_cancelled'));
      expect(relay.sent.where((m) => m['type'] == 'clipboard.cancel').single['requestId'], pull['requestId']);
      await base.settle();
      expect(session.userWaiting, isFalse);
      expect(session.ready, isTrue);
    });

    test('ends when this device cannot take its bytes, instead of waiting for ever', () async {
      await connect();
      phone.refusesBytes = true;
      final saving = session.saveCopied();
      await _list(relay, await _deferredCopy(relay), {'a.bin': one, 'b.bin': two});
      final pull = await relay.nextMessage('clipboard.pull');
      relay.emit({'type': 'clipboard.chunk', 'requestId': pull['requestId'], 'index': 0, 'offset': 0, 'data': base64Encode(one)});
      final saved = await saving.timeout(const Duration(seconds: 5));
      expect((saved.saved, saved.failure), (0, 'clipboard_transfer_failed'));
      expect(relay.sent.where((m) => m['type'] == 'clipboard.cancel').single['requestId'], pull['requestId']);
      expect(session.ready, isTrue);
    });

    test('that the relay gives up on is told as a desktop that did not answer', () async {
      await connect();
      final saving = session.saveCopied();
      await _list(relay, await _deferredCopy(relay), {'a.bin': one, 'b.bin': two});
      await _serve(relay, one);
      final pull = await relay.nextMessage('clipboard.pull');
      relay.emit({'type': 'clipboard.cancel', 'requestId': pull['requestId']});
      final saved = await saving;
      expect((saved.saved, saved.total, saved.failure), (1, 2, 'clipboard_timeout'));
      expect(session.savedFailure(saved.failure!), l10n.desktopDidntRespondTime);
    });

    test('waits its turn behind files on their way to the desktop', () async {
      await connect();
      await session.dropFiles(7, x: 0.5, y: 0.5);
      expect(session.dropPending, isTrue);
      expect((await session.saveCopied()).failure, 'clipboard_busy');
      expect(relay.sent.where((m) => m['type'] == 'clipboard.read'), isEmpty);
    });

    test('says why in words of its own', () {
      final words = {for (final code in ['clipboard_write_failed', 'clipboard_transfer_failed', 'clipboard_read_failed', 'clipboard_file_locked', 'clipboard_hash_mismatch', 'unknown']) code: session.savedFailure(code)};
      expect(words['clipboard_write_failed'], l10n.saveFailed);
      expect(words['clipboard_transfer_failed'], l10n.saveInterrupted);
      expect({words['clipboard_read_failed'], words['clipboard_file_locked'], words['clipboard_hash_mismatch']}, {l10n.saveCantRead});
      expect(words['unknown'], l10n.saveFailed);
    });

    test('ends with the connection', () async {
      await connect();
      final saving = session.saveCopied();
      await _list(relay, await _deferredCopy(relay), {'a.bin': one, 'b.bin': two});
      await _serve(relay, one);
      await base.settle();
      await session.close();
      final saved = await saving;
      expect((saved.saved, saved.failure != null), (1, true));
      expect(session.savedFailure(saved.failure!), isNotEmpty);
    });

    test('is not asked for without the storage permission, twice at once, or against the policy', () async {
      await connect();
      phone.permission = PlatformException(code: 'storage_permission');
      expect((await session.saveCopied()).failure, 'storage_permission');
      expect(relay.sent.where((m) => m['type'] == 'clipboard.read'), isEmpty);
      phone.permission = null;
      final saving = session.saveCopied();
      expect((await session.saveCopied()).failure, 'clipboard_busy');
      await _list(relay, await _deferredCopy(relay), {'a.bin': one});
      await _serve(relay, one);
      expect((await saving).saved, 1);
      await session.close();
      await connect(ready: {...dropReady(), 'clipboardPolicy': {'textToRemote': true, 'textToLocal': true, 'filesToRemote': true, 'filesToLocal': false}});
      expect(session.savesCopies, isFalse);
      expect((await session.saveCopied()).failure, 'clipboard_policy_denied');
    });

    test('made by itself is never saved: only the read that was asked for', () async {
      await connect(ready: {...dropReady(), 'clipboardSync': true, 'clipboardSettled': clipboardSettledProtocol});
      await session.setSharingActive(true);
      await base.settle();
      // (An automatic read asks for text and pictures only; a picture that is offered to it is refused as before.)
      relay.emit({'type': 'clipboard.changed', 'sessionId': base.sessionId, 'sequence': 9, 'settled': clipboardSettledProtocol});
      final id = (await relay.nextMessage('clipboard.read'))['requestId'];
      relay.emit({'type': 'clipboard.offer', 'requestId': id, 'format': 'image', 'items': [{'kind': 'png', 'size': 900000, 'width': 4, 'height': 3}]});
      expect((await relay.nextMessage('clipboard.error'))['reason'], 'unsupported_clipboard_format');
      expect(phone.calls, isNot(contains('saveStart')));
      expect(phone.files, isEmpty);
    });
  });

  test('what it says about what was saved', () {
    String label({int saved = 1, int total = 1, String? name, bool folder = false}) =>
        AndroidSave.label(ClipboardSaved(saved: saved, total: total, name: name, folder: folder));
    expect(label(name: '보고서.pdf'), l10n.saveDone('보고서.pdf'));
    expect(label(saved: 3, total: 3, name: 'a.txt'), l10n.saveDoneFiles(3));
    expect(label(saved: 3, total: 3, name: '회의', folder: true), l10n.saveDone('회의'));
    expect(label(saved: 2, total: 3, name: 'a.txt'), l10n.savePartly(2, 3));
  });

  group('in a session', () {
    late _SavesFake phone;
    late base.ClipboardSocket relay;
    late SessionSocket stream;
    setUp(() {
      phone = _SavesFake();
      relay = base.ClipboardSocket();
      AndroidNativeFake().install();
      _messenger.setMockMethodCallHandler(_pen, (_) async => null);
      _messenger.setMockMethodCallHandler(AndroidSessionKeepalive.channel, (call) async => call.method == 'start' ? 'started' : true);
    });
    tearDown(() {
      phone.dispose();
      AndroidNativeFake.uninstall();
      _messenger.setMockMethodCallHandler(_pen, null);
      _messenger.setMockMethodCallHandler(AndroidSessionKeepalive.channel, null);
    });

    Future<void> frames(WidgetTester tester, [int count = 6]) async {
      for (var i = 0; i < count; i++) {
        await tester.pump(const Duration(milliseconds: 40));
      }
    }

    Future<void> open(WidgetTester tester, {AndroidShare? share}) async {
      tester.view.physicalSize = const Size(360, 780);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      await tester.pumpWidget(
        MaterialApp(
          theme: buildAppTheme(brightness: Brightness.dark),
          home: AndroidRemoteView(
            name: 'Work',
            token: 'not-persisted',
            share: share,
            options: const StreamOptions(),
            settings: const AndroidSessionSettings(helpSeen: true),
            decoderLimits: () async => null,
            density: () async => null,
            load: (options, _, scale) async => BrokerConnection(
              sessionId: base.sessionId,
              webSocketUrl: Uri.parse(_url),
              options: options,
              clipboardWebSocketUrl: Uri.parse('$_url/clipboard'),
              clipboardPolicy: const ClipboardPolicy.all(),
            ),
            sessionFactory: (connection, media, _) => RemoteSession(
              connection: connection,
              token: 'not-persisted',
              media: media,
              dialer: (_, _) async => stream = SessionSocket(),
              clipboardFactory: (_, _) => _channel(relay),
            ),
            pictureBuilder: (_) => const ColoredBox(color: Color(0xFF2B4C6F)),
          ),
        ),
      );
      await frames(tester);
      stream.incoming.add(jsonEncode({'type': 'stream.info', 'codec': 'h264', 'width': 1280, 'height': 720, 'sourceWidth': 1280, 'sourceHeight': 720}));
      await tester.pump(const Duration(milliseconds: 20));
      stream.incoming.add(Uint8List(17)
        ..[0] = 1
        ..[1] = 1
        ..setAll(12, [0, 0, 0, 1, 0x65]));
      await frames(tester);
      relay.emit(dropReady());
      await frames(tester);
    }

    Future<T> pumped<T>(WidgetTester tester, Future<T> work) async {
      T? value;
      var over = false;
      unawaited(work.then((v) {
        value = v;
        over = true;
      }));
      for (var i = 0; i < 100 && !over; i++) {
        await tester.pump(const Duration(milliseconds: 20));
      }
      expect(over, isTrue, reason: 'the message never came');
      return value as T;
    }

    final row = find.byKey(const Key('android-save-copied'));
    final running = find.byKey(const Key('android-save-running'));
    final done = find.byKey(const Key('android-save-done'));

    Future<void> ask(WidgetTester tester) async {
      await tester.tap(find.byKey(const Key('expand-session-toolbar')));
      await frames(tester);
      await tester.tap(find.byKey(const Key('android-session-share')));
      await frames(tester);
      expect(row, findsOneWidget);
      await tester.tap(row);
      await frames(tester);
    }

    testWidgets('the menu asks, the line tells how far it is, and opens or shares what is there', (tester) async {
      await open(tester);
      expect(done, findsNothing);
      await ask(tester);
      expect(running, findsOneWidget);
      expect(find.text(l10n.saveRunning), findsOneWidget);
      final offer = await pumped(tester, _deferredCopy(relay));
      await pumped(tester, _list(relay, offer, {'분기 보고서 최종본 (수정).pdf': one, 'b.txt': two}));
      await pumped(tester, _serve(relay, one));
      await tester.pump(const Duration(milliseconds: 300));
      expect(find.text(l10n.saveRunningPercent(50)), findsOneWidget);
      await pumped(tester, _serve(relay, two));
      await frames(tester);
      expect(running, findsNothing);
      expect(done, findsOneWidget);
      expect(find.text(l10n.saveDoneFiles(2)), findsOneWidget);
      await tester.tap(find.byKey(const Key('android-share-action')));
      await tester.pump();
      await tester.tap(find.byKey(const Key('android-share-second')));
      await tester.pump();
      expect(phone.calls.where((call) => call.startsWith('open:')), ['open:open', 'open:share']);
      phone.opening = PlatformException(code: 'no_application');
      await tester.tap(find.byKey(const Key('android-share-action')));
      await frames(tester);
      expect(find.text(l10n.saveNoApp), findsOneWidget);
      // It goes by itself.
      await tester.pump(const Duration(seconds: 13));
      expect(done, findsNothing);
      await tester.pumpWidget(const SizedBox.shrink());
      await tester.pump(const Duration(seconds: 7));
    });

    testWidgets('something shared meanwhile is not lost: both lines are there, one way at a time', (tester) async {
      const shares = MethodChannel('multitap/share');
      _messenger.setMockMethodCallHandler(shares, (call) async => call.method == 'waiting' ? {'token': 3, 'count': 2, 'name': 'a.jpg', 'pictures': true} : null);
      addTearDown(() => _messenger.setMockMethodCallHandler(shares, null));
      final share = AndroidShare();
      addTearDown(share.dispose);
      await open(tester, share: share);
      await ask(tester);
      final offer = await pumped(tester, _deferredCopy(relay));
      await pumped(tester, _list(relay, offer, {'a.bin': one, 'b.bin': two}));
      await pumped(tester, _serve(relay, one));
      await share.start();
      await frames(tester);
      final waiting = find.byKey(const Key('android-share-waiting')), choose = find.descendant(of: waiting, matching: find.byKey(const Key('android-share-action')));
      expect(running, findsOneWidget);
      expect(waiting, findsOneWidget);
      expect(tester.getRect(running).overlaps(tester.getRect(waiting)), isFalse);
      await tester.tap(choose);
      await frames(tester);
      expect(find.text(l10n.dropAfterCopy), findsOneWidget);
      expect(find.byKey(const Key('android-share-placing')), findsNothing);
      await pumped(tester, _serve(relay, two));
      await frames(tester);
      expect(done, findsOneWidget);
      expect(waiting, findsOneWidget);
      await tester.tap(choose);
      await frames(tester);
      expect(find.byKey(const Key('android-share-placing')), findsOneWidget);
      expect(done, findsNothing);
      await tester.pumpWidget(const SizedBox.shrink());
      await tester.pump(const Duration(seconds: 13));
    });

    testWidgets('nothing copied is said, and the cross gives a running one up', (tester) async {
      await open(tester);
      await ask(tester);
      final id = (await pumped(tester, relay.nextMessage('clipboard.read')))['requestId'];
      relay.emit({'type': 'clipboard.error', 'requestId': id, 'reason': 'unsupported_clipboard_format'});
      await frames(tester);
      expect(running, findsNothing);
      expect(find.text(l10n.saveNothingCopied), findsOneWidget);
      await ask(tester);
      final offer = await pumped(tester, _deferredCopy(relay));
      await pumped(tester, _list(relay, offer, {'a.bin': one}));
      await pumped(tester, _serve(relay, one, end: false));
      await tester.pump(const Duration(milliseconds: 300));
      await tester.tap(find.byKey(const Key('android-share-close')));
      await frames(tester);
      expect(running, findsNothing);
      expect(done, findsNothing);
      expect(relay.sent.where((m) => m['type'] == 'clipboard.cancel'), hasLength(1));
      await tester.pumpWidget(const SizedBox.shrink());
      await tester.pump(const Duration(seconds: 7));
    });
  });

  testWidgets('one line with everything on it stays one line on a narrow phone', (tester) async {
    tester.view.physicalSize = const Size(320, 640);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(MaterialApp(
      theme: buildAppTheme(brightness: Brightness.dark),
      home: Center(
        child: AndroidShareStrip(
          icon: Icons.download_done_rounded,
          label: AndroidSave.label(const ClipboardSaved(saved: 1, total: 1, name: '분기 보고서 최종본 (수정).pdf')),
          action: l10n.open,
          onAction: () {},
          secondIcon: Icons.share_rounded,
          secondLabel: l10n.share,
          onSecond: () {},
          onClose: () {},
        ),
      ),
    ));
    expect(tester.takeException(), isNull);
    expect(tester.getSize(find.byType(AndroidShareStrip)).height, lessThanOrEqualTo(640));
    for (final key in ['android-share-action', 'android-share-second', 'android-share-close']) {
      expect(tester.getSize(find.byKey(Key(key))).width, greaterThanOrEqualTo(48));
    }
  });
}
