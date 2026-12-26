import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/file_drop.dart';

// The runner's multitap/file-drop channel: what Windows is told while files are dragged over the window (file_drop_target_test is its
// native side).
class _DragView extends _View implements FileDragView {
  final told = <Object>[];
  @override
  void pointerOutside(bool outside) => told.add(outside);
  @override
  void dragEnded(String owner, String offerId, String result) => told.add((owner, offerId, result));
}

class _View implements FileDropView {
  final over = <Offset>[], dropped = <(Offset, int)>[], from = <String?>[];
  FileDropAnswer answer = const FileDropAnswer.no();
  @override
  FileDropAnswer filesOver(Offset place) {
    over.add(place);
    return answer;
  }

  @override
  void filesDropped(Offset place, int token, {String? from}) {
    dropped.add((place, token));
    this.from.add(from);
  }
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final messenger = TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  final source = NativeFileDrop.instance;
  final watched = <Object?>[];
  setUp(() {
    watched.clear();
    messenger.setMockMethodCallHandler(NativeFileDrop.channel, (call) async {
      watched.add((call.arguments as Map)['enabled']);
      return true;
    });
  });
  tearDown(() => messenger.setMockMethodCallHandler(NativeFileDrop.channel, null));
  Future<Object?> native(String method, Object? values) async {
    Object? answer;
    await messenger.handlePlatformMessage(
      NativeFileDrop.channel.name,
      const StandardMethodCodec().encodeMethodCall(MethodCall(method, values)),
      (data) => answer = data == null ? null : const StandardMethodCodec().decodeEnvelope(data),
    );
    return answer;
  }

  test('the view that shows a desktop answers for its places and is told of a drop', () async {
    final view = _View()..answer = const FileDropAnswer.copy('%1에 복사', '업무용');
    source.attach(view);
    await Future<void>.delayed(Duration.zero);
    expect(watched, [true]);
    expect(await native('over', {'x': 12, 'y': 34}), {'allowed': true, 'text': '%1에 복사', 'name': '업무용'});
    expect(view.over, [const Offset(12, 34)]);
    view.answer = const FileDropAnswer.no('관리자');
    expect(await native('over', {'x': 1, 'y': 2}), {'allowed': false, 'text': '관리자', 'name': ''});
    await native('drop', {'x': 5, 'y': 6, 'token': 7, 'count': 2});
    expect(view.dropped, [(const Offset(5, 6), 7)]);
    // Files dragged here out of another desktop's window say which one.
    await native('drop', {'x': 5, 'y': 6, 'token': 8, 'count': 0, 'from': '디자인'});
    expect(view.dropped.last, (const Offset(5, 6), 8));
    expect(view.from, [null, '디자인']);
    // Something else is no place.
    expect(await native('over', null), isNull);
    expect(await native('left', null), isNull);
    source.detach(view);
    await Future<void>.delayed(Duration.zero);
    expect(watched, [true, false]);
    expect((await native('over', {'x': 1, 'y': 1}) as Map)['allowed'], isFalse);
  });

  test('a view that goes after the next one came does not turn it off', () async {
    final first = _View(), next = _View()..answer = const FileDropAnswer.copy('', '');
    source.attach(first);
    source.attach(next);
    source.detach(first);
    await Future<void>.delayed(Duration.zero);
    expect(watched, [true, true]);
    expect((await native('over', {'x': 1, 'y': 1}) as Map)['allowed'], isTrue);
    source.detach(next);
  });

  // file-drag-v1 on the same channel (drag_out_test is its native side).
  test('a press is armed, its files go on as a drag, and the view hears where the pointer is and how it ended', () async {
    final calls = <(String, Object?)>[];
    Object? answer = 'started';
    messenger.setMockMethodCallHandler(NativeFileDrop.channel, (call) async {
      calls.add((call.method, call.arguments));
      return call.method == 'drag' ? answer : null;
    });
    source.arm();
    source.disarm();
    expect(await source.drag('clipboard-1', 'grab-1'), 'started');
    expect(calls.map((c) => c.$1), ['arm', 'disarm', 'drag']);
    expect(calls.last.$2, {'owner': 'clipboard-1', 'offerId': 'grab-1'});
    answer = 'back';
    expect(await source.drag('clipboard-1', 'grab-1'), 'back');
    answer = null;
    expect(await source.drag('clipboard-1', 'grab-1'), 'cancelled');
    messenger.setMockMethodCallHandler(NativeFileDrop.channel, null);
    expect(await source.drag('clipboard-1', 'grab-1'), 'cancelled');

    final view = _DragView();
    source.attach(view);
    await native('outside', {'outside': true});
    await native('outside', {'outside': false});
    await native('dragEnded', {'owner': 'clipboard-1', 'offerId': 'grab-1', 'result': 'dropped'});
    // Something else is told to nobody.
    await native('outside', {'outside': 1});
    await native('dragEnded', {'offerId': 'grab-1', 'result': 'dropped'});
    expect(view.told, [true, false, ('clipboard-1', 'grab-1', 'dropped')]);
    expect(view.over, isEmpty);
    source.detach(view);
    await native('outside', {'outside': true});
    expect(view.told, hasLength(3));
  });

  test('a runner without the channel costs nothing', () async {
    messenger.setMockMethodCallHandler(NativeFileDrop.channel, null);
    final view = _View();
    source.attach(view);
    source.detach(view);
    await Future<void>.delayed(Duration.zero);
  });
}
