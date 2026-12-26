import 'dart:async';
import 'dart:convert';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_limits.dart';
import 'package:multitap_client/data/clipboard_pull.dart';
import 'package:multitap_client/data/native_clipboard.dart';

import 'clipboard_pull_test.dart' as fixture;

/// A copy made in one desktop and pasted in another: the session of the first
/// desktop fetches the bytes, and only the session of the second one, where the
/// user is, shows the transfer and says how it ended.
void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  late fixture.PullClipboard bridge;
  late List<Map<String, dynamic>> sent;
  late List<String> failed, failedRelayed;
  late ClipboardPulls pulls;

  setUp(() {
    bridge = fixture.PullClipboard();
    sent = [];
    failed = [];
    failedRelayed = [];
    pulls = ClipboardPulls(
      owner: 'between-desktops-fixture',
      bridge: bridge,
      send: (message) => sent.add(Map<String, dynamic>.of(message)),
      limits: () => ClipboardLimits.pullProfile,
      idPrefix: 'pullc',
      changed: () {},
      started: () {},
      failed: failed.add,
      failedRelayed: failedRelayed.add,
      mayServe: (_) => true,
      linger: const Duration(milliseconds: 30),
      betweenFiles: const Duration(milliseconds: 300),
    )..start();
    pulls.offerPublished('copy', [
      fixture.tree('a.bin', 4),
      fixture.tree('b.bin', 4),
    ]);
  });

  tearDown(() => pulls.close('clipboard_session_closed'));

  Future<Map<String, dynamic>> request(
    int range,
    int index, {
    required bool relayed,
  }) async {
    bridge.platform(
      ClipboardPullRequest(range, 'copy', index, 0, relayed: relayed),
    );
    await Future<void>.value();
    return sent.lastWhere((message) => message['type'] == 'clipboard.pull');
  }

  Future<void> receive(Map<String, dynamic> pull, int index) async {
    await pulls.handle({
      'type': 'clipboard.chunk',
      'requestId': pull['requestId'],
      'index': index,
      'offset': 0,
      'data': base64Encode([1, 2, 3, 4]),
    });
    await pulls.handle({
      'type': 'clipboard.item.end',
      'requestId': pull['requestId'],
      'index': index,
      'sha256': 'a' * 64,
    });
  }

  test('the bytes are fetched, and nobody is waiting at this session', () async {
    final pull = await request(1, 0, relayed: true);
    expect(pull['offerId'], 'copy');
    expect(pulls.active, isTrue);
    expect(pulls.userWaiting, isFalse, reason: 'the pasting desktop shows it');
    await receive(pull, 0);
    expect(pulls.active, isTrue, reason: 'the next file is still to come');
    expect(pulls.userWaiting, isFalse, reason: 'also between two files');
    await receive(await request(2, 1, relayed: true), 1);
    expect(pulls.active, isFalse);
  });

  test('a paste of the same copy on this PC is shown here again', () async {
    await receive(await request(1, 0, relayed: true), 0);
    expect(pulls.userWaiting, isFalse);
    await request(2, 0, relayed: false);
    expect(pulls.userWaiting, isTrue);
  });

  test('the pasting side names the desktop the copy was made in', () async {
    const items = [ClipboardItem(size: 4, name: 'a.bin', kind: 'file')];
    pulls.offerSent('theirs', const [], from: 'DesignPC');
    pulls.offerSent('theirs', items); // its list, walked for the paste
    pulls.offerSent('mine', items);
    bridge.files['theirs'] = bridge.files['mine'] = [Uint8List(4)];
    Future<String?> servedFrom(String offerId, String requestId) async {
      unawaited(
        pulls.handle({
          'type': 'clipboard.pull',
          'requestId': requestId,
          'offerId': offerId,
          'index': 0,
          'offset': 0,
        }),
      );
      await Future<void>.value();
      final shown = pulls.progress;
      expect(shown?.sending, isTrue, reason: offerId);
      await pulls.handle({'type': 'clipboard.cancel', 'requestId': requestId});
      return shown?.from;
    }

    expect(await servedFrom('theirs', 'pullh-1'), 'DesignPC');
    expect(await servedFrom('mine', 'pullh-2'), isNull);
    // Dragged out of its window and dropped here (desktop-drag-v1); files of this PC name none.
    for (final (index, from) in ['DesignPC', null].indexed) {
      pulls.dropOffered('drop-$index', from: from);
      pulls.offerSent('drop-$index', items);
      bridge.files['drop-$index'] = [Uint8List(4)];
      expect(await servedFrom('drop-$index', 'pullh-${index + 3}'), from);
    }
  });

  test('a paste the peer ends stops the read under way, and what waits behind it never starts', () async {
    final waiting = _WaitingClipboard();
    final serving = ClipboardPulls(
      owner: 'between-desktops-serving',
      bridge: waiting,
      send: (message) => sent.add(Map<String, dynamic>.of(message)),
      limits: () => ClipboardLimits.pullProfile,
      idPrefix: 'pullc',
      changed: () {},
      started: () {},
      failed: failed.add,
      failedServing: (code, {required offerId, required record}) => failed.add(code),
      mayServe: (_) => true,
      depth: 4,
    )..start();
    addTearDown(() => serving.close('clipboard_session_closed'));
    serving.offerSent('theirs', [
      fixture.tree('a.bin', 4),
      fixture.tree('b.bin', 4),
    ], from: 'DesignPC');
    waiting.files['theirs'] = [Uint8List(4), Uint8List(4)];
    Map<String, dynamic> pull(String id, int index) => {
      'type': 'clipboard.pull',
      'requestId': id,
      'offerId': 'theirs',
      'index': index,
      'offset': 0,
    };
    // The session's lane: each message after the one before it is done.
    var lane = Future<void>.value();
    void arrives(Map<String, dynamic> message) {
      serving.peerEnds(message);
      lane = lane.then((_) => serving.handle(message));
    }

    waiting.silent = true;
    arrives(pull('pullh-1', 0));
    arrives(pull('pullh-2', 1));
    await pumpEventQueue();
    expect(waiting.reads, 1, reason: 'waits for the other desktop');
    expect(waiting.closes, 0);
    arrives({'type': 'clipboard.cancel', 'requestId': 'pullh-1'});
    arrives({'type': 'clipboard.cancel', 'requestId': 'pullh-2'});
    await lane.timeout(const Duration(seconds: 1));
    expect(waiting.closes, greaterThan(0));
    expect(waiting.opened, [('theirs', 0, 0)], reason: 'the second file is not opened');
    expect(failed, isEmpty, reason: 'a cancelled paste is no failure');
    expect(sent, isEmpty, reason: 'the peer knows: it ended them itself');

    // The next paste is served as usual.
    waiting.silent = false;
    arrives(pull('pullh-3', 0));
    await lane;
    expect(sent.map((message) => message['type']), ['clipboard.chunk', 'clipboard.item.end']);
  });

  test("the first desktop keeps a copy another one is half way through, not one that was pasted whole", () async {
    await receive(await request(1, 0, relayed: true), 0);
    final now = DateTime.now();
    expect(pulls.pasting('copy'), isTrue);
    expect(pulls.pasting('copy', at: now.add(const Duration(minutes: 5))), isTrue, reason: '"replace or skip"');
    expect(pulls.pasting('copy', at: now.add(const Duration(minutes: 20))), isFalse);
    await receive(await request(2, 1, relayed: true), 1);
    expect(pulls.pasting('copy', at: now.add(const Duration(seconds: 30))), isFalse);
  });

  test('a failure is told to the pasting desktop only', () async {
    final pull = await request(1, 0, relayed: true);
    await pulls.handle({
      'type': 'clipboard.error',
      'requestId': pull['requestId'],
      'reason': 'clipboard_selected_file_changed',
    });
    expect(failed, isEmpty);
    expect(failedRelayed, ['clipboard_selected_file_changed']);

    bridge.platform(
      const ClipboardPullFailed(1, 0, 'clipboard_timeout', relayed: true),
    );
    await Future<void>.value();
    expect(failed, isEmpty);
    expect(failedRelayed.last, 'clipboard_timeout');

    final own = await request(3, 0, relayed: false);
    await pulls.handle({
      'type': 'clipboard.error',
      'requestId': own['requestId'],
      'reason': 'clipboard_selected_file_changed',
    });
    expect(failed, ['clipboard_selected_file_changed']);
  });
}

/// A platform whose read waits for another desktop's bytes until it is closed.
class _WaitingClipboard extends fixture.PullClipboard {
  bool silent = false;
  int closes = 0;
  Completer<Uint8List>? _read;

  @override
  Future<Uint8List> pullRead(String owner, int length) {
    if (!silent) return super.pullRead(owner, length);
    reads++;
    return (_read = Completer<Uint8List>()).future;
  }

  @override
  Future<void> pullClose(String owner) async {
    closes++;
    final read = _read;
    _read = null;
    read?.completeError(PlatformException(code: 'clipboard_cancelled'));
    await super.pullClose(owner);
  }
}
