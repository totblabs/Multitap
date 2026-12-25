import 'dart:async';
import 'dart:typed_data';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_limits.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/native_clipboard.dart';
import 'package:multitap_client/l10n/l10n.dart';

import 'clipboard_deferred_test.dart' as later;
import 'clipboard_onpaste_test.dart' as paste;
import 'clipboard_session_test.dart' as base;

// file-drop-v1 in the session: files dropped on the picture are handed over with their place, read like a paste, and whatever becomes of
// them but "taken" is told. The desktop's side is the Host's (clipboard_drop_test), the files' side native (client_clipboard_smoke).
class DropClipboard extends later.DeferredClipboard implements ClipboardDropBridge {
  @override
  bool supportsDrop = true;
  final kept = <(String, int)>[], released = <String>[];
  Object? keepFailure;
  Completer<void>? keepGate;
  @override
  Future<void> keepDrop(String owner, String offerId, int token) async {
    await keepGate?.future;
    if (keepFailure != null) throw keepFailure!;
    kept.add((offerId, token));
  }

  @override
  Future<void> releaseDrop(String owner, String offerId) async => released.add(offerId);
}

Map<String, dynamic> dropReady({Map<String, dynamic>? policy}) => {
  ...paste.onPasteReady(policy: policy),
  'clipboardDeferred': clipboardDeferredProtocol,
  'clipboardDrop': clipboardDropProtocol,
};

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  late base.ClipboardSocket socket;
  late DropClipboard bridge;
  late ClipboardSession session;
  ClipboardSession make({ClipboardBridge? with_, Duration silence = const Duration(seconds: 30)}) => ClipboardSession(
    policy: const ClipboardPolicy.all(),
    url: Uri.parse('wss://cloud.example.com/api/v1/sessions/${base.sessionId}/clipboard'),
    token: 'test-token',
    sessionId: base.sessionId,
    bridge: with_ ?? bridge,
    dialer: (url, token) async => socket,
    pullLinger: Duration.zero,
    dropSilence: silence,
  );
  Future<void> connect([Map<String, dynamic>? ready]) async {
    final starting = session.start();
    await base.settle();
    socket.emit(ready ?? dropReady());
    await starting;
  }

  setUp(() {
    socket = base.ClipboardSocket();
    bridge = DropClipboard();
    session = make();
  });
  tearDown(() async => session.close());

  test('only an app that can hold dropped files says so, on top of the deferred manifest', () async {
    expect(session.dialHeaders[clipboardDropHeader], '1');
    bridge.supportsDrop = false;
    expect(session.dialHeaders.containsKey(clipboardDropHeader), isFalse);
    expect(make(with_: later.DeferredClipboard()).dialHeaders.containsKey(clipboardDropHeader), isFalse);
  });

  test('a drop is handed over with its place, its list and files are answered, and what is taken needs no word', () async {
    await connect();
    expect(session.takesDrops, isTrue);
    expect(session.filesToRemote, isTrue);
    final list = Completer<ClipboardManifest>();
    bridge.walk = list;
    bridge.source = [Uint8List.fromList([1, 2, 3])];
    await session.dropFiles(41, x: 0.25, y: 0.5);
    expect(bridge.kept, [('drop-1', 41)]);
    final sent = await socket.nextMessage('clipboard.drop');
    expect(sent, {'type': 'clipboard.drop', 'requestId': 'drop-1', 'x': 0.25, 'y': 0.5});
    // Somebody waits: the card may show how far it is.
    expect(session.userWaiting, isTrue);
    socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': 'drop-1'});
    await base.settle();
    expect(bridge.walks, ['drop-1']);
    list.complete(
      const ClipboardManifest(tops: 1, skipped: 0, items: [ClipboardItem(size: 3, name: '보고서.hwp', kind: 'file', mtime: 0)]),
    );
    final begun = await socket.nextMessage('clipboard.manifest.begin');
    expect(begun['offerId'], 'drop-1');
    expect(begun['files'], 1);
    socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-1', 'result': 'taken'});
    await base.settle();
    expect(session.userWaiting, isFalse);
    expect(session.takePasteNotice(), isNull);
    // Taken, not finished: a program may read the files for as long as it likes.
    expect(bridge.released, isEmpty);
    // The next one counts on, and names the output it was dropped on.
    await session.dropFiles(42, x: 1, y: 0, track: '1');
    expect(await socket.nextMessage('clipboard.drop'), {
      'type': 'clipboard.drop',
      'requestId': 'drop-2',
      'x': 1,
      'y': 0,
      'track': '1',
    });
    expect(session.ready, isTrue);
  });

  test('a place that takes nothing, a desktop that is busy and a drop that failed are each told once', () async {
    await connect();
    Future<String?> answered(Map<String, dynamic> result) async {
      await session.dropFiles(1, x: 0, y: 0);
      final id = (await socket.nextMessage('clipboard.drop'))['requestId'];
      socket.emit({'type': 'clipboard.drop.result', 'requestId': id, ...result});
      await base.settle();
      expect(bridge.released, contains(id));
      final notice = session.takePasteNotice();
      expect(session.takePasteNotice(), isNull);
      return notice;
    }

    expect(await answered({'result': 'refused'}), l10n.dropPlaceTakesNoFiles);
    expect(await answered({'result': 'failed', 'reason': 'clipboard_busy'}), l10n.dropDesktopBusy);
    expect(await answered({'result': 'failed', 'reason': 'clipboard_timeout'}), l10n.desktopDidntRespondTime);
    expect(await answered({'result': 'failed', 'reason': 'clipboard_transfer_failed'}), l10n.couldntDropFiles);
    expect(
      await answered({'result': 'failed', 'reason': 'unsupported_clipboard_format'}),
      l10n.dropProgramTakesSmallFiles,
    );
    expect(await answered({'result': 'failed', 'reason': 'clipboard_cancelled'}), isNull);
    expect(session.ready, isTrue);
    // The answer to a drop this side no longer waits for changes nothing.
    socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-1', 'result': 'refused'});
    await base.settle();
    expect(session.takePasteNotice(), isNull);
    expect(session.ready, isTrue);
  });

  test('a file that is gone is told by the transfer itself, not a second time by the drop', () async {
    await connect();
    await session.dropFiles(1, x: 0, y: 0);
    socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': 'drop-1'});
    await base.settle();
    bridge.walk.completeError(PlatformException(code: 'clipboard_file_unavailable'));
    expect((await socket.nextMessage('clipboard.error'))['reason'], 'clipboard_file_unavailable');
    await base.settle();
    expect(session.error, 'clipboard_file_unavailable');
    socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-1', 'result': 'failed', 'reason': 'clipboard_file_unavailable'});
    await base.settle();
    expect(session.takePasteNotice(), isNull);
    expect(session.ready, isTrue);
  });

  test('a file of one drop that is gone does not silence what became of the other', () async {
    await connect();
    await session.dropFiles(1, x: 0, y: 0);
    await session.dropFiles(2, x: 1, y: 1);
    socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': 'drop-1'});
    await base.settle();
    bridge.walk.completeError(PlatformException(code: 'clipboard_file_unavailable'));
    expect((await socket.nextMessage('clipboard.error'))['reason'], 'clipboard_file_unavailable');
    await base.settle();
    socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-1', 'result': 'failed', 'reason': 'clipboard_file_unavailable'});
    await base.settle();
    expect(session.takePasteNotice(), isNull);
    socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-2', 'result': 'failed', 'reason': 'clipboard_transfer_failed'});
    await base.settle();
    expect(session.takePasteNotice(), l10n.couldntDropFiles);
  });

  test('a desktop that says nothing does not keep the user waiting; one that asked for the files may take its time', () async {
    await session.close();
    socket = base.ClipboardSocket();
    session = make(silence: const Duration(milliseconds: 60));
    await connect();
    await session.dropFiles(1, x: 0, y: 0);
    expect((await socket.nextMessage('clipboard.offer.withdraw'))['requestId'], 'drop-1');
    expect(session.takePasteNotice(), l10n.desktopDidntRespondTime);
    expect(bridge.released, ['drop-1']);
    expect(session.userWaiting, isFalse);
    await session.dropFiles(2, x: 0, y: 0);
    socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': 'drop-2'});
    await Future<void>.delayed(const Duration(milliseconds: 200));
    expect(session.takePasteNotice(), isNull);
    expect(session.userWaiting, isTrue);
    socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-2', 'result': 'taken'});
    bridge.walk.completeError(PlatformException(code: 'clipboard_cancelled'));
    await base.settle();
  });

  test('nothing is handed over where files may not go, or by an app or a desktop that does not know drops', () async {
    await connect(dropReady(policy: {'textToRemote': true, 'textToLocal': true, 'filesToRemote': false, 'filesToLocal': true}));
    expect(session.takesDrops, isTrue);
    expect(session.filesToRemote, isFalse);
    await session.dropFiles(1, x: 0, y: 0);
    expect(session.takePasteNotice(), l10n.couldntDropFiles);
    expect(bridge.kept, isEmpty);
    await session.close();
    socket = base.ClipboardSocket();
    session = make();
    await connect({...paste.onPasteReady(), 'clipboardDeferred': clipboardDeferredProtocol});
    expect(session.takesDrops, isFalse);
    await session.dropFiles(1, x: 0, y: 0);
    expect(session.takePasteNotice(), l10n.couldntDropFiles);
    expect(socket.sent.where((m) => m['type'] == 'clipboard.drop'), isEmpty);
    await session.close();
    // The relay never confirms what was not asked for.
    socket = base.ClipboardSocket();
    session = make(with_: later.DeferredClipboard());
    final starting = session.start().catchError((Object _) {});
    await base.settle();
    socket.emit(dropReady());
    await starting;
    expect(session.ready, isFalse);
  });

  test('files the platform no longer holds, and a channel that breaks under a drop, are told', () async {
    await connect();
    bridge.keepFailure = PlatformException(code: 'clipboard_offer_expired');
    await session.dropFiles(1, x: 0, y: 0);
    expect(session.takePasteNotice(), l10n.couldntDropFiles);
    expect(socket.sent.where((m) => m['type'] == 'clipboard.drop'), isEmpty);
    bridge.keepFailure = null;
    await session.dropFiles(2, x: 0, y: 0);
    // The number of a drop that never left is not used again.
    expect((await socket.nextMessage('clipboard.drop'))['requestId'], 'drop-2');
    await session.close();
    expect(session.takePasteNotice(), l10n.couldntDropFiles);
  });

  test('copies and drops do not push each other out', () async {
    await connect();
    for (var i = 1; i <= 4; i++) {
      await session.dropFiles(i, x: 0, y: 0);
      socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-$i', 'result': 'taken'});
    }
    bridge.offerCapture = const ClipboardCapture(format: 'tree', items: [], offer: true, deferred: true);
    final copies = <String>[];
    for (var i = 0; i < 2; i++) {
      final offering = session.sendLocal();
      final id = (await socket.nextMessage('clipboard.offer'))['requestId'] as String;
      socket.emit({'type': 'clipboard.complete', 'requestId': id});
      await offering;
      copies.add(id);
    }
    var n = 0;
    Future<String> pull(String offer) async {
      final id = 'pullh-${++n}';
      socket.emit({'type': 'clipboard.pull', 'requestId': id, 'offerId': offer, 'index': 0, 'offset': 0});
      final answer = await socket.nextMessage('clipboard.error').timeout(const Duration(seconds: 2), onTimeout: () => {'reason': 'served'});
      expect(answer['requestId'] ?? id, id);
      return answer['reason'] as String;
    }

    // An offer that is not kept is refused as expired; a kept one goes as far as the platform's own answer.
    bridge.openFailure = PlatformException(code: 'clipboard_file_unavailable');
    for (final offer in ['drop-1', 'drop-4', ...copies]) {
      expect(await pull(offer), 'clipboard_file_unavailable', reason: offer);
    }
    await session.dropFiles(5, x: 0, y: 0);
    expect(await pull('drop-5'), 'clipboard_file_unavailable');
    expect(await pull('drop-1'), 'clipboard_offer_expired');
    for (final offer in copies) {
      expect(await pull(offer), 'clipboard_file_unavailable', reason: offer);
    }
  });
}
