// Where a card's menus are, as Android is told for the screen reader: the
// places the platform makes of the semantics update (each node under the one
// it is read after), not the framework's own tree, which is right by itself.
import 'dart:ui' as ui;

import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_shortcuts.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/models/desktop_organize.dart';
import 'package:multitap_client/models/stream_options.dart' show RemoteMonitor;

import 'android_launcher_test.dart' show FakeBroker;

class _Node {
  Rect rect = Rect.zero;
  Matrix4 transform = Matrix4.identity();
  List<int> children = const [];
  String label = '';
}

final _told = <int, _Node>{};

/// Keeps what the platform is told.
class _Listening implements ui.SemanticsUpdateBuilder {
  final _real = ui.SemanticsUpdateBuilder();

  @override
  dynamic noSuchMethod(Invocation call) {
    final named = call.namedArguments;
    if (call.memberName == #updateNode) {
      _told[named[#id] as int] = _Node()
        ..rect = named[#rect] as Rect
        ..transform = Matrix4.fromList(named[#transform] as List<double>)
        ..children = List.of(named[#childrenInTraversalOrder] as List<int>)
        ..label = named[#label] as String;
      return Function.apply(_real.updateNode, const [], named);
    }
    if (call.memberName == #updateCustomAction) {
      return Function.apply(_real.updateCustomAction, const [], named);
    }
    if (call.memberName == #build) return _real.build();
    return super.noSuchMethod(call);
  }
}

class _Binding extends AutomatedTestWidgetsFlutterBinding {
  @override
  ui.SemanticsUpdateBuilder createSemanticsUpdateBuilder() => _Listening();
}

/// The place on the screen, in its pixels, of everything called [label].
List<Rect> _places(String label) {
  final found = <Rect>[];
  void walk(int id, Matrix4 above) {
    final node = _told[id];
    if (node == null) return;
    final here = above.multiplied(node.transform);
    if (node.label == label) {
      found.add(MatrixUtils.transformRect(here, node.rect));
    }
    for (final child in node.children) {
      walk(child, here);
    }
  }

  walk(0, Matrix4.identity());
  return found;
}

BrokerDesktop _desktop(String id) => BrokerDesktop(
  id: id,
  name: 'VM $id',
  kind: 'vm',
  description: '',
  os: 'Windows',
  status: 'online',
  canConnect: true,
  canStream: true,
  hostConnected: true,
  interactiveSession: true,
  virtualDisplayReady: true,
  organize: const DesktopOrganize(supported: true),
  power: const BrokerPowerSnapshot(state: 'running', stale: false),
  display: VirtualDisplayState(
    supported: true,
    activeCount: 1,
    stale: false,
    checkedAt: DateTime.now(),
  ),
  monitors: const [RemoteMonitor(id: '0', width: 1920, height: 1080)],
);

void main() {
  _Binding();
  final messenger =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;

  setUp(() {
    _told.clear();
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/pen-input'),
      (_) async => null,
    );
    messenger.setMockMethodCallHandler(
      AndroidShortcuts.channel,
      (call) async =>
          call.method == 'start' ? {'canPin': true, 'chosen': null} : null,
    );
  });
  tearDown(() {
    for (final channel in [
      const MethodChannel('multitap/pen-input'),
      AndroidShortcuts.channel,
      AndroidStore.channel,
    ]) {
      messenger.setMockMethodCallHandler(channel, null);
    }
  });

  for (final small in [false, true]) {
    testWidgets('the menu of a ${small ? 'small' : 'normal'} card is told '
        'where it is drawn', (t) async {
      const ratio = 2.625;
      t.view.physicalSize = const Size(1080, 2400);
      t.view.devicePixelRatio = ratio;
      addTearDown(t.view.reset);
      messenger.setMockMethodCallHandler(
        AndroidStore.channel,
        (call) async => switch (call.method) {
          'origin' => 'https://fixture.invalid',
          'preferences' => {'launcher.cards': small ? 'small' : 'normal'},
          'login' => {'username': 'tester', 'password': null},
          _ => null,
        },
      );
      final semantics = t.ensureSemantics();
      await t.pumpWidget(
        AndroidVdiApp(
          apiFactory: (_) => FakeBroker([_desktop('a'), _desktop('b')]),
        ),
      );
      await t.pumpAndSettle();
      await t.enterText(find.byKey(const Key('sign-in-password')), 'synthetic');
      await t.ensureVisible(find.byKey(const Key('login-submit')));
      await t.tap(find.byKey(const Key('login-submit')));
      await t.pumpAndSettle();
      final more = find.byKey(const Key('desktop-more-b'));
      await t.ensureVisible(more);
      await t.pumpAndSettle();
      final width = t.getSize(find.byKey(const Key('card-b'))).width;
      final drawn = t.getRect(find.byKey(const Key('card-b'))).width;
      expect(drawn / width, closeTo(small ? .6 : .8, .001));
      await t.tap(more);
      for (var n = 0; n < 8; n++) {
        await t.pump(const Duration(milliseconds: 100));
      }
      for (final (key, label) in [
        ('home-screen-b', '홈 화면에 추가'),
        ('details-b', '연결 준비 점검'),
      ]) {
        final seen = t.getRect(find.byKey(Key(key)));
        final told = _places(label).single;
        expect(
          (told.center - seen.center * ratio).distance,
          lessThan(3),
          reason: '$label: told $told, drawn at ${seen.center * ratio}',
        );
      }
      expect(t.takeException(), isNull);
      semantics.dispose();
      await t.pumpWidget(const SizedBox.shrink());
      await t.pump(const Duration(seconds: 5));
    });
  }
}
