// display-moment-v1 on the phone: a Host that looks at its display for a
// moment changes neither the card nor its button, and a press in that time
// connects once the Host has finished. The real Android app, a fake broker.
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/models/session_cleanup.dart';
import 'package:multitap_client/models/stream_options.dart' show RemoteMonitor;
import 'package:multitap_client/models/stream_preparation.dart';

import '../helpers/stream_connect_consent.dart' show acceptStreamConnect;
import 'android_launcher_test.dart' show FakeBroker, MemoryStore;

const _id = 'pve-149', _otherId = 'pve-150';

BrokerDesktop _desktop({
  String id = _id,
  bool ready = true,
  StreamPreparation? preparation,
  bool ended = false,
  bool hostConnected = true,
}) => BrokerDesktop(
  id: id,
  name: id == _id ? 'Dev-VM' : 'Other-VM',
  kind: 'vm',
  description: '',
  os: 'Windows',
  status: hostConnected ? 'online' : 'offline',
  canConnect: ready && !ended,
  canStream: ready && !ended,
  hostConnected: hostConnected,
  interactiveSession: true,
  virtualDisplayReady: ready,
  streamPreparation: preparation,
  power: const BrokerPowerSnapshot(state: 'running', stale: false),
  display: VirtualDisplayState(
    supported: true,
    activeCount: 1,
    stale: false,
    checkedAt: DateTime.now(),
  ),
  monitors: const [RemoteMonitor(id: '0', width: 1920, height: 1080)],
  sessionCleanup: ended
      ? SessionCleanupState(
          pending: true,
          phase: 'awaiting_capabilities',
          checkedAt: DateTime.now(),
        )
      : const SessionCleanupState(),
);

BrokerDesktop _looking([
  StreamPreparation? preparation = StreamPreparation.display,
]) => _desktop(ready: false, preparation: preparation);

class _Phone {
  _Phone(this.t, BrokerDesktop first) : api = FakeBroker([first]);
  final WidgetTester t;
  final FakeBroker api;
  bool _focused = true;

  /// How far the phone's clock is ahead of this machine's.
  Duration later = Duration.zero;
  int get connects => api.calls.where((v) => v == 'connect').length;

  Future<void> open() async {
    t.view.physicalSize = const Size(1080, 2400);
    t.view.devicePixelRatio = 3;
    addTearDown(t.view.reset);
    MemoryStore(
      origin: 'https://fixture.invalid',
      username: 'tester',
      prefs: {'launcher.view': 'cards'},
    ).install();
    await t.pumpWidget(
      AndroidVdiApp(
        apiFactory: (_) => api,
        clock: () => DateTime.now().add(later),
      ),
    );
    await t.pumpAndSettle();
    await t.enterText(find.byKey(const Key('sign-in-password')), 'synthetic');
    final login = find.byKey(const Key('login-submit'));
    await t.ensureVisible(login);
    await t.tap(login);
    await t.pumpAndSettle();
  }

  /// The screen goes off, and is on again.
  Future<void> lock() => _states(const [
    AppLifecycleState.inactive,
    AppLifecycleState.hidden,
    AppLifecycleState.paused,
  ]);
  Future<void> unlock() => _states(const [
    AppLifecycleState.hidden,
    AppLifecycleState.inactive,
    AppLifecycleState.resumed,
  ]);
  Future<void> _states(List<AppLifecycleState> states) async {
    for (final state in states) {
      t.binding.handleAppLifecycleStateChanged(state);
    }
    _focused = states.last == AppLifecycleState.resumed;
    await t.pump();
    await t.pump();
  }

  /// The list as the server tells it from now on, read by the app itself.
  Future<void> list(BrokerDesktop desktop, [BrokerDesktop? other]) async {
    api.inventory = [desktop, ?other];
    final reads = api.calls.where((v) => v == 'desktops').length;
    // Shown with and without the focus in turn: each reads the list once.
    _focused = !_focused;
    t.binding.handleAppLifecycleStateChanged(
      _focused ? AppLifecycleState.resumed : AppLifecycleState.inactive,
    );
    await t.pump();
    await t.pump();
    expect(
      api.calls.where((v) => v == 'desktops').length,
      reads + 1,
      reason: 'the app reads its list again',
    );
  }

  Future<void> connected() async {
    for (var n = 0; n < 12 && connects == 0; n++) {
      await t.pump(const Duration(milliseconds: 50));
    }
    expect(connects, 1);
  }

  Future<void> close() async {
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 1));
  }
}

final _connect = find.byKey(const Key('open-$_id'));
final _refresh = find.byKey(const Key('attention-$_id'));
final _question = find.byKey(const Key('connect-confirm-dialog'));
final _waiting = find.byKey(const Key('cancel-start-$_id'));

void main() {
  setUp(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/pen-input'),
      (_) async => null,
    );
    messenger.setMockMethodCallHandler(
      AndroidSessionKeepalive.channel,
      (call) async => call.method == 'start' ? 'started' : true,
    );
  });
  tearDown(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    for (final channel in [
      const MethodChannel('multitap/pen-input'),
      AndroidStore.channel,
      AndroidSessionKeepalive.channel,
    ]) {
      messenger.setMockMethodCallHandler(channel, null);
    }
  });

  void phone(String name, BrokerDesktop first, Future<void> Function(_Phone p) body) =>
      testWidgets(name, (t) async {
        final p = _Phone(t, first);
        try {
          await p.open();
          await body(p);
        } finally {
          await p.close();
        }
      });

  for (final (name, state) in [
    ('not ready', StreamPreparation.display),
    ('checking', StreamPreparation.checking),
    ('no reason given', null),
  ]) {
    phone(
      'a press during which the card changes and changes back asks ($name)',
      _desktop(),
      (p) async {
        await p.t.ensureVisible(_connect);
        final press = await p.t.startGesture(p.t.getCenter(_connect));
        await p.t.pump(const Duration(milliseconds: 30));
        await p.list(_looking(state));
        expect(_connect, findsOneWidget);
        expect(_refresh, findsNothing);
        await p.list(_desktop());
        await press.up();
        await p.t.pump();
        expect(_question, findsOneWidget);
        await acceptStreamConnect(p.t, _id);
        await p.connected();
      },
    );
  }

  phone(
    'a yes given during the moment connects once, when it is over',
    _desktop(),
    (p) async {
      await p.t.ensureVisible(_connect);
      await p.t.tap(_connect);
      await p.t.pump();
      await p.list(_looking());
      await acceptStreamConnect(p.t, _id);
      expect(p.connects, 0);
      expect(_waiting, findsOneWidget);
      await p.list(_desktop());
      await p.connected();
      expect(find.textContaining('연결 준비 상태가 바뀌었어요'), findsNothing);
    },
  );

  phone(
    'the moment after a connection ended keeps the button too',
    _desktop(ended: true),
    (p) async {
      await p.list(_looking(StreamPreparation.checking));
      expect(_connect, findsOneWidget);
      await p.t.ensureVisible(_connect);
      await p.t.tap(_connect);
      await acceptStreamConnect(p.t, _id);
      expect(p.connects, 0);
      expect(_waiting, findsOneWidget);
      await p.list(_desktop());
      await p.connected();
    },
  );

  // A yes that waits for the previous connection to be put away.
  Future<void> agreeWhileEnding(_Phone p, [BrokerDesktop? other]) async {
    await p.list(_looking(StreamPreparation.checking), other);
    await p.t.ensureVisible(_connect);
    await p.t.tap(_connect);
    await acceptStreamConnect(p.t, _id);
    expect(p.connects, 0);
    expect(_waiting, findsOneWidget);
  }

  phone(
    'a yes waits while the phone is locked, and connects when it is back',
    _desktop(ended: true),
    (p) async {
      await agreeWhileEnding(p);
      await p.lock();
      p.api.inventory = [_desktop()];
      p.later = const Duration(minutes: 2);
      await p.t.pump(const Duration(seconds: 30));
      expect(p.connects, 0, reason: 'nothing opens on a locked phone');
      await p.unlock();
      await p.connected();
    },
  );

  phone(
    'a yes given before a long lock connects nothing any more',
    _desktop(ended: true),
    (p) async {
      await agreeWhileEnding(p);
      await p.lock();
      p.api.inventory = [_desktop()];
      // The phone slept: its clock went on, the app counted nothing.
      p.later = const Duration(minutes: 28);
      await p.unlock();
      await p.t.pump(const Duration(seconds: 3));
      await p.t.pump();
      expect(p.connects, 0);
      expect(_waiting, findsNothing);
      expect(find.byType(AndroidRemoteView), findsNothing);
    },
  );

  phone(
    'choosing another desktop ends the wait of the first',
    _desktop(ended: true),
    (p) async {
      final other = _desktop(id: _otherId);
      await agreeWhileEnding(p, other);
      // In front again, as when a person presses: a stream page connects only then.
      await p.list(_looking(StreamPreparation.checking), other);
      final connectOther = find.byKey(const Key('open-$_otherId'));
      await p.t.ensureVisible(connectOther);
      await p.t.tap(connectOther);
      await acceptStreamConnect(p.t, _otherId);
      await p.connected();
      expect(_waiting, findsNothing);
      // Back in the list with the first one ready: it does not open too.
      await p.t.pump(const Duration(seconds: 1));
      final navigator = p.t.state<NavigatorState>(find.byType(Navigator).last);
      navigator.popUntil((route) => route.isFirst);
      await p.t.pump(const Duration(seconds: 1));
      p.api.inventory = [_desktop(), other];
      await p.t.pump(const Duration(seconds: 10));
      await p.t.pump();
      expect(p.connects, 1);
    },
  );

  phone(
    'an open question holds the connection back until it is closed',
    _desktop(ended: true),
    (p) async {
      await agreeWhileEnding(p);
      final launcher = p.t.element(_waiting);
      showDialog<void>(
        context: launcher,
        builder: (_) => const AlertDialog(key: Key('busy-with-this')),
      ).ignore();
      await p.t.pump();
      await p.t.pump(const Duration(seconds: 1));
      await p.list(_desktop());
      await p.t.pump(const Duration(seconds: 5));
      expect(p.connects, 0);
      expect(find.byKey(const Key('busy-with-this')), findsOneWidget);
      Navigator.of(launcher, rootNavigator: true).pop();
      await p.t.pump();
      for (var n = 0; n < 5 && p.connects == 0; n++) {
        await p.t.pump(const Duration(seconds: 1));
      }
      expect(p.connects, 1);
    },
  );

  phone('a display that stays away is said after five seconds', _desktop(), (
    p,
  ) async {
    await p.list(_looking());
    await p.t.pump(const Duration(milliseconds: 4000));
    expect(_connect, findsOneWidget);
    // Lists that go on saying the same do not make the moment longer.
    await p.list(_looking(StreamPreparation.checking));
    await p.t.pump(const Duration(milliseconds: 1100));
    expect(_connect, findsNothing);
    expect(_refresh, findsOneWidget);
  });

  phone('a yes does not wait for a display that stays away', _desktop(), (
    p,
  ) async {
    await p.list(_looking());
    await p.t.ensureVisible(_connect);
    await p.t.tap(_connect);
    await acceptStreamConnect(p.t, _id);
    expect(_waiting, findsOneWidget);
    await p.t.pump(const Duration(seconds: 5));
    await p.t.pump();
    expect(_waiting, findsNothing);
    expect(_refresh, findsOneWidget);
    // Nothing opens by itself later.
    await p.list(_desktop());
    await p.t.pump(const Duration(seconds: 1));
    expect(p.connects, 0);
    expect(find.byType(AndroidRemoteView), findsNothing);
  });

  phone('a display that was never ready is said at once', _looking(), (
    p,
  ) async {
    expect(_connect, findsNothing);
    expect(_refresh, findsOneWidget);
  });

  phone(
    'a desktop that went away while the question was open is said',
    _desktop(),
    (p) async {
      await p.t.ensureVisible(_connect);
      await p.t.tap(_connect);
      await p.t.pump();
      await p.list(_desktop(ready: false, hostConnected: false));
      await acceptStreamConnect(p.t, _id);
      expect(p.connects, 0);
      expect(find.textContaining('연결 준비 상태가 바뀌었어요'), findsOneWidget);
    },
  );
}
