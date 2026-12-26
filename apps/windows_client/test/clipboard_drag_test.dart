import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_limits.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/native_clipboard.dart';
import 'package:multitap_client/data/product_log.dart';

import 'clipboard_drop_test.dart' as drop;
import 'clipboard_session_test.dart' as base;

// file-drag-v1 in the session: the desktop is asked what it drags, the files are kept for a drag of this PC, their list is asked for when
// something here wants it, and the desktop is told how the drag went on. Windows' own drag is native (drag_out_test).
class DragClipboard extends drop.DropClipboard implements ClipboardDragBridge {
  @override
  bool supportsDrag = true;
  final grabs = <(String, String)>[], let = <(String, String)>[], failed = <(String, String)>[];
  final lists = <(String, List<ClipboardItem>)>[];
  Object? grabFailure;
  Completer<void>? grabGate;
  @override
  Future<void> keepDrag(String owner, String offerId) async {
    await grabGate?.future;
    if (grabFailure != null) throw grabFailure!;
    grabs.add((owner, offerId));
  }

  @override
  Future<void> releaseDrag(String owner, String offerId) async => let.add((owner, offerId));
  @override
  Future<void> manifestDeliver(String owner, String offerId, List<ClipboardItem> entries) async => lists.add((offerId, entries));
  @override
  Future<void> manifestFail(String owner, String offerId, String reason) async => failed.add((offerId, reason));
}

class _QueuedDragClipboard extends DragClipboard implements ClipboardPullQueueBridge {
  @override
  bool get supportsPullQueue => true;
  @override
  int pullDepth = 1;
}

Map<String, dynamic> dragReady({Map<String, dynamic>? policy}) => {
  ...drop.dropReady(policy: policy),
  'clipboardDrag': clipboardDragProtocol,
};

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  late base.ClipboardSocket socket;
  late DragClipboard bridge;
  late ClipboardSession session;
  late List<ProductLogEntry> records;
  late StreamSubscription<ProductLogEntry> recording;
  final grabs = <ClipboardGrab>[];
  ClipboardSession make({ClipboardBridge? with_, Duration silence = const Duration(seconds: 30)}) => ClipboardSession(
    policy: const ClipboardPolicy.all(),
    url: Uri.parse('wss://cloud.example.com/api/v1/sessions/${base.sessionId}/clipboard'),
    token: 'test-token',
    sessionId: base.sessionId,
    bridge: with_ ?? bridge,
    dialer: (url, token) async => socket,
    pullLinger: Duration.zero,
    grabSilence: silence,
  );
  Future<void> connect([Map<String, dynamic>? ready]) async {
    final starting = session.start();
    await base.settle();
    socket.emit(ready ?? dragReady());
    await starting;
  }

  /// What the records say of drags: (stage, whether well, how many).
  List<(Object?, Object?, Object?)> told() => [
    for (final entry in records)
      if (entry.event == LogEvent.clipboard && entry.values['action'] == 16)
        (entry.values['stage'], entry.values['ok'], entry.values['mapped']),
  ];
  List<Map<String, dynamic>> ends() => socket.sent.where((m) => m['type'] == 'clipboard.grab.end').toList();

  setUp(() {
    socket = base.ClipboardSocket();
    bridge = DragClipboard();
    session = make();
    records = [];
    recording = ProductLog.instance.localRecords.listen(records.add);
  });
  tearDown(() async {
    await session.close();
    await recording.cancel();
  });

  test('only an app that can drag says so, on top of the dropped files', () async {
    expect(session.dialHeaders[clipboardDragHeader], '1');
    bridge.supportsDrag = false;
    expect(session.dialHeaders.containsKey(clipboardDragHeader), isFalse);
    bridge
      ..supportsDrag = true
      ..supportsDrop = false;
    expect(session.dialHeaders.containsKey(clipboardDragHeader), isFalse);
    expect(make(with_: drop.DropClipboard()).dialHeaders.containsKey(clipboardDragHeader), isFalse);
  });

  test('files that go on as a drag of this PC are listed when asked for, and the desktop hears that they were dropped', () async {
    await connect();
    expect(session.givesDrags, isTrue);
    final grab = session.grabFiles();
    expect(await socket.nextMessage('clipboard.grab'), {'type': 'clipboard.grab', 'requestId': 'grab-1'});
    expect(grab.answered, isFalse);
    bridge.grabGate = Completer<void>();
    socket.emit({'type': 'clipboard.grab.result', 'requestId': 'grab-1', 'result': 'files', 'count': 2});
    await base.settle();
    // Not before the platform holds them.
    expect(grab.answered, isFalse);
    bridge.grabGate!.complete();
    expect(await grab.files, isTrue);
    expect(bridge.grabs, [(session.owner, 'grab-1')]);
    // Nothing is read, and nothing is shown, for files that are only carried about.
    expect(socket.sent.where((m) => m['type'] != 'clipboard.pong'), isEmpty);
    expect(session.userWaiting, isFalse);

    bridge.platform(const ClipboardPullManifest('grab-1'));
    final asked = await socket.nextMessage('clipboard.manifest');
    expect(asked['offerId'], 'grab-1');
    final id = asked['requestId'];
    socket.emit({'type': 'clipboard.manifest.begin', 'requestId': id, 'offerId': 'grab-1', 'entries': 1, 'files': 1, 'bytes': 3, 'tops': 1, 'skipped': 0});
    socket.emit({
      'type': 'clipboard.entries',
      'requestId': id,
      'start': 0,
      'entries': [
        {'kind': 'file', 'path': '보고서.hwp', 'attrs': 0, 'size': 3, 'mtime': 0},
      ],
    });
    await base.settle();
    expect(bridge.failed, isEmpty);
    expect(bridge.lists.single.$1, 'grab-1');
    expect(bridge.lists.single.$2.single.name, '보고서.hwp');

    session.grabEnded(grab, 'dropped');
    expect(ends(), [
      {'type': 'clipboard.grab.end', 'requestId': 'grab-1', 'result': 'dropped'},
    ]);
    // A program may read them for as long as it likes.
    expect(bridge.let, isEmpty);
    session.grabEnded(grab, 'cancelled');
    expect(ends(), hasLength(1));
    await base.settle();
    expect(told(), [(2, true, 2)]);
    expect(session.ready, isTrue);
  });

  test('files dropped on another desktop are fetched for it, and nothing is shown for them here', () async {
    await connect();
    final grab = session.grabFiles();
    await socket.nextMessage('clipboard.grab');
    socket.emit({'type': 'clipboard.grab.result', 'requestId': 'grab-1', 'result': 'files', 'count': 1});
    expect(await grab.files, isTrue);
    session.grabEnded(grab, 'dropped');
    // The other desktop's session asks as it reads them, first for their list.
    bridge.platform(const ClipboardPullManifest('grab-1', relayed: true));
    final asked = await socket.nextMessage('clipboard.manifest');
    expect(asked['offerId'], 'grab-1');
    expect(session.userWaiting, isFalse);
    socket.emit({'type': 'clipboard.manifest.begin', 'requestId': asked['requestId'], 'offerId': 'grab-1', 'entries': 1, 'files': 1, 'bytes': 3, 'tops': 1, 'skipped': 0});
    socket.emit({
      'type': 'clipboard.entries',
      'requestId': asked['requestId'],
      'start': 0,
      'entries': [
        {'kind': 'file', 'path': 'a.txt', 'attrs': 0, 'size': 3, 'mtime': 0},
      ],
    });
    await base.settle();
    expect(bridge.lists.single.$1, 'grab-1');
    bridge.platform(const ClipboardPullRequest(5, 'grab-1', 0, 0, relayed: true));
    final pull = await socket.nextMessage('clipboard.pull');
    expect(pull['offerId'], 'grab-1');
    expect(session.userWaiting, isFalse, reason: 'the desktop they were dropped on shows them');
  });

  test('dropped on another desktop while their list is still on its way: from then on that one shows it', () async {
    await connect();
    final grab = session.grabFiles();
    await socket.nextMessage('clipboard.grab');
    socket.emit({'type': 'clipboard.grab.result', 'requestId': 'grab-1', 'result': 'files', 'count': 1});
    expect(await grab.files, isTrue);
    // The drag itself asked for the list, over a program of this PC as it seemed.
    bridge.platform(const ClipboardPullManifest('grab-1'));
    final asked = await socket.nextMessage('clipboard.manifest');
    expect(session.userWaiting, isTrue);
    // Let go of over the other desktop's window: the platform says whose the request is now.
    bridge.platform(const ClipboardPullManifest('grab-1', relayed: true));
    await base.settle();
    expect(session.userWaiting, isFalse);
    expect(socket.sent.where((m) => m['type'] == 'clipboard.manifest'), isEmpty, reason: 'it is asked for once');
    expect(bridge.failed, isEmpty);
    socket.emit({'type': 'clipboard.error', 'requestId': asked['requestId'], 'reason': 'clipboard_transfer_failed'});
    await base.settle();
    expect(session.error, 'clipboard_transfer_failed');
    expect(session.failureQuiet, isTrue, reason: 'the other desktop tells of it');
  });

  test('a press that drags no files is nobody\'s business; a desktop that cannot tell is recorded', () async {
    await connect();
    Future<bool> answered(Map<String, dynamic> result) async {
      final grab = session.grabFiles();
      socket.emit({'type': 'clipboard.grab.result', 'requestId': (await socket.nextMessage('clipboard.grab'))['requestId'], ...result});
      final files = await grab.files;
      // It ended by itself: ending it again says nothing.
      session.grabEnded(grab, 'cancelled');
      return files;
    }

    expect(await answered({'result': 'none'}), isFalse);
    await base.settle();
    expect(told(), isEmpty);
    expect(await answered({'result': 'failed', 'reason': 'clipboard_busy'}), isFalse);
    await base.settle();
    expect(told(), [(4, false, 0)]);
    expect(ends(), isEmpty);
    expect(bridge.grabs, isEmpty);
    // The answer to a question this side no longer waits for changes nothing.
    socket.emit({'type': 'clipboard.grab.result', 'requestId': 'grab-1', 'result': 'files', 'count': 1});
    await base.settle();
    expect(bridge.grabs, isEmpty);
    expect(session.ready, isTrue);
  });

  test('back in the picture and let go of: the offer goes away, and only the second is recorded', () async {
    await connect();
    Future<ClipboardGrab> files() async {
      final grab = session.grabFiles();
      final id = (await socket.nextMessage('clipboard.grab'))['requestId'];
      socket.emit({'type': 'clipboard.grab.result', 'requestId': id, 'result': 'files', 'count': 1});
      expect(await grab.files, isTrue);
      return grab;
    }

    final first = await files();
    // Its list was asked for by the window it passed over; nobody wants it any more.
    bridge.platform(ClipboardPullManifest(first.id));
    final list = (await socket.nextMessage('clipboard.manifest'))['requestId'];
    session.grabEnded(first, 'back');
    expect((await socket.nextMessage('clipboard.cancel'))['requestId'], list);
    await base.settle();
    expect(told(), isEmpty);
    final second = await files();
    session.grabEnded(second, 'cancelled');
    await base.settle();
    expect([for (final end in ends()) (end['requestId'], end['result'])], [('grab-1', 'back'), ('grab-2', 'cancelled')]);
    expect(bridge.let, [(session.owner, 'grab-1'), (session.owner, 'grab-2')]);
    expect(told(), [(3, true, 1)]);
    // What is over is not listed any more.
    bridge.platform(ClipboardPullManifest(second.id));
    await base.settle();
    expect(bridge.failed, [(second.id, 'clipboard_offer_expired')]);
    expect(session.ready, isTrue);
  });

  test('the pointer that comes back before the answer takes the question back', () async {
    await connect();
    final grab = session.grabFiles();
    session.grabEnded(grab, 'back');
    expect(await grab.files, isFalse);
    expect(ends().single['result'], 'back');
    socket.emit({'type': 'clipboard.grab.result', 'requestId': 'grab-1', 'result': 'files', 'count': 1});
    await base.settle();
    expect(bridge.grabs, isEmpty);
    // The same while the platform is still taking them.
    final second = session.grabFiles();
    bridge.grabGate = Completer<void>();
    socket.emit({'type': 'clipboard.grab.result', 'requestId': 'grab-2', 'result': 'files', 'count': 1});
    await base.settle();
    session.grabEnded(second, 'cancelled');
    expect(await second.files, isFalse);
    bridge.grabGate!.complete();
    await base.settle();
    expect(session.ready, isTrue);
  });

  test('a desktop that says nothing, and files the platform cannot hold, leave the press what it was', () async {
    await session.close();
    socket = base.ClipboardSocket();
    session = make(silence: const Duration(milliseconds: 60));
    await connect();
    expect(await session.grabFiles().files, isFalse);
    expect(ends().single, {'type': 'clipboard.grab.end', 'requestId': 'grab-1', 'result': 'back'});
    bridge.grabFailure = PlatformException(code: 'clipboard_unavailable');
    final grab = session.grabFiles();
    socket.emit({'type': 'clipboard.grab.result', 'requestId': 'grab-2', 'result': 'files', 'count': 1});
    expect(await grab.files, isFalse);
    expect(ends().last, {'type': 'clipboard.grab.end', 'requestId': 'grab-2', 'result': 'back'});
    await base.settle();
    expect(told(), [(5, false, 0), (4, false, 1)]);
    expect(session.ready, isTrue);
  });

  group('while a copy has all four pulls of the relay', () {
    late String copied;
    late List<String> pulls;
    Future<String> dragged() async {
      final grab = session.grabFiles();
      socket.emit({'type': 'clipboard.grab.result', 'requestId': (await socket.nextMessage('clipboard.grab'))['requestId'], 'result': 'files', 'count': 1});
      expect(await grab.files, isTrue);
      grabs.add(grab);
      return grab.id;
    }

    List<Object?> lists() => [
      for (final m in socket.sent)
        if (m['type'] == 'clipboard.manifest') m['offerId'],
    ];
    void served(String pull, int index) => socket
      ..emit({'type': 'clipboard.chunk', 'requestId': pull, 'index': index, 'offset': 0, 'data': 'AQI='})
      ..emit({'type': 'clipboard.item.end', 'requestId': pull, 'index': index, 'sha256': 'a12871fee210fb8619291eaea194581cbd2531e4b23759d225f6806923f63222'});
    void listed(Object? request, String offer) => socket
      ..emit({'type': 'clipboard.manifest.begin', 'requestId': request, 'offerId': offer, 'entries': 1, 'files': 1, 'bytes': 2, 'tops': 1, 'skipped': 0})
      ..emit({
        'type': 'clipboard.entries',
        'requestId': request,
        'start': 0,
        'entries': [
          {'kind': 'file', 'path': 'a.txt', 'attrs': 0, 'size': 2, 'mtime': 0},
        ],
      });
    setUp(() async {
      grabs.clear();
      session = make(with_: bridge = _QueuedDragClipboard());
      await connect({...dragReady(), 'clipboardPullQueue': clipboardPullQueueProtocol});
      final receiving = session.receiveRemote();
      copied = (await socket.nextMessage('clipboard.read'))['requestId'] as String;
      socket.emit({'type': 'clipboard.offer', 'requestId': copied, 'format': 'tree', 'entries': 6, 'files': 6, 'bytes': 12, 'tops': 6, 'skipped': 0});
      await base.settle();
      socket.emit({
        'type': 'clipboard.entries',
        'requestId': copied,
        'start': 0,
        'entries': [
          for (var i = 0; i < 6; i++) {'kind': 'file', 'path': 'f$i', 'attrs': 0, 'size': 2, 'mtime': 0},
        ],
      });
      await socket.nextMessage('clipboard.applied');
      socket.emit({'type': 'clipboard.complete', 'requestId': copied});
      await receiving;
      for (var i = 0; i < 6; i++) {
        bridge.platform(ClipboardPullRequest(i + 1, copied, i, 0));
      }
      await base.settle();
      pulls = [
        for (final m in socket.sent)
          if (m['type'] == 'clipboard.pull') m['requestId'] as String,
      ];
      expect(pulls, hasLength(4));
    });

    test('the lists of dragged files wait for one, in order, before any further file', () async {
      final first = await dragged(), second = await dragged();
      bridge
        ..platform(ClipboardPullManifest(first))
        ..platform(ClipboardPullManifest(second))
        // The platform asks once per attempt.
        ..platform(ClipboardPullManifest(first));
      await base.settle();
      expect(lists(), isEmpty);
      expect(bridge.failed, isEmpty);
      served(pulls[0], 0);
      await base.settle();
      // The place that came free is the list's; the fifth file still waits.
      expect(lists(), [first]);
      expect(socket.sent.where((m) => m['type'] == 'clipboard.pull'), hasLength(4));
      served(pulls[1], 1);
      await base.settle();
      expect(lists(), [first]);
      expect([for (final m in socket.sent) if (m['type'] == 'clipboard.pull') m['index']], [0, 1, 2, 3, 4]);
      listed(socket.sent.lastWhere((m) => m['type'] == 'clipboard.manifest')['requestId'], first);
      await base.settle();
      expect(lists(), [first, second]);
      listed(socket.sent.lastWhere((m) => m['type'] == 'clipboard.manifest')['requestId'], second);
      await base.settle();
      expect([for (final list in bridge.lists) list.$1], [first, second]);
      expect(bridge.failed, isEmpty);
      final all = [for (final m in socket.sent) if (m['type'] == 'clipboard.pull') m['requestId'] as String];
      expect(all, hasLength(6));
      for (var i = 2; i < 6; i++) {
        served(all[i], i);
        await base.settle();
      }
      expect([for (final end in bridge.ended) end.$1], [1, 2, 3, 4, 5, 6]);
      expect(session.ready, isTrue);
    });

    test('a list that waits is dropped when its drag is over, and nothing is asked for it', () async {
      final first = await dragged(), second = await dragged(), third = await dragged();
      for (final id in [first, second, third]) {
        bridge.platform(ClipboardPullManifest(id));
      }
      await base.settle();
      session.grabEnded(grabs[0], 'cancelled');
      bridge.platform(ClipboardPullManifestCancel(second, 'clipboard_cancelled'));
      await base.settle();
      expect(socket.sent.where((m) => m['type'] == 'clipboard.cancel'), isEmpty);
      served(pulls[0], 0);
      await base.settle();
      expect(lists(), [third]);
      listed(socket.sent.lastWhere((m) => m['type'] == 'clipboard.manifest')['requestId'], third);
      await base.settle();
      expect([for (final list in bridge.lists) list.$1], [third]);
      expect([for (final m in socket.sent) if (m['type'] == 'clipboard.pull') m['index']], [0, 1, 2, 3, 4]);
      expect(session.ready, isTrue);
    });
  });

  test('nothing is asked where files may not leave, or of a desktop or by an app that does not know it', () async {
    await connect(dragReady(policy: {'textToRemote': true, 'textToLocal': true, 'filesToRemote': true, 'filesToLocal': false}));
    expect(session.givesDrags, isFalse);
    await session.close();
    socket = base.ClipboardSocket();
    session = make();
    await connect(drop.dropReady());
    expect(session.givesDrags, isFalse);
    await session.close();
    // The relay never confirms what was not asked for.
    socket = base.ClipboardSocket();
    session = make(with_: drop.DropClipboard());
    final starting = session.start().catchError((Object _) {});
    await base.settle();
    socket.emit(dragReady());
    await starting;
    expect(session.ready, isFalse);
  });

  test('a channel that ends under a drag answers it, and the end is said to nobody', () async {
    await connect();
    final grab = session.grabFiles();
    await session.close();
    expect(await grab.files, isFalse);
    expect(session.givesDrags, isFalse);
    session.grabEnded(grab, 'cancelled');
    expect(ends(), isEmpty);
  });
}
