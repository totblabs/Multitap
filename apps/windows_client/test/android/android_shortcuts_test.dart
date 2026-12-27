// home-shortcuts-v1: the desktops in the app icon's menu and on the phone's
// home screen. The real Android app over a fake broker and a fake of the
// native side (AndroidShortcuts.kt); what Android itself does with a shortcut
// is on a device only (tools/android-device-qa).
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_shortcuts.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/models/desktop_organize.dart';
import 'package:multitap_client/models/stream_options.dart' show RemoteMonitor;

import '../helpers/stream_connect_consent.dart' show acceptStreamConnect;
import 'android_launcher_test.dart' show FakeBroker;

const _server = 'https://fixture.invalid';

BrokerDesktop _desktop(
  String id, {
  String? name,
  bool on = true,
  bool host = true,
  bool favorite = false,
  DateTime? used,
}) => BrokerDesktop(
  id: id,
  name: name ?? 'VM $id',
  kind: 'vm',
  description: '',
  os: 'Windows',
  status: !on
      ? 'powered_off'
      : host
      ? 'online'
      : 'host_offline',
  canConnect: on && host,
  canStream: on && host,
  hostConnected: on && host,
  interactiveSession: on && host,
  virtualDisplayReady: on && host,
  organize: DesktopOrganize(
    supported: true,
    favorite: favorite,
    lastUsedAt: used,
  ),
  power: BrokerPowerSnapshot(state: on ? 'running' : 'stopped', stale: false),
  display: VirtualDisplayState(
    supported: true,
    activeCount: 1,
    stale: false,
    checkedAt: DateTime.now(),
  ),
  monitors: const [RemoteMonitor(id: '0', width: 1920, height: 1080)],
);

String _key(String desktop, [String server = _server]) =>
    HomeShortcut.of(Uri.parse(server), desktop, '').id;

/// A broker whose list can take its time.
class _Broker extends FakeBroker {
  _Broker(super.inventory);
  Completer<void>? slow, slowSignOut;

  @override
  Future<void> logout(String token) async {
    await slowSignOut?.future;
    await super.logout(token);
  }

  @override
  Future<List<BrokerDesktop>> desktops(String token) async {
    final list = await super.desktops(token);
    await slow?.future;
    return list;
  }
}

/// A phone whose launcher takes shortcuts.
class _Phone {
  _Phone(this.t, List<BrokerDesktop> desktops) : api = _Broker(desktops);
  final WidgetTester t;
  final _Broker api;

  /// 비밀번호 기억.
  String? kept;

  /// What the native side holds when the app asks it first.
  String? choseBefore;
  bool canPin = true, pins = true;

  /// Every list the icon was given, and what was asked for the home screen.
  final icon = <List<Map<Object?, Object?>>>[];
  final pinned = <Map<Object?, Object?>>[];

  /// What the phone has once: the system bars, and the network's signals.
  final bars = <Object?>[], network = <String>[];
  Duration later = Duration.zero;

  int count(String call) => api.calls.where((v) => v == call).length;
  List<Object?> get names => [for (final d in icon.last) d['name']];

  Future<void> open() async {
    t.view.physicalSize = const Size(1080, 2400);
    t.view.devicePixelRatio = 3;
    addTearDown(t.view.reset);
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(AndroidStore.channel, (call) async {
      switch (call.method) {
        case 'origin':
          return _server;
        case 'preferences':
          return {'launcher.view': 'cards'};
        case 'login':
          return {'username': 'tester', 'password': kept};
        case 'saveLogin':
          final sent = call.arguments as Map;
          kept = sent['remember'] == true ? sent['password'] as String? : null;
        case 'forgetPassword':
          kept = null;
      }
      return null;
    });
    messenger.setMockMethodCallHandler(SystemChannels.platform, (call) async {
      if (call.method == 'SystemChrome.setEnabledSystemUIMode') {
        bars.add(call.arguments);
      }
      return null;
    });
    messenger.setMockMethodCallHandler(_network, (call) async {
      network.add(call.method);
      return null;
    });
    messenger.setMockMethodCallHandler(AndroidShortcuts.channel, (call) async {
      switch (call.method) {
        case 'start':
          return {'canPin': canPin, 'chosen': choseBefore};
        case 'show':
          icon.add((call.arguments as List).cast<Map<Object?, Object?>>());
          return null;
        case 'pin':
          pinned.add(call.arguments as Map<Object?, Object?>);
          return pins;
      }
      return null;
    });
    await run();
  }

  /// The app starts (again).
  Future<void> run() async {
    await t.pumpWidget(const SizedBox.shrink());
    await t.pumpWidget(
      AndroidVdiApp(
        apiFactory: (_) => api,
        clock: () => DateTime.now().add(later),
      ),
    );
    await t.pumpAndSettle();
  }

  Future<void> leave() async {
    await t.tap(find.byKey(const Key('confirm-leave-for')));
    await settle();
  }

  Future<void> signOut() async {
    for (final key in ['account-menu', 'sign-out', 'confirm-sign-out']) {
      await t.ensureVisible(find.byKey(Key(key)));
      await t.tap(find.byKey(Key(key)));
      await t.pumpAndSettle();
    }
    expect(find.byKey(const Key('login-submit')), findsOneWidget);
  }

  Future<void> signIn() async {
    await t.enterText(find.byKey(const Key('sign-in-password')), 'synthetic');
    final login = find.byKey(const Key('login-submit'));
    await t.ensureVisible(login);
    await t.tap(login);
    await t.pumpAndSettle();
  }

  /// The person chose the shortcut of [desktop] while the app was in front.
  Future<void> choose(String desktop, [String server = _server]) async {
    await t.binding.defaultBinaryMessenger.handlePlatformMessage(
      AndroidShortcuts.channel.name,
      const StandardMethodCodec().encodeMethodCall(
        MethodCall('chosen', _key(desktop, server)),
      ),
      (_) {},
    );
    await settle();
  }

  Future<void> settle() async {
    for (var n = 0; n < 8; n++) {
      await t.pump(const Duration(milliseconds: 100));
    }
  }

  Future<void> states(List<AppLifecycleState> states) async {
    for (final state in states) {
      t.binding.handleAppLifecycleStateChanged(state);
    }
    await t.pump();
  }

  Future<void> away() => states(const [
    AppLifecycleState.inactive,
    AppLifecycleState.hidden,
    AppLifecycleState.paused,
  ]);
  Future<void> back() => states(const [
    AppLifecycleState.hidden,
    AppLifecycleState.inactive,
    AppLifecycleState.resumed,
  ]);

  Future<void> connected([int times = 1]) async {
    for (var n = 0; n < 40 && count('connect') < times; n++) {
      await t.pump(const Duration(milliseconds: 50));
    }
    expect(count('connect'), times);
    await settle();
  }

  Future<void> close() async {
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 5));
  }
}

const _network = MethodChannel('multitap/network');
const _shown = 'SystemUiMode.edgeToEdge';
const _hidden = 'SystemUiMode.immersiveSticky';
final _question = find.byKey(const Key('connect-confirm-dialog'));
final _leave = find.byKey(const Key('leave-for-dialog'));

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
      AndroidShortcuts.channel,
      AndroidSessionKeepalive.channel,
      SystemChannels.platform,
      _network,
    ]) {
      messenger.setMockMethodCallHandler(channel, null);
    }
  });

  void phone(
    String name,
    List<BrokerDesktop> desktops,
    Future<void> Function(_Phone p) body, {
    void Function(_Phone p)? before,
  }) => testWidgets(name, (t) async {
    final p = _Phone(t, desktops);
    before?.call(p);
    try {
      await p.open();
      await body(p);
      expect(t.takeException(), isNull);
    } finally {
      await p.close();
    }
  });

  group('the icon', () {
    phone(
      'names favourites first, then what was used last, and never the server',
      [
        _desktop('a'),
        _desktop('b', used: DateTime.utc(2026, 12, 1)),
        _desktop('c', used: DateTime.utc(2026, 12, 20)),
        _desktop('d', favorite: true),
      ],
      (p) async {
        await p.signIn();
        expect(p.names, ['VM d', 'VM c', 'VM b', 'VM a']);
        for (final desktop in p.icon.last) {
          expect(desktop['id'], matches(RegExp(r'^[0-9a-f]{32}$')));
        }
        expect(p.icon.last.first['id'], _key('d'));
        final sent = p.icon.where((list) => list.isNotEmpty).length;
        await p.away();
        await p.back();
        await p.settle();
        expect(
          p.icon.where((list) => list.isNotEmpty).length,
          sent,
          reason: 'an unchanged list is not sent again',
        );
        p.api.inventory = [_desktop('d', name: '새 이름', favorite: true)];
        await p.away();
        await p.back();
        await p.settle();
        expect(p.names, ['새 이름']);
      },
    );

    phone('names nothing while no password is kept', [_desktop('a')], (
      p,
    ) async {
      expect(p.icon.last, isEmpty);
      await p.signIn();
      expect(p.names, ['VM a']);
    });

    phone('is emptied by a sign-out without a kept password', [_desktop('a')], (
      p,
    ) async {
      await p.signIn();
      expect(p.names, ['VM a']);
      await p.signOut();
      expect(p.icon.last, isEmpty);
    });

    phone(
      'is emptied without waiting for the server to answer a sign-out',
      [_desktop('a')],
      (p) async {
        await p.signIn();
        final slow = p.api.slowSignOut = Completer<void>();
        for (final key in ['account-menu', 'sign-out', 'confirm-sign-out']) {
          await p.t.ensureVisible(find.byKey(Key(key)));
          await p.t.tap(find.byKey(Key(key)));
          await p.settle();
        }
        expect(p.icon.last, isEmpty);
        slow.complete();
        await p.settle();
      },
    );

    phone(
      'keeps its desktops over a sign-out and a start with a kept password',
      [_desktop('a')],
      (p) async {
        await p.signIn();
        p.icon.clear();
        await p.signOut();
        await p.run();
        expect(p.icon, isEmpty, reason: 'what Android has stays');
        // Another person's ID: the password goes, and the desktops with it.
        await p.t.enterText(find.byKey(const Key('sign-in-id')), 'other');
        await p.t.pump();
        expect(p.icon.single, isEmpty);
        expect(p.kept, isNull);
      },
      before: (p) => p.kept = 'kept',
    );
  });

  group('a chosen shortcut', () {
    phone(
      'reads the list and asks before it connects',
      [_desktop('a'), _desktop('b')],
      (p) async {
        await p.signIn();
        final reads = p.count('desktops');
        await p.choose('b');
        expect(p.count('desktops'), reads + 1);
        expect(_question, findsOneWidget);
        expect(p.count('connect'), 0);
        await acceptStreamConnect(p.t, 'b');
        await p.connected();
        expect(find.byType(AndroidRemoteView), findsOneWidget);
      },
    );

    phone(
      'that started the app waits for the sign-in',
      [_desktop('a')],
      (p) async {
        expect(_question, findsNothing);
        await p.signIn();
        await p.settle();
        expect(_question, findsOneWidget);
        await acceptStreamConnect(p.t, 'a');
        await p.connected();
      },
      before: (p) => p.choseBefore = _key('a'),
    );

    phone(
      'is forgotten when the sign-in comes long after it',
      [_desktop('a')],
      (p) async {
        p.later = AndroidShortcuts.waits;
        await p.signIn();
        await p.settle();
        expect(_question, findsNothing);
      },
      before: (p) => p.choseBefore = _key('a'),
    );

    phone('brings the app back and asks then', [_desktop('a')], (p) async {
      await p.signIn();
      await p.away();
      await p.choose('a');
      expect(_question, findsNothing, reason: 'nobody sees it yet');
      await p.back();
      await p.settle();
      expect(_question, findsOneWidget);
    });

    phone(
      'is asked about again when the app went away while the list was read',
      [_desktop('a')],
      (p) async {
        await p.signIn();
        await p.away();
        await p.choose('a');
        // Back for a moment only: the list comes when nobody looks any more.
        final slow = p.api.slow = Completer<void>();
        await p.back();
        await p.settle();
        await p.away();
        slow.complete();
        await p.t.pump(const Duration(seconds: 5));
        expect(_question, findsNothing);
        await p.back();
        await p.settle();
        expect(_question, findsOneWidget);
      },
    );

    phone(
      'does not wait for a list that takes long',
      [_desktop('a')],
      (p) async {
        await p.signIn();
        final slow = p.api.slow = Completer<void>();
        await p.choose('a');
        expect(_question, findsNothing);
        await p.t.pump(const Duration(seconds: 3));
        await p.settle();
        expect(_question, findsOneWidget);
        slow.complete();
      },
    );

    phone('says when its desktop is not in the list', [_desktop('a')], (
      p,
    ) async {
      await p.signIn();
      await p.choose('a', 'https://another.invalid');
      expect(_question, findsNothing);
      expect(find.text('목록에 없는 데스크톱이에요'), findsOneWidget);
    });

    phone('asks to switch a desktop on that is off', [_desktop('a', on: false)], (
      p,
    ) async {
      await p.signIn();
      await p.choose('a');
      expect(_question, findsNothing);
      expect(p.count('connect'), 0);
      expect(p.count('power:start'), 0);
      expect(find.byType(Dialog), findsOneWidget);
      expect(find.textContaining('켤까요'), findsOneWidget);
    });

    phone(
      'leaves a question alone that is open already',
      [_desktop('a'), _desktop('b')],
      (p) async {
        await p.signIn();
        await p.choose('a');
        expect(_question, findsOneWidget);
        await p.choose('b');
        expect(_question, findsOneWidget);
        expect(find.byKey(const Key('confirm-connect-a')), findsOneWidget);
        expect(find.text('열려 있는 창을 닫고 다시 골라 주세요'), findsOneWidget);
      },
    );
  });

  group('while a desktop is open, a chosen shortcut', () {
    Future<void> streaming(_Phone p) async {
      await p.signIn();
      await p.choose('a');
      await acceptStreamConnect(p.t, 'a');
      await p.connected();
      expect(find.byType(AndroidRemoteView), findsOneWidget);
    }

    final both = [_desktop('a'), _desktop('b')];

    phone('of the same one changes nothing', both, (p) async {
      await streaming(p);
      await p.choose('a');
      expect(_leave, findsNothing);
      expect(find.byType(AndroidRemoteView), findsOneWidget);
      expect(p.count('connect'), 1);
    });

    phone('of another one asks once, and a yes opens it', both, (p) async {
      await streaming(p);
      await p.choose('b');
      expect(_leave, findsOneWidget);
      expect(find.text('VM b에 연결할까요?'), findsOneWidget);
      expect(find.textContaining('VM a 연결은 끊겨요.'), findsOneWidget);
      await p.t.tap(find.byKey(const Key('confirm-leave-for')));
      await p.connected(2);
      expect(_question, findsNothing, reason: 'it was asked already');
      expect(
        p.t.widget<AndroidRemoteView>(find.byType(AndroidRemoteView)).desktopId,
        'b',
      );
    });

    phone('of another one stays at a no', both, (p) async {
      await streaming(p);
      await p.choose('b');
      await p.t.tap(find.byKey(const Key('cancel-leave-for')));
      await p.settle();
      expect(_leave, findsNothing);
      expect(
        p.t.widget<AndroidRemoteView>(find.byType(AndroidRemoteView)).desktopId,
        'a',
      );
      expect(p.count('connect'), 1);
      // The first one, closed by hand later, brings nothing with it.
      p.t.state<NavigatorState>(find.byType(Navigator).last).pop();
      await p.settle();
      expect(find.byType(AndroidRemoteView), findsNothing);
      expect(p.count('connect'), 1);
    });

    // 다른 데스크톱 in the session menu goes the same way.
    phone(
      'like one chosen in its menu: named with its state, read again, opened',
      [
        _desktop('a'),
        _desktop('b', on: false),
        _desktop('c', used: DateTime.utc(2026, 12, 20)),
      ],
      (p) async {
        await streaming(p);
        final handle = p.t
            .widget<AndroidRemoteView>(find.byType(AndroidRemoteView))
            .handle!;
        expect(handle.others!('a'), [
          (id: 'c', name: 'VM c', state: null, opens: true),
          (id: 'b', name: 'VM b', state: '꺼짐', opens: true),
        ]);
        var told = 0;
        void listed() => told++;
        handle.listed!.addListener(listed);
        final reads = p.count('desktops');
        p.api.inventory = [_desktop('a'), _desktop('b'), _desktop('c')];
        handle.read!();
        await p.settle();
        handle.listed!.removeListener(listed);
        expect(p.count('desktops'), reads + 1);
        expect(told, greaterThan(0));
        expect([for (final other in handle.others!('a')) other.state], [
          null,
          null,
        ]);
        handle.choose!('b');
        await p.settle();
        expect(find.text('VM b에 연결할까요?'), findsOneWidget);
        await p.t.tap(find.byKey(const Key('confirm-leave-for')));
        await p.connected(2);
        expect(
          p.t
              .widget<AndroidRemoteView>(find.byType(AndroidRemoteView))
              .desktopId,
          'b',
        );
      },
    );

    // Nothing says the change here (this broker pushes none): the list's own
    // reading does, for as long as the menu is open.
    phone(
      'with the menu open the other desktops are kept current, not without',
      [_desktop('a'), _desktop('b', on: false)],
      (p) async {
        await streaming(p);
        final handle = p.t
            .widget<AndroidRemoteView>(find.byType(AndroidRemoteView))
            .handle!;
        List<String?> states() => [
          for (final other in handle.others!('a')) other.state,
        ];
        var reads = p.count('desktops');
        p.api.inventory = [_desktop('a'), _desktop('b')];
        await p.t.pump(androidFallbackPollInterval * 2);
        expect(p.count('desktops'), reads, reason: 'nobody looks');
        expect(states(), ['꺼짐']);
        // Without a picture this view has no menu to open; when it says so is
        // in android_other_desktop_test.dart.
        handle.debugShown = () => true;
        await p.t.pump(androidFallbackPollInterval);
        await p.settle();
        expect(p.count('desktops'), reads + 1);
        expect(states(), [null]);
        handle.debugShown = () => false;
        reads = p.count('desktops');
        await p.t.pump(androidFallbackPollInterval * 2);
        expect(p.count('desktops'), reads);
      },
    );

    // The view before stays until its way out was drawn, and gives back the
    // network's signals only then. The system bars stay hidden between the
    // two: Android 12 left them over the second one when they came back and
    // were hidden again at once.
    phone('gives the next one the whole screen and the network', both, (
      p,
    ) async {
      await streaming(p);
      expect(p.bars, [_shown, _hidden]);
      expect(p.network, ['listen']);
      await p.choose('b');
      await p.leave();
      await p.connected(2);
      expect(p.network, ['listen', 'cancel', 'listen']);
      expect(p.bars, [_shown, _hidden, _hidden]);
      // Left for the list, they are back.
      p.t.state<NavigatorState>(find.byType(Navigator).first).pop();
      await p.settle();
      expect(find.byType(AndroidRemoteView), findsNothing);
      expect(p.bars, [_shown, _hidden, _hidden, _shown]);
    });

    phone(
      'of one that cannot be connected to says why, and nothing is left',
      [_desktop('a'), _desktop('b', host: false)],
      (p) async {
        await streaming(p);
        final other = p.t
            .widget<AndroidRemoteView>(find.byType(AndroidRemoteView))
            .handle!
            .others!('a')
            .single;
        expect(other.opens, isFalse);
        expect(other.state, isNot('실행 중'));
        await p.choose('b');
        expect(_leave, findsNothing);
        expect(find.text('VM b: ${other.state}'), findsOneWidget);
        expect(find.byType(AndroidRemoteView), findsOneWidget);
      },
    );

    phone('asks by what the server says now', both, (p) async {
      await streaming(p);
      p.api.inventory = [_desktop('a'), _desktop('b', host: false)];
      await p.choose('b');
      expect(_leave, findsNothing, reason: 'the list was from before');
    });

    phone(
      'waits for a list read after the yes, also behind one on its way',
      both,
      (p) async {
        await streaming(p);
        await p.choose('b');
        final slow = p.api.slow = Completer<void>();
        p.t
            .widget<AndroidRemoteView>(find.byType(AndroidRemoteView))
            .handle!
            .read!();
        await p.settle();
        p.api.inventory = [_desktop('a'), _desktop('b', on: false)];
        await p.leave();
        expect(find.byType(AndroidRemoteView), findsNothing);
        expect(find.byType(Dialog), findsNothing);
        expect(p.bars.last, _hidden, reason: 'the next one may follow at once');
        slow.complete();
        await p.settle();
        expect(find.textContaining('켤까요'), findsOneWidget);
        expect(p.bars.last, _shown);
        expect(p.count('connect'), 1);
      },
    );

    phone('asks again when the list came long after the yes', both, (p) async {
      await streaming(p);
      await p.choose('b');
      final slow = p.api.slow = Completer<void>();
      await p.leave();
      p.later = const Duration(seconds: 31);
      slow.complete();
      await p.settle();
      expect(p.count('connect'), 1);
      expect(_question, findsOneWidget);
      expect(p.bars.last, _shown);
    });

    phone('opens nothing once the app is left after the yes', both, (p) async {
      await streaming(p);
      await p.choose('b');
      final slow = p.api.slow = Completer<void>();
      await p.leave();
      await p.away();
      slow.complete();
      await p.t.pump(const Duration(seconds: 2));
      await p.back();
      await p.settle();
      expect(p.count('connect'), 1);
      expect(_question, findsNothing);
      expect(find.byType(AndroidRemoteView), findsNothing);
      expect(p.bars.last, _shown);
    });

    phone(
      'of one that is off meanwhile asks to switch it on',
      both,
      (p) async {
        await streaming(p);
        await p.choose('b');
        p.api.inventory = [_desktop('a'), _desktop('b', on: false)];
        await p.t.tap(find.byKey(const Key('confirm-leave-for')));
        await p.settle();
        expect(find.byType(AndroidRemoteView), findsNothing);
        expect(find.textContaining('켤까요'), findsOneWidget);
        expect(p.count('connect'), 1);
      },
    );
  });

  group('홈 화면에 추가', () {
    Future<void> menu(_Phone p) async {
      final manage = find.byKey(const Key('desktop-more-a'));
      await p.t.ensureVisible(manage);
      await p.t.tap(manage);
      await p.settle();
    }

    final row = find.byKey(const Key('home-screen-a'));

    phone('asks Android with the desktop', [_desktop('a')], (p) async {
      await p.signIn();
      await menu(p);
      await p.t.ensureVisible(row);
      await p.t.tap(row);
      await p.settle();
      expect(p.pinned.single, {'id': _key('a'), 'name': 'VM a'});
      expect(find.text('홈 화면에 추가하지 못했어요'), findsNothing);
    });

    phone(
      'says so when it could not be asked',
      [_desktop('a')],
      (p) async {
        await p.signIn();
        await menu(p);
        await p.t.ensureVisible(row);
        await p.t.tap(row);
        await p.settle();
        expect(find.text('홈 화면에 추가하지 못했어요'), findsOneWidget);
      },
      before: (p) => p.pins = false,
    );

    phone(
      'is not offered where the launcher takes none',
      [_desktop('a')],
      (p) async {
        await p.signIn();
        await menu(p);
        expect(find.byKey(const Key('details-a')), findsOneWidget);
        expect(row, findsNothing);
      },
      before: (p) => p.canPin = false,
    );
  });
}
