import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/file_drop.dart';

// The runner's multitap/file-drop channel: what Windows is told while files are dragged over the window (file_drop_target_test is its
// native side).
class _View implements FileDropView {
  final over = <Offset>[], dropped = <(Offset, int)>[];
  FileDropAnswer answer = const FileDropAnswer.no();
  @override
  FileDropAnswer filesOver(Offset place) {
    over.add(place);
    return answer;
  }

  @override
  void filesDropped(Offset place, int token) => dropped.add((place, token));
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

  test('a runner without the channel costs nothing', () async {
    messenger.setMockMethodCallHandler(NativeFileDrop.channel, null);
    final view = _View();
    source.attach(view);
    source.detach(view);
    await Future<void>.delayed(Duration.zero);
  });
}
