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
      var requested = 0, restored = 0;
      presentation.onMaximizeRequested = () => requested++;
      presentation.onRestoredByUser = () => restored++;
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
      expect(restored, 1);
      expect(requested, 1);
      presentation.dispose();
      await t.pump();
      expect(
        calls.map((c) => '${c.method}:${c.arguments}'),
        containsAllInOrder(['restore:null', 'maximizeToFullscreen:false']),
      );
      await emit({'type': 'maximizeRequested'});
      await t.pump();
      expect(requested, 1, reason: 'a disposed presentation ignores requests');
      await emit({'type': 'restoredByUser'});
      await t.pump();
      expect(restored, 1, reason: 'and what the runner says of its window');
    },
  );
}
