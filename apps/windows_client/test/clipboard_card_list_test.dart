import 'dart:async';
import 'dart:convert';
import 'dart:math';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_limits.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/native_clipboard.dart';
import 'package:multitap_client/ui/clipboard_transfer_card.dart';

import 'clipboard_drop_test.dart' as drop;
import 'clipboard_pull_test.dart' as pull;
import 'clipboard_session_test.dart' as base;

/// The transfer card with the session it really follows, while the desktop has the list of the files and nothing more: its Explorer
/// may be asking what to do with a name that exists there, and only then reads the files. A list that went over is no transfer.
void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  late base.ClipboardSocket socket;
  late drop.DropClipboard bridge;
  late ClipboardSession session;
  late ClipboardTransferController card;
  late List<TransferCardView> shown;
  late List<String> toasts;

  setUp(() async {
    socket = base.ClipboardSocket();
    bridge = drop.DropClipboard();
    session = ClipboardSession(
      policy: const ClipboardPolicy.all(),
      url: Uri.parse('wss://cloud.example.com/api/v1/sessions/${base.sessionId}/clipboard'),
      token: 'test-token',
      sessionId: base.sessionId,
      bridge: bridge,
      dialer: (url, token) async => socket,
    );
    final starting = session.start();
    await base.settle();
    socket.emit(drop.dropReady());
    await starting;
    shown = [];
    toasts = [];
    card = ClipboardTransferController(clipboard: session, remoteName: 'WorkPC', onFailureWithoutCard: toasts.add);
    card.addListener(() {
      if (card.phase != TransferPhase.hidden && (shown.isEmpty || shown.last != card.view)) shown.add(card.view);
    });
  });
  tearDown(() async {
    card.dispose();
    await session.close();
  });

  Future<void> wait(int ms) => Future<void>.delayed(Duration(milliseconds: ms));
  void waiting(bool active) =>
      socket.emit({'type': 'clipboard.paste.waiting', 'requestId': 'waiting', 'active': active});
  // The Host says at once that a paste waits, and takes it back a second and a half after the last read.
  void waited() => unawaited(wait(1500).then((_) {
    if (!session.closed) waiting(false);
  }));
  final file = Uint8List(3 * 1024 * 1024);

  /// The desktop asks for the list of [offer] and has it: [items] lie behind it.
  Future<void> listed(String offer, List<ClipboardItem> items, {int request = 1, int tops = 1}) async {
    waiting(true);
    socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-$request', 'offerId': offer});
    await base.settle();
    bridge.walk.complete(ClipboardManifest(tops: tops, skipped: 0, items: items));
    await socket.nextMessage('clipboard.manifest.begin');
    waited();
    await base.settle();
  }

  /// The desktop reads all of [offer], [file] being all of it, for longer than the card waits before it comes.
  Future<void> read(String offer, {int slow = 1000}) async {
    waiting(true);
    var seen = socket.sent.length;
    socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-2', 'offerId': offer, 'index': 0, 'offset': 0});
    // (The first megabyte is as far as the window goes: the rest follows its acknowledgement.)
    await wait(slow);
    for (var ended = false, tries = 0; !ended; tries++) {
      if (tries > 1000) throw StateError('the file was never read whole');
      await wait(5);
      while (seen < socket.sent.length) {
        final message = socket.sent[seen++];
        if (message['type'] == 'clipboard.item.end') ended = true;
        if (message['type'] != 'clipboard.chunk') continue;
        final end = min((message['offset'] as int) + ClipboardLimits.onPasteRevision.chunkBytes, file.length);
        socket.emit({'type': 'clipboard.chunk.ack', 'requestId': 'pullh-2', 'index': 0, 'offset': end});
      }
    }
    waiting(false);
    await base.settle();
  }

  test('files put down on a name that exists: nothing is said while Windows asks, then the copy shows and ends without a word', () async {
    await session.dropFiles(41, x: 0.25, y: 0.5);
    expect((await socket.nextMessage('clipboard.drop'))['requestId'], 'drop-1');
    bridge.files['drop-1'] = [file];
    await listed('drop-1', [pull.tree('보고서.hwp', file.length)]);
    socket.emit({'type': 'clipboard.drop.result', 'requestId': 'drop-1', 'result': 'taken'});
    // "Replace or skip": the person reads it, and decides.
    await wait(3000);
    expect(shown.map((view) => view.title), isEmpty);
    expect(card.phase, TransferPhase.hidden);
    // Replaced: now the file goes over.
    await read('drop-1');
    expect(shown, isNotEmpty);
    expect(shown.every((view) => view.phase == TransferPhase.running), isTrue);
    expect(shown.last.name, '보고서.hwp');
    // Its folder on the desktop has the word from here.
    await wait(1200);
    expect(card.phase, TransferPhase.hidden);
    expect(shown.where((view) => view.phase == TransferPhase.done), isEmpty);
    expect(toasts, isEmpty);
  });

  /// A copy of this PC that the desktop was told about: files, without their list, or [content].
  Future<String> announce([ClipboardCapture? content]) async {
    bridge.offerCapture = content ?? const ClipboardCapture(format: 'tree', items: [], offer: true, deferred: true);
    final offering = session.sendLocal();
    final id = (await socket.nextMessage('clipboard.offer'))['requestId'] as String;
    socket.emit({'type': 'clipboard.complete', 'requestId': id});
    await offering;
    return id;
  }

  test('a small file that went at once, and then a question about the next one: nothing is said either', () async {
    final id = await announce();
    bridge.files[id] = [Uint8List(2000), file];
    await listed(id, [pull.tree('a.txt', 2000), pull.tree('b.bin', file.length)], tops: 2);
    socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-2', 'offerId': id, 'index': 0, 'offset': 0});
    await socket.nextMessage('clipboard.item.end');
    // b.bin is there already: Explorer asks, for as long as it takes.
    await wait(3000);
    expect(shown.map((view) => view.title), isEmpty);
    // Replaced: the card comes as soon as it is read, for the time it waits before it comes is long over.
    waiting(true);
    socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-3', 'offerId': id, 'index': 1, 'offset': 0});
    await wait(100);
    expect(card.phase, TransferPhase.running);
    expect(card.view.name, 'b.bin');
    socket.emit({'type': 'clipboard.cancel', 'requestId': 'pullh-3'});
    waiting(false);
    await wait(900);
    expect(card.phase, TransferPhase.hidden);
    expect(shown.where((view) => view.phase == TransferPhase.done), isEmpty);
  });

  test('a paste on a name that exists says nothing either', () async {
    final id = await announce();
    await listed(id, [pull.tree('a.bin', file.length)]);
    await wait(3000);
    expect(shown.map((view) => view.title), isEmpty);
    expect(card.phase, TransferPhase.hidden);
  });

  test('what is shown between the list and the first file is that copy, never the last one of the desktop', () async {
    // A copy of the desktop lies on this PC's clipboard.
    final receiving = session.receiveRemote();
    final theirs = (await socket.nextMessage('clipboard.read'))['requestId'];
    socket.emit({'type': 'clipboard.offer', 'requestId': theirs, 'format': 'tree', 'entries': 1, 'files': 1, 'bytes': 9, 'tops': 1, 'skipped': 0});
    await base.settle();
    socket.emit({
      'type': 'clipboard.entries',
      'requestId': theirs,
      'start': 0,
      'entries': [
        {'path': 'theirs.bin', 'kind': 'file', 'size': 9, 'attrs': 32, 'mtime': 0},
      ],
    });
    await socket.nextMessage('clipboard.applied');
    socket.emit({'type': 'clipboard.complete', 'requestId': theirs});
    await receiving;
    final id = await announce();
    // A long list: the card is there with it, and stays for a moment after it.
    waiting(true);
    socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': id});
    await wait(900);
    expect(card.phase, TransferPhase.running);
    bridge.walk.complete(ClipboardManifest(tops: 1, skipped: 0, items: [pull.tree('mine.bin', file.length)]));
    await socket.nextMessage('clipboard.manifest.begin');
    await wait(500);
    expect(card.phase, TransferPhase.running);
    expect(card.view.sending, isTrue);
    expect(card.view.name, 'mine.bin');
    waiting(false);
    await wait(1000);
    expect(card.phase, TransferPhase.hidden);
    expect(shown.where((view) => view.phase == TransferPhase.done), isEmpty);
  });

  test('a list with nothing to read in it ends the wait at once', () async {
    final id = await announce();
    await listed(id, [pull.folder('new folder'), pull.tree('new folder/empty.txt', 0)]);
    expect(session.transferring, isFalse);
  });

  test('a list that could not be made is told once, at once', () async {
    final id = await announce();
    waiting(true);
    socket.emit({'type': 'clipboard.manifest', 'requestId': 'pullh-1', 'offerId': id});
    await base.settle();
    bridge.walk.completeError(PlatformException(code: 'clipboard_file_unavailable'));
    expect((await socket.nextMessage('clipboard.error'))['requestId'], 'pullh-1');
    waiting(false);
    await base.settle();
    expect(session.transferring, isFalse);
    expect(toasts, hasLength(1));
  });

  test('a file the desktop broke off (skipped, or cancelled there) leaves the card as it was, and then it goes', () async {
    final id = await announce();
    bridge.files[id] = [file];
    await listed(id, [pull.tree('a.bin', file.length)]);
    waiting(true);
    socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-2', 'offerId': id, 'index': 0, 'offset': 0});
    await wait(900);
    expect(card.phase, TransferPhase.running);
    expect(card.view.name, 'a.bin');
    socket.emit({'type': 'clipboard.cancel', 'requestId': 'pullh-2'});
    waiting(false);
    await wait(400);
    // Not "preparing": nothing new begins. And nobody waits, so the desktop is not held back.
    expect(card.phase, TransferPhase.running);
    expect(card.view.name, 'a.bin');
    expect(session.userWaiting, isFalse);
    await wait(700);
    expect(card.phase, TransferPhase.hidden);
    expect(shown.where((view) => view.phase == TransferPhase.done), isEmpty);
  });

  // A large text or picture: nothing on the desktop tells of its end, so the card does, when all of it is there.
  test('a text the desktop read whole is said to be transferred, one it gave up halfway is not', () async {
    final text = ClipboardCapture(format: 'text', items: [ClipboardItem(size: file.length)], offer: true);
    final whole = await announce(text);
    bridge.files[whole] = [file];
    await read(whole, slow: 1700);
    expect(card.phase, TransferPhase.done);
    expect(card.view.title, '옮겼어요');
    expect(card.view.subtitle, 'PC → WorkPC · 텍스트');
    card.close();

    shown.clear();
    final half = await announce(text);
    bridge.files[half] = [file];
    waiting(true);
    socket.emit({'type': 'clipboard.pull', 'requestId': 'pullh-3', 'offerId': half, 'index': 0, 'offset': 0});
    await wait(1700);
    expect(card.phase, TransferPhase.running);
    socket.emit({'type': 'clipboard.cancel', 'requestId': 'pullh-3'});
    waiting(false);
    await wait(1200);
    expect(card.phase, TransferPhase.hidden);
    expect(shown.where((view) => view.phase == TransferPhase.done), isEmpty);
    expect(toasts, isEmpty);
  });

  test('a text of the desktop that a program here gave up halfway is not said to be transferred either', () async {
    final receiving = session.receiveRemote();
    final id = (await socket.nextMessage('clipboard.read'))['requestId'] as String;
    socket.emit({'type': 'clipboard.offer', 'requestId': id, 'format': 'text', 'size': 5000000});
    await socket.nextMessage('clipboard.applied');
    socket.emit({'type': 'clipboard.complete', 'requestId': id});
    await receiving;
    bridge.platform(ClipboardPullRequest(1, id, 0, 0));
    final asked = await socket.nextMessage('clipboard.pull');
    socket.emit({
      'type': 'clipboard.chunk',
      'requestId': asked['requestId'],
      'index': 0,
      'offset': 0,
      'data': base64Encode(Uint8List(ClipboardLimits.onPasteRevision.chunkBytes)),
    });
    await wait(1700);
    expect(card.phase, TransferPhase.running);
    bridge.platform(const ClipboardPullCancel(1));
    await wait(1200);
    expect(card.phase, TransferPhase.hidden);
    expect(shown.where((view) => view.phase == TransferPhase.done), isEmpty);
  });
}
