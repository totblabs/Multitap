// phone-share-v1: files another app shared to this one ("공유하기 → Multitap")
// wait for a place on a desktop, are put down on its picture and cross as files
// dropped there. Here: the Dart side over fakes of the native channels
// (AndroidShare.kt, AndroidClipboardFiles.kt) and of the relay. Reading what a
// provider shares is in SharedFilesTest.kt; the share sheet itself needs a
// device.
import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'package:crypto/crypto.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_remote.dart';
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
import '../clipboard_onpaste_test.dart' show onPasteReady;
import '../clipboard_session_test.dart' as base;
import '../remote_session_test.dart' show SessionSocket;
import 'android_launcher_test.dart' show FakeBroker, MemoryStore;
import 'android_session_contract_test.dart' show AndroidNativeFake;

const _share = MethodChannel('multitap/share');
const _clipboard = MethodChannel('multitap/clipboard');
const _pen = MethodChannel('multitap/pen-input');
const _url = 'wss://fixture.invalid/api/v1/sessions/${base.sessionId}';
TestDefaultBinaryMessenger get _messenger =>
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;

/// AndroidShare.kt as the Dart side sees it.
class _ShareFake {
  _ShareFake() {
    _messenger.setMockMethodCallHandler(_share, (call) async {
      calls.add('${call.method}:${(call.arguments as Map?)?['token'] ?? ''}');
      return switch (call.method) {
        'waiting' => waiting,
        'pick' => pickError == null ? true : throw pickError!,
        'note' => _takeNote(),
        _ => null,
      };
    });
  }
  Map<String, Object?>? waiting;

  /// Kept until it is asked for, as natively.
  String? note;
  String? _takeNote() {
    final said = note;
    note = null;
    return said;
  }

  Future<void> say(String what) {
    note = what;
    return tell('noted');
  }
  Object? pickError;
  final calls = <String>[];
  void dispose() => _messenger.setMockMethodCallHandler(_share, null);

  static Map<String, Object?> photos(int token, [int count = 3]) => {
    'token': token,
    'count': count,
    'name': 'IMG_0001.jpg',
    'bytes': 12345,
    'pictures': true,
  };

  Future<void> tell(String method, [Object? arguments]) =>
      _messenger.handlePlatformMessage(
        _share.name,
        _share.codec.encodeMethodCall(MethodCall(method, arguments)),
        (_) {},
      );
}

/// AndroidClipboardFiles.kt: one shared file per drop, read from an offset.
class _FilesFake {
  _FilesFake() {
    _messenger.setMockMethodCallHandler(_clipboard, call);
  }
  final bytes = Uint8List.fromList(utf8.encode('hello from the phone'));
  final kept = <(String, int)>[], released = <String>[];
  Object? walkError, openError;
  Completer<void>? readGate, openGate;
  int closes = 0;
  int _at = 0, _from = 0;
  void dispose() => _messenger.setMockMethodCallHandler(_clipboard, null);

  Future<Object?> call(MethodCall call) async {
    final args = (call.arguments as Map).cast<String, Object?>();
    switch (call.method) {
      case 'watch':
        return {'sequence': 1};
      case 'keepDrop':
        kept.add((args['offerId']! as String, args['token']! as int));
        return null;
      case 'releaseDrop':
        released.add(args['offerId']! as String);
        return null;
      case 'manifestWalk':
        if (walkError != null) throw walkError!;
        return {
          'tops': 1,
          'skipped': 0,
          'items': [
            {
              'size': bytes.length,
              'name': 'IMG_0001.jpg',
              'kind': 'file',
              'attrs': 0,
              'mtime': 1798243200000,
            },
          ],
        };
      case 'pullOpen':
        if (openError != null) throw openError!;
        // As natively: a close answers what is still being opened.
        await openGate?.future;
        _at = _from = args['offset']! as int;
        return bytes.length;
      case 'pullRead':
        await readGate?.future;
        final end = (_at + (args['length']! as int)).clamp(0, bytes.length);
        final part = Uint8List.sublistView(bytes, _at, end);
        _at = end;
        return part;
      case 'pullDigest':
        return sha256.convert(bytes.sublist(_from, _at)).toString();
      case 'pullClose':
        closes++;
        final opening = openGate;
        if (opening != null && !opening.isCompleted) {
          opening.completeError(PlatformException(code: 'clipboard_cancelled'));
        }
        return null;
      case 'dropOffers':
        return <String>[];
      default:
        return null;
    }
  }
}

ClipboardSession _channel(base.ClipboardSocket socket) => ClipboardSession(
  url: Uri.parse('$_url/clipboard'),
  token: 'test-token',
  sessionId: base.sessionId,
  policy: const ClipboardPolicy.all(),
  bridge: NativeClipboardBridge(
    allowedText: true,
    allowedFiles: true,
    android: true,
  ),
  dialer: (_, _) async => socket,
  pullLinger: Duration.zero,
);

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  group('what is shared', () {
    late _ShareFake native;
    late AndroidShare share;
    setUp(() {
      native = _ShareFake();
      share = AndroidShare();
    });
    tearDown(() {
      share.dispose();
      native.dispose();
    });

    test('a share that started the app is there, a newer one takes its place, an older one never', () async {
      native.waiting = _ShareFake.photos(4);
      await share.start();
      expect(share.waiting!.token, 4);
      expect(share.waiting!.label, l10n.sharedPictures(3));
      await native.tell('shared', {'token': 5, 'count': 1, 'name': '보고서.hwp', 'pictures': false});
      expect(share.waiting!.label, '보고서.hwp');
      await native.tell('shared', _ShareFake.photos(4));
      expect(share.waiting!.token, 5);
      await native.tell('shared', {'token': 6, 'count': 2, 'name': 'a.mp4', 'pictures': false});
      expect(share.waiting!.label, l10n.sharedFiles(2));
      share.discard(5);
      expect(share.waiting!.token, 6, reason: 'only what is meant goes');
      share.discard(6);
      expect(share.waiting, isNull);
      expect(native.calls.last, 'discard:6');
    });

    test('what cannot be sent is said once', () async {
      Future<String?> told(String what) async {
        await native.say(what);
        final note = share.takeNote();
        expect(share.takeNote(), isNull);
        return note;
      }

      expect(await told('text'), l10n.sharedTextCopied);
      expect(await told('too_many'), l10n.sharedTooMany);
      expect(await told('nothing'), l10n.sharedNothing);
      // Said before anything here listened (the share started the app).
      native.note = 'text';
      await share.start();
      expect(share.takeNote(), l10n.sharedTextCopied);
      await share.start();
      expect(share.takeNote(), isNull);
      native.pickError = PlatformException(code: 'picker_unavailable');
      await share.pick();
      expect(share.takeNote(), l10n.sharedNoPicker);
    });

    test('without the native side nothing is shared and nothing breaks', () async {
      native.dispose();
      await share.start();
      expect(share.waiting, isNull);
    });
  });

  group('on the way to the desktop', () {
    late _FilesFake phone;
    late base.ClipboardSocket socket;
    late ClipboardSession session;
    setUp(() async {
      phone = _FilesFake();
      socket = base.ClipboardSocket();
      session = _channel(socket);
      expect(session.dialHeaders[clipboardDeferredHeader], '1');
      expect(session.dialHeaders[clipboardDropHeader], '1');
      expect(session.dialHeaders.containsKey(clipboardPullQueueHeader), isFalse);
      final starting = session.start();
      await base.settle();
      socket.emit(dropReady());
      await starting;
    });
    tearDown(() async {
      await session.close();
      phone.dispose();
    });

    test('the desktop asks for the list and the bytes, and a taken share is over', () async {
      final ends = <bool>[];
      await session.dropFiles(7, x: 0.5, y: 0.25, track: '1', ended: ends.add);
      expect(phone.kept, [('drop-1', 7)]);
      expect(session.dropPending, isTrue);
      expect(AndroidShareSending.active(session), isTrue);
      expect(await socket.nextMessage('clipboard.drop'), {
        'type': 'clipboard.drop',
        'requestId': 'drop-1',
        'x': 0.5,
        'y': 0.25,
        'track': '1',
      });
      socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': 'drop-1'});
      final begun = await socket.nextMessage('clipboard.manifest.begin');
      expect((begun['files'], begun['bytes'], begun['tops']), (1, phone.bytes.length, 1));
      final entries = await socket.nextMessage('clipboard.entries');
      expect(jsonEncode(entries), contains('IMG_0001.jpg'));
      await base.settle();
      // From the middle: what was already there is not sent again.
      phone.readGate = Completer();
      socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-2', 'offerId': 'drop-1', 'index': 0, 'offset': 6});
      await base.settle();
      expect(session.progress!.sending, isTrue);
      expect(session.progress!.total, phone.bytes.length);
      expect(AndroidShareSending.active(session), isTrue);
      phone.readGate!.complete();
      final chunk = await socket.nextMessage('clipboard.chunk');
      expect(utf8.decode(base64Decode(chunk['data'] as String)), 'from the phone');
      socket.emit({'type': 'clipboard.chunk.ack', 'requestId': 'pullh-2', 'index': 0, 'offset': phone.bytes.length});
      final end = await socket.nextMessage('clipboard.item.end');
      expect(end['sha256'], sha256.convert(utf8.encode('from the phone')).toString());
      expect(ends, isEmpty);
      socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-1', 'result': 'taken'});
      await base.settle();
      expect(ends, [true]);
      expect(session.dropPending, isFalse);
      expect(session.takePasteNotice(), isNull);
      expect(session.ready, isTrue);
    });

    test('a refused place, a broken channel and a desktop that does not know drops give the files back', () async {
      final ends = <bool>[];
      await session.dropFiles(7, x: 0, y: 0, ended: ends.add);
      socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-1', 'result': 'refused'});
      await base.settle();
      expect(ends, [false]);
      expect(phone.released, ['drop-1']);
      expect(session.takePasteNotice(), l10n.dropPlaceTakesNoFiles);
      await session.dropFiles(7, x: 0, y: 0, ended: ends.add);
      await session.close();
      expect(ends, [false, false]);
      socket = base.ClipboardSocket();
      session = _channel(socket);
      final starting = session.start();
      await base.settle();
      socket.emit(onPasteReady());
      await starting;
      expect(session.takesDrops, isFalse);
      await session.dropFiles(7, x: 0, y: 0, ended: ends.add);
      expect(ends, [false, false, false]);
      expect(session.takePasteNotice(), l10n.couldntDropFiles);
    });

    test('a file another app is still fetching ends with the paste, and the next one is read', () async {
      await session.dropFiles(7, x: 0, y: 0);
      socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': 'drop-1'});
      await socket.nextMessage('clipboard.manifest.begin');
      await base.settle();
      phone.openGate = Completer();
      socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-2', 'offerId': 'drop-1', 'index': 0, 'offset': 0});
      await base.settle();
      expect(phone.closes, 0);
      socket.emit({'type': 'clipboard.cancel', 'requestId': 'pullh-2'});
      await base.settle();
      expect(phone.closes, greaterThan(0), reason: 'the phone is told at once, not when the other app answers');
      phone.openGate = null;
      final before = socket.sent.length;
      socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-3', 'offerId': 'drop-1', 'index': 0, 'offset': 6});
      final chunk = await socket.nextMessage('clipboard.chunk');
      expect((chunk['requestId'], utf8.decode(base64Decode(chunk['data'] as String))), ('pullh-3', 'from the phone'));
      expect(socket.sent.skip(before).where((m) => m['requestId'] == 'pullh-2'), isEmpty);
      expect(session.takePasteNotice(), isNull);
      expect(session.ready, isTrue);
    });

    test('a file that cannot be read is told once, before and after the desktop took the share', () async {
      phone.walkError = PlatformException(code: 'clipboard_disk_full');
      await session.dropFiles(7, x: 0, y: 0);
      socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': 'drop-1'});
      expect((await socket.nextMessage('clipboard.error'))['reason'], 'clipboard_disk_full');
      await base.settle();
      expect(session.takePasteNotice(), l10n.sharedNoSpace);
      socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-1', 'result': 'failed', 'reason': 'clipboard_disk_full'});
      await base.settle();
      expect(session.takePasteNotice(), isNull);
      phone.walkError = null;
      await session.dropFiles(8, x: 0, y: 0);
      socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-2', 'offerId': 'drop-2'});
      await socket.nextMessage('clipboard.manifest.begin');
      socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-2', 'result': 'taken'});
      await base.settle();
      phone.openError = PlatformException(code: 'clipboard_file_unavailable');
      socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-3', 'offerId': 'drop-2', 'index': 0, 'offset': 0});
      expect((await socket.nextMessage('clipboard.error'))['reason'], 'clipboard_file_unavailable');
      await base.settle();
      expect(session.takePasteNotice(), l10n.sharedCantRead);
      socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-4', 'offerId': 'drop-2', 'index': 0, 'offset': 0});
      await socket.nextMessage('clipboard.error');
      await base.settle();
      expect(session.takePasteNotice(), isNull);
      expect(session.ready, isTrue);
    });
  });

  group('in a session', () {
    late _ShareFake native;
    late _FilesFake phone;
    late AndroidShare share;
    late base.ClipboardSocket relay;
    late SessionSocket stream;
    setUp(() {
      native = _ShareFake();
      phone = _FilesFake();
      share = AndroidShare();
      relay = base.ClipboardSocket();
      AndroidNativeFake().install();
      _messenger.setMockMethodCallHandler(_pen, (_) async => null);
      _messenger.setMockMethodCallHandler(
        AndroidSessionKeepalive.channel,
        (call) async => call.method == 'start' ? 'started' : true,
      );
    });
    tearDown(() {
      native.dispose();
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

    Future<void> open(
      WidgetTester tester, {
      Map<String, dynamic>? ready,
      ClipboardPolicy policy = const ClipboardPolicy.all(),
    }) async {
      tester.view.physicalSize = const Size(412, 915);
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
              clipboardPolicy: policy,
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
      stream.incoming.add(
        jsonEncode({
          'type': 'stream.info',
          'codec': 'h264',
          'width': 1280,
          'height': 720,
          'sourceWidth': 1280,
          'sourceHeight': 720,
        }),
      );
      await tester.pump(const Duration(milliseconds: 20));
      stream.incoming.add(
        Uint8List(17)
          ..[0] = 1
          ..[1] = 1
          ..setAll(12, [0, 0, 0, 1, 0x65]),
      );
      await frames(tester);
      relay.emit(ready ?? dropReady());
      await frames(tester);
    }

    Future<void> close(WidgetTester tester) async {
      await tester.pumpWidget(const SizedBox.shrink());
      await tester.pump(const Duration(seconds: 7));
      share.dispose();
    }

    final waiting = find.byKey(const Key('android-share-waiting'));
    final placing = find.byKey(const Key('android-share-placing'));
    final sending = find.byKey(const Key('android-share-sending'));
    final layer = find.byKey(const Key('android-share-place'));
    final action = find.byKey(const Key('android-share-action'));
    final out = find.byKey(const Key('android-share-close'));
    Iterable<Map<String, dynamic>> drops() =>
        relay.sent.where((m) => m['type'] == 'clipboard.drop');
    Iterable<Map<String, dynamic>> presses() => stream.sent.where(
      (m) => m['type'] == 'input' && m['event'] == 'button',
    );

    testWidgets('the place that is tapped gets the files; a refused one leaves them waiting', (tester) async {
      await open(tester);
      expect(waiting, findsNothing);
      await native.tell('shared', _ShareFake.photos(3));
      await tester.pump();
      expect(waiting, findsOneWidget);
      expect(find.text(l10n.sharedPictures(3)), findsOneWidget);
      await tester.tap(action);
      await tester.pump();
      expect(placing, findsOneWidget);
      expect(find.text(l10n.sharedTapPlace), findsOneWidget);
      // Beside the picture (412 x 232 in the middle of the phone): it asks on.
      await tester.tapAt(const Offset(200, 850));
      await tester.pump();
      expect(layer, findsOneWidget);
      expect(drops(), isEmpty);
      // The middle of the picture.
      await tester.tapAt(tester.getCenter(find.byKey(const Key('android-remote-surface'))));
      await frames(tester);
      final first = drops().single;
      expect(first['requestId'], 'drop-1');
      expect(first['x'] as double, closeTo(0.5, 0.01));
      expect(first['y'] as double, inInclusiveRange(0.0, 1.0));
      expect(phone.kept, [('drop-1', 3)]);
      expect(layer, findsNothing);
      expect(sending, findsOneWidget);
      expect(presses(), isEmpty, reason: 'choosing a place is no click on the desktop');
      relay.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-1', 'result': 'refused'});
      await frames(tester);
      expect(sending, findsNothing);
      expect(waiting, findsOneWidget);
      expect(find.textContaining(l10n.dropPlaceTakesNoFiles.split('. ').first), findsOneWidget);
      // Another place takes them.
      await tester.tap(action);
      await tester.pump();
      await tester.tapAt(tester.getCenter(find.byKey(const Key('android-remote-surface'))));
      await frames(tester);
      expect(drops().length, 2);
      relay.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-2', 'result': 'taken'});
      await frames(tester);
      expect(waiting, findsNothing);
      expect(sending, findsNothing);
      expect(native.calls, contains('discard:3'));
      await close(tester);
    });

    testWidgets('Back and the cross put the question away, the cross on the line the files', (tester) async {
      native.waiting = _ShareFake.photos(1, 1);
      await share.start();
      await open(tester);
      await tester.tap(action);
      await tester.pump();
      expect(placing, findsOneWidget);
      await tester.binding.handlePopRoute();
      await tester.pump();
      expect(placing, findsNothing);
      expect(waiting, findsOneWidget);
      await tester.tap(action);
      await tester.pump();
      await tester.tap(out);
      await tester.pump();
      expect(waiting, findsOneWidget);
      await tester.tap(out);
      await tester.pump();
      expect(waiting, findsNothing);
      expect(share.waiting, isNull);
      expect(drops(), isEmpty);
      await close(tester);
    });

    testWidgets('something else shared while the place is being chosen is asked about anew', (tester) async {
      native.waiting = _ShareFake.photos(1);
      await share.start();
      await open(tester);
      await tester.tap(action);
      await tester.pump();
      expect(placing, findsOneWidget);
      await native.tell('shared', {'token': 2, 'count': 1, 'name': '보고서.hwp', 'pictures': false});
      await tester.pump();
      expect(placing, findsNothing);
      expect(layer, findsNothing);
      expect(find.text('보고서.hwp'), findsOneWidget);
      await tester.tapAt(tester.getCenter(find.byKey(const Key('android-remote-surface'))));
      await frames(tester);
      expect(drops(), isEmpty, reason: 'that tap was meant for something else');
      await close(tester);
    });

    testWidgets('the permission is the one the connection has now', (tester) async {
      native.waiting = _ShareFake.photos(1);
      await share.start();
      const text = ClipboardPolicy(textToRemote: true, textToLocal: true);
      // Files were allowed after the session began: the channel says so.
      await open(tester, policy: text);
      await tester.tap(action);
      await tester.pump();
      expect(placing, findsOneWidget);
      await close(tester);
    });

    testWidgets('where files may not go, or an older Host, it says so instead of asking for a place', (tester) async {
      native.waiting = _ShareFake.photos(1);
      await share.start();
      await open(tester, ready: onPasteReady());
      await tester.tap(action);
      await tester.pump();
      expect(layer, findsNothing);
      expect(find.text(l10n.dropNeedsNewerHost), findsOneWidget);
      await close(tester);
    });

    testWidgets('a desktop without the file permission says so', (tester) async {
      native.waiting = _ShareFake.photos(1);
      await share.start();
      const text = ClipboardPolicy(textToRemote: true, textToLocal: true);
      await open(
        tester,
        policy: text,
        ready: dropReady(policy: {'textToRemote': true, 'textToLocal': true, 'filesToRemote': false, 'filesToLocal': false}),
      );
      await tester.tap(action);
      await tester.pump();
      expect(layer, findsNothing);
      expect(find.text(l10n.dropNotAllowed), findsOneWidget);
      await close(tester);
    });

    testWidgets('pictures are picked from the folder panel, also without shared folders', (tester) async {
      await open(tester);
      await tester.tap(find.byKey(const Key('expand-session-toolbar')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('android-session-share')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('android-send-pictures')));
      await tester.pumpAndSettle();
      expect(native.calls, contains('pick:'));
      await native.tell('shared', _ShareFake.photos(9, 2));
      await tester.pump();
      expect(waiting, findsOneWidget);
      await close(tester);
    });
  });

  testWidgets('a text that started the app is told on the first page', (tester) async {
    final native = _ShareFake()..note = 'text';
    addTearDown(native.dispose);
    final share = AndroidShare();
    await share.start();
    MemoryStore(origin: 'https://vdi.example', username: 'tester').install();
    addTearDown(() => _messenger.setMockMethodCallHandler(AndroidStore.channel, null));
    await tester.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(),
        home: AndroidHome(store: AndroidStore(), share: share, apiFactory: (_) => FakeBroker([])),
      ),
    );
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 400));
    expect(find.text(l10n.sharedTextCopied), findsOneWidget);
    await tester.pumpWidget(const SizedBox.shrink());
    await tester.pump(const Duration(seconds: 10));
    share.dispose();
  });

  testWidgets('the list says to open a desktop, until the share is put away', (tester) async {
    tester.view.physicalSize = const Size(360, 780);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final native = _ShareFake()..waiting = _ShareFake.photos(1);
    addTearDown(native.dispose);
    final share = AndroidShare();
    await share.start();
    MemoryStore(origin: 'https://vdi.example', username: 'tester').install();
    addTearDown(() => _messenger.setMockMethodCallHandler(AndroidStore.channel, null));
    await tester.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(),
        home: AndroidHome(
          store: AndroidStore(),
          share: share,
          apiFactory: (_) => FakeBroker([]),
        ),
      ),
    );
    await tester.pumpAndSettle();
    await tester.enterText(find.byKey(const Key('sign-in-password')), 'fixture-only');
    await tester.ensureVisible(find.byKey(const Key('login-submit')));
    await tester.tap(find.byKey(const Key('login-submit')));
    await tester.pumpAndSettle();
    final line = find.byKey(const Key('android-share-launcher'));
    expect(line, findsOneWidget);
    expect(find.text(l10n.sharedOpenDesktop(l10n.sharedPictures(3))), findsOneWidget);
    await tester.tap(find.byKey(const Key('android-share-close')));
    await tester.pump();
    expect(line, findsNothing);
    await native.say('text');
    await tester.pump();
    expect(find.text(l10n.sharedTextCopied), findsOneWidget);
    await tester.pumpWidget(const SizedBox.shrink());
    await tester.pump(const Duration(seconds: 10));
    share.dispose();
  });
}
