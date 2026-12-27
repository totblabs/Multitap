// A paste or a copy that somebody waits for when the clipboard's connection
// ends is lost, and nothing else says so: Explorer names no cause, and the next
// channel is often there within seconds. One sentence says it, once; never when
// nobody waited. The real channel, session and remote view; the sockets, the
// media and the Windows clipboard are fake.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_remote_notice.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/native_clipboard.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/clipboard_notices.dart';

import 'clipboard_echo_test.dart' as echo;
import 'clipboard_onpaste_test.dart' show OnPasteClipboard, onPasteReady;
import 'clipboard_pull_test.dart' show tree;
import 'clipboard_session_test.dart' as base;
import 'remote_session_test.dart' show SessionSocket;
import 'session_recovery_test.dart' show RecoveryMedia, connected, openView;

/// One stream with its own real clipboard channels, over fake sockets.
class _Stream {
  static const _url = 'wss://fixture.invalid/api/v1/sessions/${base.sessionId}';
  final socket = SessionSocket();
  final media = RecoveryMedia();
  final channels = <base.ClipboardSocket>[];
  final clipboards = <ClipboardSession>[];
  late final session = RemoteSession(
    connection: BrokerConnection(
      sessionId: base.sessionId,
      webSocketUrl: Uri.parse(_url),
      clipboardWebSocketUrl: Uri.parse('$_url/clipboard'),
      clipboardPolicy: const ClipboardPolicy.all(),
    ),
    token: 'fixture-only',
    media: media,
    dialer: (_, _) async => socket,
    clipboardFactory: (connection, token) {
      final channel = base.ClipboardSocket();
      channels.add(channel);
      final clipboard = ClipboardSession(
        policy: connection.clipboardPolicy,
        url: connection.clipboardWebSocketUrl!,
        token: token,
        sessionId: base.sessionId,
        bridge: OnPasteClipboard(),
        dialer: (_, _) async => channel,
      );
      clipboards.add(clipboard);
      return clipboard;
    },
  );

  /// The newest channel is ready, as the server and the Host say it.
  Future<void> ready(WidgetTester t) async {
    await turns(t);
    channels.last.emit(onPasteReady());
    await turns(t);
    expect(clipboards.last.ready, isTrue);
  }

  /// A program of the desktop waits for what was copied on this PC.
  Future<void> pasting(WidgetTester t) async {
    channels.last.emit({
      'type': 'clipboard.paste.waiting',
      'requestId': 'wait-1',
      'active': true,
    });
    await turns(t);
    expect(clipboards.last.userWaiting, isTrue);
  }

  Future<void> close(WidgetTester t) async {
    unawaited(session.close());
    await t.pump(const Duration(seconds: 7));
    await media.events.close();
  }

  /// (A subscription that is cancelled is over on the real event loop.)
  static Future<void> turns(WidgetTester t) async {
    for (var i = 0; i < 8; i++) {
      await t.pump(const Duration(milliseconds: 1));
      await t.runAsync(() => Future<void>.delayed(Duration.zero));
    }
  }
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  String lost() => l10n.clipboardConnectionDroppedSoWasnt;

  group('what somebody waits for when the channel ends', () {
    late base.ClipboardSocket socket;
    late OnPasteClipboard bridge;
    late ClipboardSession session;

    setUp(() async {
      socket = base.ClipboardSocket();
      bridge = OnPasteClipboard();
      session = ClipboardSession(
        policy: const ClipboardPolicy.all(),
        url: Uri.parse(
          'wss://cloud.example.com/api/v1/sessions/${base.sessionId}/clipboard',
        ),
        token: 'test-token',
        sessionId: base.sessionId,
        bridge: bridge,
        dialer: (_, _) async => socket,
      );
      final starting = session.start();
      await base.settle();
      socket.emit(onPasteReady());
      await starting;
    });
    tearDown(() async => session.close(reason: 'clipboard_session_closed'));

    /// The connection breaks under the channel.
    Future<String?> broken() async {
      await socket.close();
      await base.settle();
      expect(session.closed, isTrue);
      expect(session.canReconnect, isTrue, reason: 'it is dialled again');
      return session.takePasteNotice();
    }

    void hostSays({required bool waiting}) => socket.emit({
      'type': 'clipboard.paste.waiting',
      'requestId': 'wait-1',
      'active': waiting,
    });

    /// Two files copied on this PC and offered to the desktop, the first of
    /// [first] bytes.
    Future<String> copiedHere({int first = 3}) async {
      bridge.offerCapture = ClipboardCapture(
        format: 'tree',
        items: [tree('a.bin', first), tree('b.bin', 3)],
        tops: 2,
        offer: true,
      );
      await session.setSharingActive(true);
      final sending = session.sendLocal(automatic: true);
      final offer = await socket.nextMessage('clipboard.offer');
      await socket.nextMessage('clipboard.entries');
      final id = offer['requestId'] as String;
      socket.emit({'type': 'clipboard.complete', 'requestId': id});
      await sending;
      bridge.files[id] = [Uint8List(first), Uint8List(3)];
      return id;
    }

    /// The desktop's Explorer asks for file [index]; a small one is over then.
    Future<void> read(String offer, int index, {bool whole = true}) async {
      socket.emit({
        'type': 'clipboard.pull',
        'requestId': 'pullh-${index + 1}',
        'offerId': offer,
        'index': index,
        'offset': 0,
      });
      await socket.nextMessage(whole ? 'clipboard.item.end' : 'clipboard.chunk');
      await base.settle();
    }

    /// Two files copied on the desktop, published here for a paste.
    Future<String> copiedThere() async {
      final receiving = session.receiveRemote(automatic: true);
      final id =
          (await socket.nextMessage('clipboard.read'))['requestId'] as String;
      socket.emit({
        'type': 'clipboard.offer',
        'requestId': id,
        'format': 'tree',
        'entries': 2,
        'files': 2,
        'bytes': 8,
        'tops': 2,
        'skipped': 0,
      });
      await base.settle();
      socket.emit({
        'type': 'clipboard.entries',
        'requestId': id,
        'start': 0,
        'entries': [
          for (final name in ['a.bin', 'b.bin'])
            {
              'path': name,
              'kind': 'file',
              'size': 4,
              'attrs': 32,
              'mtime': 1761500000123,
            },
        ],
      });
      await socket.nextMessage('clipboard.applied');
      socket.emit({'type': 'clipboard.complete', 'requestId': id});
      await receiving;
      expect(session.userWaiting, isFalse, reason: 'only copied so far');
      return id;
    }

    /// This PC's Explorer asks for file [index] of its paste.
    Future<String> pull(String offer, int index) async {
      bridge.platform(ClipboardPullRequest(31 + index, offer, index, 0));
      return (await socket.nextMessage('clipboard.pull'))['requestId']
          as String;
    }

    Future<void> arrive(String request, int index) async {
      socket.emit({
        'type': 'clipboard.chunk',
        'requestId': request,
        'index': index,
        'offset': 0,
        'data': base64Encode([1, 2, 3, 4]),
      });
      socket.emit({
        'type': 'clipboard.item.end',
        'requestId': request,
        'index': index,
        'sha256': base.digest,
      });
      await base.settle();
    }

    test('a paste in the desktop has not asked for its files yet', () async {
      await copiedHere();
      hostSays(waiting: true);
      await base.settle();
      expect(await broken(), lost());
      expect(session.takePasteNotice(), isNull, reason: 'once');
    });

    test('a file goes to the desktop', () async {
      final id = await copiedHere(first: 8 * 1024 * 1024);
      hostSays(waiting: true);
      await read(id, 0, whole: false);
      expect(session.pulling, isTrue);
      expect(await broken(), lost());
    });

    test('the second file is still to go', () async {
      final id = await copiedHere();
      hostSays(waiting: true);
      await read(id, 0);
      expect(session.resting, isTrue, reason: 'Explorer writes the first one');
      expect(await broken(), lost());
    });

    test('the desktop has read both files', () async {
      final id = await copiedHere();
      hostSays(waiting: true);
      await read(id, 0);
      await read(id, 1);
      expect(session.userWaiting, isTrue, reason: 'the Host says so a while');
      expect(await broken(), isNull);
    });

    test('a program of the desktop reads on its own', () async {
      final id = await copiedHere(first: 8 * 1024 * 1024);
      await read(id, 0, whole: false);
      expect(session.pulling, isTrue);
      expect(await broken(), isNull);
    });

    test('a file comes to this PC', () async {
      final id = await copiedThere();
      bridge.platform(ClipboardPullOperation(true, offerId: id));
      await pull(id, 0);
      expect(await broken(), lost());
    });

    test('the second file is still to come', () async {
      final id = await copiedThere();
      bridge.platform(ClipboardPullOperation(true, offerId: id));
      await arrive(await pull(id, 0), 0);
      expect(session.resting, isTrue, reason: 'Explorer writes the first one');
      expect(await broken(), lost());
    });

    test('this PC has read both files and Explorer still writes', () async {
      final id = await copiedThere();
      bridge.platform(ClipboardPullOperation(true, offerId: id));
      await arrive(await pull(id, 0), 0);
      await arrive(await pull(id, 1), 1);
      expect(session.userWaiting, isTrue, reason: 'its operation is open');
      expect(await broken(), isNull);
    });

    test('the user cancelled the copy a moment ago', () async {
      final id = await copiedThere();
      await pull(id, 0);
      await session.cancelTransfer();
      expect(await broken(), isNull);
    });

    test('the user ends the connection', () async {
      final id = await copiedHere(first: 8 * 1024 * 1024);
      hostSays(waiting: true);
      await read(id, 0, whole: false);
      await session.close(reason: 'clipboard_session_closed');
      expect(session.takePasteNotice(), isNull);
    });
  });

  test('a held Ctrl+V is told, a copy that only goes along is not', () async {
    for (final pastes in [true, false]) {
      final f = echo.Fixture(echo.Content.text('first'));
      await f.connect();
      await f.acceptOutgoing();
      f.bridge.userCopy(echo.Content.text('second'));
      await f.socket.next('clipboard.begin');
      final pasting = pastes ? f.session.preparePaste() : null;
      await base.settle();
      expect(f.session.holdingPaste, pastes);
      await f.socket.close();
      expect(await (pasting ?? Future.value(false)), isFalse);
      expect(f.session.takePasteNotice(), pastes ? lost() : isNull);
      await f.session.close();
    }
  });

  testWidgets(
    'The remote view says it once, also when the clipboard is back in a second',
    (t) async {
      final stream = _Stream();
      await connected(t, stream.session, stream.socket);
      await openView(t, () async => stream.session);
      await stream.ready(t);
      await stream.pasting(t);
      expect(find.text(lost()), findsNothing);
      await stream.channels.single.close();
      await _Stream.turns(t);
      expect(find.text(lost()), findsOneWidget);
      await t.pump(const Duration(seconds: 1));
      await _Stream.turns(t);
      expect(stream.channels, hasLength(2));
      await stream.ready(t);
      await t.pump(const Duration(seconds: 4));
      expect(find.text(lost()), findsOneWidget, reason: 'long enough to read');
      await t.pump(const Duration(seconds: 2));
      expect(find.text(lost()), findsNothing);
      // The next loss finds nobody waiting.
      await stream.channels.last.close();
      await _Stream.turns(t);
      expect(find.text(lost()), findsNothing);
      await t.pumpWidget(const SizedBox.shrink());
      await stream.close(t);
    },
  );

  for (final (name, byUser) in [
    ('A copy that fell with its whole connection is told with the next picture', false),
    ('A connection the user ended leaves nothing to say in the next one', true),
  ]) {
    testWidgets(name, (t) async {
      final notices = ClipboardNotices();
      final shown = <String>[];
      final first = _Stream(), second = _Stream();
      RemoteSession? current;
      void watch() => notices.watch(
        () => current,
        (message, _, _) => shown.add(message),
      );
      await connected(t, first.session, first.socket);
      await first.ready(t);
      await first.pasting(t);
      current = first.session..addListener(watch);
      if (!byUser) {
        // As the view does it: the network of this device is gone.
        unawaited(first.session.networkLost());
      } else {
        unawaited(first.session.close());
      }
      await _Stream.turns(t);
      expect(first.session.closed, isTrue);
      expect(shown, isEmpty, reason: 'the view speaks of the connection now');
      current = second.session..addListener(watch);
      await connected(t, second.session, second.socket);
      await second.ready(t);
      t.binding.scheduleFrame();
      await _Stream.turns(t);
      expect(shown, byUser ? isEmpty : [lost()]);
      await first.close(t);
      await second.close(t);
    });
  }

  testWidgets('On a phone it takes two lines at most, in both languages', (
    t,
  ) async {
    t.view.physicalSize = const Size(1080, 2400);
    t.view.devicePixelRatio = 3;
    addTearDown(t.view.reset);
    await t.runAsync(() async {
      final font = FontLoader('Pretendard');
      for (final weight in ['Regular', 'Medium', 'SemiBold', 'Bold']) {
        font.addFont(
          File('assets/fonts/Pretendard-$weight.otf').readAsBytes().then(
            ByteData.sublistView,
          ),
        );
      }
      await font.load();
    });
    for (final language in ['ko', 'en']) {
      AppLanguageController.debugSystemLanguage = language;
      AppLanguageController.instance.debugReset();
      await t.pumpWidget(
        MaterialApp(
          theme: buildAppTheme(),
          home: Scaffold(
            // As the phone's remote view places it.
            body: Padding(
              padding: const EdgeInsets.symmetric(horizontal: 12),
              child: AndroidRemoteNotice(message: lost()),
            ),
          ),
        ),
      );
      final text = find.descendant(
        of: find.byKey(const Key('android-remote-notice-message')),
        matching: find.byType(RichText),
      );
      expect(
        (t.getSize(text).height / (13 * 1.35)).round(),
        2,
        reason: '$language: ${lost()}',
      );
    }
  });
}
