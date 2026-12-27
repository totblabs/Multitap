import 'dart:io';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/window_presentation.dart';

void main() {
  testWidgets(
    'A native maximize request reaches the opted-in presentation, and disposal opts out',
    (t) async {
      final messenger =
          TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
      const window = MethodChannel('multitap/window'),
          events = MethodChannel('multitap/window/events');
      final calls = <MethodCall>[];
      messenger.setMockMethodCallHandler(window, (call) async {
        calls.add(call);
        return call.method == 'fullscreen' ? call.arguments : null;
      });
      messenger.setMockMethodCallHandler(events, (_) async => null);
      addTearDown(() {
        messenger.setMockMethodCallHandler(window, null);
        messenger.setMockMethodCallHandler(events, null);
      });
      final presentation = WindowPresentation();
      var requested = 0, restored = 0, switched = 0, told = 0, connects = 0;
      var released = 0;
      presentation.onMaximizeRequested = () => requested++;
      presentation.onRestoredByUser = () => restored++;
      presentation.onKeyboardReleased = () => released++;
      presentation.onSwitchedTo = () => switched++;
      presentation.onConnectAsked = () => connects++;
      presentation.addListener(() => told++);
      await presentation.enter(fullscreen: false);
      await presentation.maximizeToFullscreen(true);
      expect(
        calls.map((c) => '${c.method}:${c.arguments}'),
        containsAllInOrder(['fullscreen:false', 'maximizeToFullscreen:true']),
      );
      Future<void> emit(Object event) => messenger.handlePlatformMessage(
        'multitap/window/events',
        const StandardMethodCodec().encodeSuccessEnvelope(event),
        (_) {},
      );
      await emit({'type': 'maximizeRequested'});
      await t.pump();
      expect(requested, 1);
      // A fullscreen state event is still a plain boolean.
      await emit(true);
      await t.pump();
      expect(presentation.fullscreen, isTrue);
      expect(requested, 1);
      // session-mode-v1: the window left full screen. Only the runner's own
      // word says that its user did it with the release key.
      await emit(false);
      await t.pump();
      expect(presentation.fullscreen, isFalse);
      expect(restored, 0);
      await emit({'type': 'restoredByUser'});
      await t.pump();
      expect((restored, released), (1, 0));
      expect(requested, 1);
      // Over both monitors the same key leaves the window as it is.
      await emit({'type': 'keyboardReleased'});
      await t.pump();
      expect((restored, released), (1, 1));
      // desktop-switch-v1: which desktop's window comes after this one.
      expect(presentation.nextDesktop, isNull);
      told = 0;
      await emit({'type': 'nextDesktop', 'name': '설계실'});
      await t.pump();
      expect((presentation.nextDesktop, told), ('설계실', 1));
      await presentation.goToNextDesktop();
      expect(calls.last.method, 'nextDesktop');
      await presentation.over(true);
      expect((calls.last.method, calls.last.arguments), ('over', true));
      for (final none in [null, '', 7]) {
        await emit({'type': 'nextDesktop', 'name': none});
        await t.pump();
        expect(presentation.nextDesktop, isNull, reason: '$none');
      }
      expect(switched, 0);
      await emit({'type': 'switchedTo'});
      await t.pump();
      expect((switched, requested, restored), (1, 1, 1));
      await emit({'type': 'switchedTo', 'connect': false});
      await t.pump();
      expect((switched, connects), (2, 0));
      await emit({'type': 'switchedTo', 'connect': true});
      await t.pump();
      expect((switched, connects), (3, 1));
      final asked = calls.where((c) => c.method == 'nextDesktop').length;
      presentation.dispose();
      await presentation.goToNextDesktop();
      expect(calls.where((c) => c.method == 'nextDesktop'), hasLength(asked));
      await presentation.over(false);
      expect(calls.where((c) => c.method == 'over'), hasLength(1));
      await t.pump();
      expect(
        calls.map((c) => '${c.method}:${c.arguments}'),
        containsAllInOrder(['restore:null', 'maximizeToFullscreen:false']),
      );
      await emit({'type': 'maximizeRequested'});
      await t.pump();
      expect(requested, 1, reason: 'a disposed presentation ignores requests');
      await emit({'type': 'restoredByUser'});
      await emit({'type': 'keyboardReleased'});
      await t.pump();
      expect(
        (restored, released),
        (1, 1),
        reason: 'and what the runner says of its window',
      );
      await emit({'type': 'switchedTo', 'connect': true});
      await emit({'type': 'nextDesktop', 'name': '설계실'});
      await t.pump();
      expect((switched, connects, presentation.nextDesktop), (3, 1, null));
    },
  );

  // The key itself is the runner's, and two monitors are not to be had in a
  // test: this reads the source, like the clipboard's wiring test.
  test('Over every monitor the runner answers the release key before it restores a window', () {
    final runner = File('windows/runner/flutter_window.cpp').readAsStringSync();
    final key = runner.indexOf('message == kReleaseKey) {');
    final restore = runner.indexOf('RestorePresentation();', key);
    expect(key, greaterThan(0));
    final before = runner.substring(key, restore);
    final spans = before.indexOf('if (presentation_.all_monitors()) {');
    expect(spans, greaterThan(0));
    expect(before.indexOf('V("keyboardReleased")', spans), greaterThan(spans));
    expect(before.indexOf('return 0;', spans), greaterThan(spans));
  });
}
