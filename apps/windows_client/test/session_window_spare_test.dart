// spare-window-v1, the Dart side of the channel. The runner's side runs with real
// engines in tools/session-windows-qa.ps1.
import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';

void main() {
  final messenger =
      TestWidgetsFlutterBinding.ensureInitialized().defaultBinaryMessenger;
  final origin = Uri.parse('https://fixture.invalid');
  final calls = <MethodCall>[];
  Future<Object?> Function(MethodCall call)? answer;

  setUp(() {
    calls.clear();
    answer = null;
    messenger.setMockMethodCallHandler(SessionWindows.channel, (call) async {
      calls.add(call);
      if (answer case final reply?) return reply(call);
      return call.method == 'open' ? {'opened': true} : true;
    });
  });
  tearDown(
    () => messenger.setMockMethodCallHandler(SessionWindows.channel, null),
  );

  Future<SessionWindowOpenResult?> open() => SessionWindows.open(
    SessionWindowLaunch(
      origin: origin,
      token: 'isolated-memory-only',
      expiresAt: DateTime.now().add(const Duration(minutes: 3)),
      desktopId: 'pve-149',
      name: 'Dev-VM',
      mode: SessionDisplayMode.windowed,
      options: const StreamOptions(),
    ),
  );
  Future<void> prepare() =>
      SessionWindows.prepare(origin: origin, desktopId: 'pve-149', name: 'Dev-VM');

  test('a window made ahead has the key and title of the one that opens, and no sign-in', () async {
    await prepare();
    expect((await open())?.opened, isTrue);
    final made = calls[0].arguments as Map, opened = calls[1].arguments as Map;
    expect(calls.map((call) => call.method), ['prepare', 'open']);
    expect(made.keys, unorderedEquals(['key', 'title']));
    expect(made['key'], opened['key']);
    expect(made['title'], opened['title']);
    expect('$made', isNot(contains('isolated-memory-only')));
  });

  test('opening waits for the window that is being made', () async {
    final made = Completer<Object?>();
    answer = (call) =>
        call.method == 'prepare' ? made.future : Future.value({'opened': true});
    final preparing = prepare();
    final opening = open();
    await pumpEventQueue();
    expect(calls.map((call) => call.method), ['prepare']);
    made.complete(true);
    expect((await opening)?.opened, isTrue);
    await preparing;
    expect(calls.map((call) => call.method), ['prepare', 'open']);
  });

  test('a window that could not be made ahead changes nothing', () async {
    answer = (call) => call.method == 'prepare'
        ? Future.error(PlatformException(code: 'invalid_arguments'))
        : Future.value({'opened': true});
    final preparing = prepare();
    expect((await open())?.opened, isTrue);
    await preparing;
    answer = (call) => Future.error(MissingPluginException());
    await prepare();
    await SessionWindows.discardPrepared();
  });
}
