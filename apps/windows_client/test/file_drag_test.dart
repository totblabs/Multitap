import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/file_drag.dart';
import 'package:multitap_client/data/file_drop.dart';

import 'clipboard_drag_test.dart' as drag;
import 'clipboard_session_test.dart' as base;

// file-drag-v1: a press in the picture, the pointer outside, the desktop's answer and Windows' drag, in the orders they come in.
class _Source implements FileDragSource {
  final told = <String>[], drags = <(String, String)>[];
  String answer = 'started';
  @override
  void arm() => told.add('arm');
  @override
  void disarm() => told.add('disarm');
  @override
  Future<String> drag(String owner, String offerId) async {
    drags.add((owner, offerId));
    return answer;
  }
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  late base.ClipboardSocket socket;
  late ClipboardSession session;
  late drag.DragClipboard bridge;
  late _Source source;
  late PictureDrag picture;
  ClipboardSession? shown;
  Future<void> connect() async {
    socket = base.ClipboardSocket();
    bridge = drag.DragClipboard();
    shown = session = ClipboardSession(
      policy: const ClipboardPolicy.all(),
      url: Uri.parse('wss://cloud.example.com/api/v1/sessions/${base.sessionId}/clipboard'),
      token: 'test-token',
      sessionId: base.sessionId,
      bridge: bridge,
      dialer: (url, token) async => socket,
      pullLinger: Duration.zero,
    );
    final starting = session.start();
    await base.settle();
    socket.emit(drag.dragReady());
    await starting;
  }

  /// The desktop answers the newest question.
  Future<String> answer(String result) async {
    final id = (await socket.nextMessage('clipboard.grab'))['requestId'] as String;
    socket.emit({'type': 'clipboard.grab.result', 'requestId': id, 'result': result, if (result == 'files') 'count': 1});
    await base.settle();
    return id;
  }

  List<(Object?, Object?)> ends() => [
    for (final m in socket.sent)
      if (m['type'] == 'clipboard.grab.end') (m['requestId'], m['result']),
  ];
  int asked() => socket.sent.where((m) => m['type'] == 'clipboard.grab').length;

  setUp(() async {
    source = _Source();
    picture = PictureDrag(source, () => shown);
    await connect();
  });
  tearDown(() async {
    picture.dispose();
    await session.close();
  });

  test('out with files and dropped', () async {
    picture.pressed();
    expect(source.told, ['arm']);
    unawaited(picture.outside(true));
    expect(await answer('files'), 'grab-1');
    expect(source.drags, [(session.owner, 'grab-1')]);
    // The button goes up in the picture's eyes before the program has taken the files; the drag is not given up by that.
    picture.released();
    expect(source.told, ['arm', 'disarm']);
    expect(ends(), isEmpty);
    picture.ended(session.owner, 'grab-1', 'dropped');
    expect(ends(), [('grab-1', 'dropped')]);
    picture.ended(session.owner, 'grab-1', 'cancelled');
    expect(ends(), hasLength(1));
  });

  test('back into the picture and out again within one press', () async {
    picture.pressed();
    unawaited(picture.outside(true));
    await answer('files');
    picture.ended(session.owner, 'grab-1', 'back');
    expect(ends(), [('grab-1', 'back')]);
    unawaited(picture.outside(true));
    expect(await answer('files'), 'grab-2');
    expect(source.drags, hasLength(2));
    // Escape: this press is no drag any more, wherever the pointer goes.
    picture.ended(session.owner, 'grab-2', 'cancelled');
    unawaited(picture.outside(false));
    unawaited(picture.outside(true));
    await base.settle();
    expect(asked(), 0);
    picture.released();
    picture.pressed();
    unawaited(picture.outside(true));
    expect(await answer('files'), 'grab-3');
    picture.ended(session.owner, 'grab-3', 'cancelled');
    expect(ends(), [('grab-1', 'back'), ('grab-2', 'cancelled'), ('grab-3', 'cancelled')]);
  });

  test('the pointer that is back, or a button that is up, before the desktop has answered', () async {
    picture.pressed();
    unawaited(picture.outside(true));
    unawaited(picture.outside(false));
    expect(ends(), [('grab-1', 'back')]);
    await answer('files');
    expect(source.drags, isEmpty);
    unawaited(picture.outside(true));
    picture.released();
    expect(ends(), [('grab-1', 'back'), ('grab-2', 'cancelled')]);
    await answer('files');
    expect(source.drags, isEmpty);
  });

  test('a press that drags no files stays what it was; it is asked again when it leaves again', () async {
    picture.pressed();
    unawaited(picture.outside(true));
    await answer('none');
    expect(source.drags, isEmpty);
    unawaited(picture.outside(false));
    unawaited(picture.outside(true));
    await answer('files');
    expect(source.drags, [(session.owner, 'grab-2')]);
    picture.ended(session.owner, 'grab-2', 'dropped');
    expect(ends(), [('grab-2', 'dropped')]);
  });

  test('a drag that Windows did not begin is told to the desktop', () async {
    source.answer = 'back';
    picture.pressed();
    unawaited(picture.outside(true));
    await answer('files');
    await base.settle();
    expect(ends(), [('grab-1', 'back')]);
    source.answer = 'cancelled';
    unawaited(picture.outside(true));
    await answer('files');
    await base.settle();
    expect(ends(), [('grab-1', 'back'), ('grab-2', 'cancelled')]);
  });

  test('a drag that ended by itself with the button held is told when the pointer is back, or the button up', () async {
    picture.pressed();
    unawaited(picture.outside(true));
    await answer('files');
    // Its files could not be listed. The desktop's own drag must not go on where the pointer left the picture.
    picture.ended(session.owner, 'grab-1', 'held');
    await base.settle();
    expect(ends(), isEmpty);
    unawaited(picture.outside(true));
    await base.settle();
    expect(asked(), 0);
    unawaited(picture.outside(false));
    expect(ends(), [('grab-1', 'back')]);
    // The same press may leave again; now Windows gives no drag.
    source.answer = 'held';
    unawaited(picture.outside(true));
    expect(await answer('files'), 'grab-2');
    await base.settle();
    expect(ends(), hasLength(1));
    picture.released();
    expect(ends(), [('grab-1', 'back'), ('grab-2', 'cancelled')]);
    // Said after the button is up, it is over at once.
    source.answer = 'started';
    picture.pressed();
    unawaited(picture.outside(true));
    expect(await answer('files'), 'grab-3');
    picture.released();
    picture.ended(session.owner, 'grab-3', 'held');
    expect(ends().last, ('grab-3', 'cancelled'));
    expect(ends(), hasLength(3));
  });

  test('a second drag while a program still reads the first, also of the next session, whose names begin again', () async {
    picture.pressed();
    unawaited(picture.outside(true));
    await answer('files');
    picture.released();
    picture.pressed();
    unawaited(picture.outside(true));
    await answer('files');
    picture.released();
    expect(source.drags, [(session.owner, 'grab-1'), (session.owner, 'grab-2')]);
    picture.ended(session.owner, 'grab-2', 'dropped');
    expect(ends(), [('grab-2', 'dropped')]);
    final first = session, before = socket;
    await connect();
    expect(session.owner, isNot(first.owner));
    picture.pressed();
    unawaited(picture.outside(true));
    expect(await answer('files'), 'grab-1');
    picture.ended(first.owner, 'grab-1', 'dropped');
    expect(before.sent.last['result'], 'dropped');
    expect(ends(), isEmpty);
    picture.ended(session.owner, 'grab-1', 'cancelled');
    expect(ends(), [('grab-1', 'cancelled')]);
    await first.close();
  });

  test('nothing is looked at without a desktop that gives files, and nothing is asked once it is gone', () async {
    shown = null;
    picture.pressed();
    unawaited(picture.outside(true));
    picture.released();
    expect(source.told, isEmpty);
    shown = session;
    picture.pressed();
    await session.close();
    unawaited(picture.outside(true));
    await base.settle();
    expect(asked(), 0);
    expect(source.drags, isEmpty);
  });
}
