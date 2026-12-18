import 'dart:convert';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_limits.dart';
import 'package:multitap_client/data/clipboard_pull.dart';
import 'package:multitap_client/data/native_clipboard.dart';

import 'clipboard_pull_test.dart' as fixture;

/// A paste of several files on this PC: Explorer asks for each file only after
/// it has written (and Defender has scanned) the one before. The progress
/// notice stays through that gap, so three files are one notice (1/3, 2/3,
/// 3/3), not three notices.
void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  late fixture.PullClipboard bridge;
  late List<Map<String, dynamic>> sent;
  late ClipboardPulls pulls;

  setUp(() {
    bridge = fixture.PullClipboard();
    sent = [];
    pulls = ClipboardPulls(
      owner: 'between-files-fixture',
      bridge: bridge,
      send: (message) => sent.add(Map<String, dynamic>.of(message)),
      limits: () => ClipboardLimits.pullProfile,
      idPrefix: 'pullc',
      changed: () {},
      started: () {},
      failed: (_) {},
      mayServe: (_) => true,
      linger: const Duration(milliseconds: 30),
      betweenFiles: const Duration(milliseconds: 600),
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
    String offer = 'copy',
  }) async {
    bridge.platform(ClipboardPullRequest(range, offer, index, 0));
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

  test('the notice waits for the next file of the paste, and ends with the last', () async {
    await receive(await request(1, 0), 0);
    await Future<void>.delayed(const Duration(milliseconds: 200));
    expect(
      pulls.active,
      isTrue,
      reason: 'longer than the short linger: the second file is still to come',
    );
    expect(pulls.progress?.fileIndex, 1);
    expect(pulls.progress?.fileCount, 2);
    expect(pulls.progress?.transferred, 4);
    expect(pulls.progress?.total, 8);

    await receive(await request(2, 1), 1);
    expect(pulls.active, isFalse, reason: 'the last file ended');
  });

  test('a cancelled file keeps only the short linger', () async {
    final pull = await request(1, 0);
    await pulls.handle({
      'type': 'clipboard.chunk',
      'requestId': pull['requestId'],
      'index': 0,
      'offset': 0,
      'data': base64Encode([1, 2]),
    });
    await pulls.handle({
      'type': 'clipboard.cancel',
      'requestId': pull['requestId'],
    });
    await Future<void>.delayed(const Duration(milliseconds: 200));
    expect(pulls.active, isFalse);
  });

  test('a paste after a cancelled one counts from zero', () async {
    final pull = await request(1, 0);
    await pulls.handle({
      'type': 'clipboard.chunk',
      'requestId': pull['requestId'],
      'index': 0,
      'offset': 0,
      'data': base64Encode([1, 2]),
    });
    await pulls.handle({
      'type': 'clipboard.cancel',
      'requestId': pull['requestId'],
    });
    await receive(await request(2, 0), 0);
    expect(pulls.progress?.transferred, 4, reason: 'not 2 + 4');
    expect(pulls.progress?.total, 8);
  });

  // An empty file is never pulled: the platform makes it from its size. A
  // copy whose first file by name is empty (.gitkeep) starts at index 1.
  test('a second paste of a copy whose first file is empty counts from zero', () async {
    pulls.offerPublished('empty-first', [
      fixture.tree('.gitkeep', 0),
      fixture.tree('a.bin', 4),
      fixture.tree('b.bin', 4),
    ]);
    await receive(await request(1, 1, offer: 'empty-first'), 1);
    expect(pulls.active, isTrue, reason: 'b.bin is still to come');
    expect(pulls.progress?.fileName, 'a.bin', reason: 'the file that just ended, not the empty one');
    expect(pulls.progress?.fileIndex, 2);
    await receive(await request(2, 2, offer: 'empty-first'), 2);
    expect(pulls.active, isFalse, reason: 'the last file it pulls ended');
    // The same copy pasted into another folder.
    final again = await request(3, 1, offer: 'empty-first');
    expect(pulls.progress?.transferred, 0, reason: 'not 8 of 8 from its first byte');
    expect(pulls.progress?.total, 8);
    await receive(again, 1);
    expect(pulls.progress?.transferred, 4);
  });

  test('the desktop pasting a copy of this PC twice counts the second from zero', () async {
    final shown = <int>[];
    late final ClipboardPulls serving;
    serving = ClipboardPulls(
      owner: 'between-files-serving',
      bridge: bridge,
      send: (message) => sent.add(Map<String, dynamic>.of(message)),
      limits: () => ClipboardLimits.pullProfile,
      idPrefix: 'pulls',
      changed: () {
        final progress = serving.progress;
        if (progress != null && progress.sending) {
          shown.add(progress.transferred);
        }
      },
      started: () {},
      failed: (_) {},
      mayServe: (_) => true,
      linger: const Duration(milliseconds: 30),
      betweenFiles: const Duration(milliseconds: 600),
    )..start();
    addTearDown(() => serving.close('clipboard_session_closed'));
    serving.offerSent('own', [
      fixture.tree('.gitkeep', 0),
      fixture.tree('a.bin', 4),
      fixture.tree('b.bin', 4),
    ]);
    bridge.files['own'] = [Uint8List(0), Uint8List(4), Uint8List(4)];
    Future<void> serve(String id, int index) async {
      await serving.handle({
        'type': 'clipboard.pull',
        'requestId': id,
        'offerId': 'own',
        'index': index,
        'offset': 0,
      });
      await Future<void>.delayed(const Duration(milliseconds: 30));
    }

    await serve('pullh-1', 1);
    await serve('pullh-2', 2);
    expect(
      sent.where((message) => message['type'] == 'clipboard.item.end'),
      hasLength(2),
    );
    expect(shown.last, 8);
    shown.clear();
    await serve('pullh-3', 1);
    expect(
      sent.where((message) => message['type'] == 'clipboard.item.end'),
      hasLength(3),
    );
    expect(shown, isNotEmpty);
    expect(shown.every((bytes) => bytes <= 4), isTrue, reason: '$shown: not 8 of 8 from its first byte');
    expect(shown.last, 4);
  });

  test('the notice ends after the wait when the next file never comes', () async {
    await receive(await request(1, 0), 0);
    await Future<void>.delayed(const Duration(milliseconds: 900));
    expect(pulls.active, isFalse);
  });
}
