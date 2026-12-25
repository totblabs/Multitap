import 'dart:async';
import 'dart:convert';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_limits.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/native_clipboard.dart';

import 'clipboard_onpaste_test.dart' as paste;
import 'clipboard_pull_test.dart' as pull;
import 'clipboard_session_test.dart' as base;

// manifest-on-paste-v1 in the session: a copy that is not small is announced without its list, and the list is made when the desktop
// pastes. The walk and the reading themselves are native (client_clipboard_smoke); the whole path is in e2e/.
class DeferredClipboard extends paste.OnPasteClipboard implements ClipboardDeferredBridge {
  @override
  bool get supportsDeferred => true;
  bool deferredOn = false;
  @override
  set deferred(bool value) => deferredOn = value;
  @override
  Future<void> publishDeferredOffer(String owner, String offerId) async => events.add('publishDeferredOffer');

  Completer<ClipboardManifest> walk = Completer();
  final walks = <String>[], walksCancelled = <String>[];
  @override
  Future<ClipboardManifest> manifestWalk(String owner, String offerId, String walk) {
    walks.add(offerId);
    return this.walk.future;
  }

  @override
  Future<void> manifestCancel(String owner, String walk) async => walksCancelled.add(walk);
  @override
  Future<void> manifestDeliver(String owner, String offerId, List<ClipboardItem> entries) async {}
  @override
  Future<void> manifestFail(String owner, String offerId, String reason) async {}
  @override
  Future<void> manifestProgress(String owner, String offerId) async {}
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  // The desktop waits for the list in one call and answers nothing else meanwhile. Reading the contents of a .zip or a phone's photos
  // takes minutes, so what is copied on this PC in that time waits behind it instead of ending after the idle time.
  test('a newer copy waits while this PC makes the list of a paste; a list that stops lets it end', () async {
    final socket = base.ClipboardSocket(), bridge = DeferredClipboard();
    final session = ClipboardSession(
      policy: const ClipboardPolicy.all(),
      url: Uri.parse('wss://cloud.example.com/api/v1/sessions/${base.sessionId}/clipboard'),
      token: 'test-token',
      sessionId: base.sessionId,
      bridge: bridge,
      dialer: (url, token) async => socket,
      pullLinger: Duration.zero,
      idleTimeout: const Duration(milliseconds: 600),
    );
    addTearDown(session.close);
    final starting = session.start();
    await base.settle();
    socket.emit({...paste.onPasteReady(), 'clipboardDeferred': clipboardDeferredProtocol});
    await starting;
    expect(session.deferredManifest, isTrue);
    expect(bridge.deferredOn, isTrue);

    bridge.offerCapture = const ClipboardCapture(format: 'tree', items: [], offer: true, deferred: true);
    final offering = session.sendLocal();
    final offer = await socket.nextMessage('clipboard.offer');
    expect(offer['deferred'], isTrue);
    final id = offer['requestId'] as String;
    socket.emit({'type': 'clipboard.complete', 'requestId': id});
    await offering;
    socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': id});
    await base.settle();
    expect(bridge.walks, [id]);

    bridge.offerCapture = null;
    Object? ended;
    final copying = session.sendLocal().then<void>((_) => ended = 'sent', onError: (Object failure) => ended = failure);
    final copy = (await socket.nextMessage('clipboard.begin'))['requestId'];
    // Four idle times of reading, with progress (the session looks at its deadline every second).
    for (var n = 1; n <= 24; n++) {
      await Future<void>.delayed(const Duration(milliseconds: 100));
      bridge.platform(ClipboardPullManifestProgress(id, n, n * 4096));
    }
    await base.settle();
    expect(ended, isNull);
    expect(session.error, isNull);
    expect(socket.sent.where((m) => m['type'] == 'clipboard.manifest.progress'), hasLength(24));
    // The reading stops moving: the copy ends on its own, the list request stays the relay's to end.
    await copying.timeout(const Duration(seconds: 5));
    expect(ended, isA<Object>().having((e) => '$e', 'failure', contains('clipboard_timeout')));
    expect(socket.sent.where((m) => m['requestId'] == copy).last['type'], isIn(['clipboard.cancel', 'clipboard.chunk', 'clipboard.item.end']));
    bridge.walk.completeError(PlatformException(code: 'clipboard_cancelled'));
    await base.settle();
    expect(session.ready, isTrue);
  });

  // Making the list may take minutes, and Explorer may ask "replace or skip" before the first file: copies made meanwhile go first.
  test('copies made while a paste waits for its list, or before its first file, do not push it out', () async {
    final socket = base.ClipboardSocket(), bridge = DeferredClipboard();
    final session = ClipboardSession(
      policy: const ClipboardPolicy.all(),
      url: Uri.parse('wss://cloud.example.com/api/v1/sessions/${base.sessionId}/clipboard'),
      token: 'test-token',
      sessionId: base.sessionId,
      bridge: bridge,
      dialer: (url, token) async => socket,
      pullLinger: Duration.zero,
    );
    addTearDown(session.close);
    final starting = session.start();
    await base.settle();
    socket.emit({...paste.onPasteReady(), 'clipboardDeferred': clipboardDeferredProtocol});
    await starting;
    bridge.offerCapture = const ClipboardCapture(format: 'tree', items: [], offer: true, deferred: true);
    Future<String> copy() async {
      final offering = session.sendLocal();
      final id = (await socket.nextMessage('clipboard.offer'))['requestId'] as String;
      socket.emit({'type': 'clipboard.complete', 'requestId': id});
      await offering;
      return id;
    }

    final pasted = await copy();
    socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': pasted});
    await base.settle();
    for (var n = 0; n < 3; n++) {
      await copy();
    }
    bridge.files[pasted] = [Uint8List.fromList([1, 2, 3])];
    bridge.walk.complete(ClipboardManifest(items: [pull.tree('a.bin', 3)], tops: 1, skipped: 0));
    expect((await socket.nextMessage('clipboard.manifest.begin'))['offerId'], pasted);
    for (var n = 0; n < 3; n++) {
      await copy();
    }
    socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-2', 'offerId': pasted, 'index': 0, 'offset': 0});
    expect((await socket.nextMessage('clipboard.chunk'))['data'], base64Encode([1, 2, 3]));
    expect(socket.sent.where((m) => m['type'] == 'clipboard.error'), isEmpty);
  });
}
