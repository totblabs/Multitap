// Quality modes (backlog #99) in the Windows streaming settings and the
// Android 스트리밍 화질 dialog. Keys and text only, so the same file runs
// (and fails) against a client without the modes. Broker, store and
// windows are fixtures; no real VM, display or input is involved.
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/show_rate_settings.dart';
import 'package:multitap_client/data/stream_capacity.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/stream_settings_dialog.dart';

import 'android/android_launcher_test.dart'
    as fixture
    show FakeBroker, MemoryStore;
import 'android/android_stream_preparation_test.dart'
    as preparation
    show desktop;

import 'helpers/stream_connect_consent.dart';

DesktopMachine _machine({
  int? maxBitrate = 100000000,
  int maxStreamFps = 60,
}) => DesktopMachine(
  id: 'pve-149',
  name: 'Preset fixture',
  description: '',
  kind: MachineKind.vm,
  status: MachineStatus.ready,
  specification: 'Windows',
  accent: Colors.blue,
  hostOnline: true,
  maxBitrate: maxBitrate,
  maxStreamFps: maxStreamFps,
);

/// The monitor the settings window is on, and the fastest monitor of the PC
/// (the same one unless given), for one test.
void _monitor(int hz, {int? fastest}) {
  final before = viewRefreshRate, beforeFastest = fastestRefreshRate;
  viewRefreshRate = (_) async => hz;
  fastestRefreshRate = () async => fastest ?? hz;
  addTearDown(() {
    viewRefreshRate = before;
    fastestRefreshRate = beforeFastest;
  });
}

/// Whether the frame rate choice [rate] can be pressed.
bool _rateEnabled(WidgetTester tester, int rate) => tester
    .widget<SegmentedButton<int>>(find.byType(SegmentedButton<int>))
    .segments
    .singleWhere((segment) => segment.value == rate)
    .enabled;

class _Broker extends fixture.FakeBroker {
  _Broker({int? maxBitrate})
    : super([preparation.desktop(maxBitrate: maxBitrate)]);
  final requests = <StreamOptions>[];

  @override
  Future<BrokerConnection> connect(
    String token,
    String desktopId, {
    String mode = 'stream',
    StreamOptions? options,
  }) {
    requests.add(options!);
    return super.connect(token, desktopId, mode: mode, options: options);
  }
}

String _plain(WidgetTester tester, String key) {
  final text = tester.widget<Text>(find.byKey(Key(key)));
  return text.textSpan?.toPlainText() ?? text.data!;
}

/// The Windows mode row's selection, by name ('' when none is).
String _windowsMode(WidgetTester tester) {
  final selected = tester
      .widget<SegmentedButton<Object?>>(find.byKey(const Key('stream-preset')))
      .selected;
  return selected.isEmpty ? '' : (selected.single! as Enum).name;
}

Set<int> _windowsFps(WidgetTester tester) => tester
    .widget<SegmentedButton<int>>(find.byType(SegmentedButton<int>))
    .selected;

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final messenger =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;

  group('Windows streaming settings', () {
    Future<List<StreamOptions?>> open(
      WidgetTester tester, {
      DesktopMachine? machine,
      StreamOptions initial = StreamOptions.recommended,
      bool reconnect = false,
    }) async {
      tester.view.devicePixelRatio = 1;
      tester.view.physicalSize = const Size(1280, 1000);
      addTearDown(tester.view.reset);
      final results = <StreamOptions?>[];
      await tester.pumpWidget(
        MaterialApp(
          theme: buildAppTheme(),
          home: Builder(
            builder: (context) => TextButton(
              onPressed: () async => results.add(
                await showDialog<StreamOptions>(
                  context: context,
                  builder: (_) => StreamSettingsDialog(
                    machine: machine ?? _machine(),
                    initialOptions: initial,
                    reconnect: reconnect,
                  ),
                ),
              ),
              child: const Text('open'),
            ),
          ),
        ),
      );
      await tester.tap(find.text('open'));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('stream-advanced')));
      await tester.pumpAndSettle();
      return results;
    }

    Future<void> apply(WidgetTester tester) async {
      await tester.tap(find.byKey(const Key('apply-stream-settings')));
      await tester.pumpAndSettle();
    }

    testWidgets('A connection running at 144 fps is 작업 with 자동 lit, and can be held at 90', (
      tester,
    ) async {
      // What a 작업 connection carries once it was admitted at the monitor rate.
      _monitor(144);
      final results = await open(
        tester,
        machine: _machine(maxStreamFps: 240),
        initial: StreamOptions.recommended.withFps(144),
      );
      expect(_plain(tester, 'stream-preset-label'), '화질 모드  작업');
      expect(_windowsMode(tester), 'work');
      expect(_windowsFps(tester), {0});
      for (final rate in const [0, 165, 144, 120, 90, 60, 30]) {
        expect(find.byKey(Key('stream-rate-$rate')), findsOneWidget);
      }
      await tester.tap(find.byKey(const Key('stream-rate-90')));
      await tester.pump();
      expect(_windowsFps(tester), {90});
      expect(_plain(tester, 'stream-preset-label'), '화질 모드  사용자 설정');
      expect(_plain(tester, 'stream-current-summary'), startsWith('90 fps'));
      await apply(tester);
      // The request asks again from 60 and carries the ceiling beside it.
      expect(results.single!.fps, 60);
      expect(results.single!.rateCap, 90);
      expect(results.single!.rateChoice, 90);
      expect(results.single!.toJson().containsKey('rateCap'), isFalse);
    });

    testWidgets('Only a frame rate the monitor and the desktop take can be pressed', (
      tester,
    ) async {
      // A 144 Hz monitor and a Host that takes 240: 165 is more than the
      // monitor shows.
      _monitor(144);
      final results = await open(tester, machine: _machine(maxStreamFps: 240));
      expect(
        {for (final rate in const [165, 144, 120, 90, 60, 30]) rate: _rateEnabled(tester, rate)},
        {165: false, 144: true, 120: true, 90: true, 60: true, 30: true},
      );
      expect(_rateEnabled(tester, 0), isTrue);
      expect(_plain(tester, 'stream-rate-hint'), '자동은 모니터 주사율 144 Hz까지 올려요.');
      // Pressing the one that cannot be chosen changes nothing.
      await tester.tap(find.byKey(const Key('stream-rate-165')), warnIfMissed: false);
      await tester.pump();
      expect(_windowsFps(tester), {0});
      await tester.tap(find.byKey(const Key('stream-rate-144')));
      await tester.pump();
      expect(_windowsFps(tester), {144});
      await apply(tester);
      expect(results.single!.rateCap, 144);
      expect(results.single!.fps, 60);
    });

    testWidgets('A PC measured to draw fewer says so: Auto goes that far, and a faster rate is still the user\'s to choose', (
      tester,
    ) async {
      _monitor(144);
      // On record, on either decode path: 144 asked, 122 a second shown in
      // ten minutes of it.
      final dir = Directory.systemTemp.createTempSync('show-rate-dialog');
      final at = DateTime.now().millisecondsSinceEpoch ~/ 1000;
      final slow = {'144': {'seconds': 600, 'behind': 600, 'drawn': 78000, 'shown': 73200, 'at': at}};
      addTearDown(() => ShowRateSettings.adapter = null);
      await tester.runAsync(() async {
        final store = ShowRateSettings(File('${dir.path}/showing.json'));
        store.file.writeAsStringSync(jsonEncode({
          'shows': {'1002:164e': {'hardware': slow, 'cpu': slow}},
        }));
        await ShowRateSettings.init(store, adapter: '1002:164e');
      });
      final results = await open(tester, machine: _machine(maxStreamFps: 240));
      expect(_plain(tester, 'stream-rate-hint'), '자동은 PC가 그리는 속도에 맞춰 120 fps까지 올려요.');
      expect(_windowsFps(tester), {0});
      // What the monitor and the desktop take can still be chosen.
      expect(
        {for (final rate in const [165, 144, 120]) rate: _rateEnabled(tester, rate)},
        {165: false, 144: true, 120: true},
      );
      await tester.tap(find.byKey(const Key('stream-rate-144')));
      await tester.pump();
      await apply(tester);
      expect(results.single!.rateCap, 144);
      await tester.runAsync(() async {
        await ShowRateSettings.init(ShowRateSettings(File('${dir.path}/none.json')));
        // The window's own read of the file is still open here (a test's
        // clock does not run it to its end): the folder goes when it can.
        try {
          dir.deleteSync(recursive: true);
        } on FileSystemException {
          // Left in the temporary folder.
        }
      });
    });

    testWidgets('A desktop that sends 60 offers no more on a fast monitor, and says so', (
      tester,
    ) async {
      _monitor(180);
      await open(tester);
      expect(
        {for (final rate in const [165, 144, 120, 90, 60, 30]) rate: _rateEnabled(tester, rate)},
        {165: false, 144: false, 120: false, 90: false, 60: true, 30: true},
      );
      expect(_plain(tester, 'stream-rate-hint'), '이 데스크톱은 60 fps까지 보내요.');
      await tester.tap(find.byKey(const Key('stream-rate-120')), warnIfMissed: false);
      await tester.pump();
      expect(_windowsFps(tester), {0});
    });

    testWidgets('A fast monitor and a fast desktop offer every rate, each label whole in its own part', (
      tester,
    ) async {
      _monitor(240);
      await open(tester, machine: _machine(maxStreamFps: 240));
      for (final rate in const [165, 144, 120, 90, 60, 30]) {
        expect(_rateEnabled(tester, rate), isTrue, reason: '$rate');
      }
      expect(_plain(tester, 'stream-rate-hint'), '자동은 모니터 주사율 240 Hz까지 올려요.');
      // Seven parts in the panel's width: no label is cut or runs into the next.
      final row = tester.getRect(find.byType(SegmentedButton<int>));
      final part = row.width / 7;
      var left = row.left;
      for (final rate in const [0, 165, 144, 120, 90, 60, 30]) {
        final label = tester.getRect(find.byKey(Key('stream-rate-$rate')));
        expect(label.left, greaterThanOrEqualTo(left), reason: '$rate starts in its part');
        expect(label.right, lessThanOrEqualTo(left + part + 0.5), reason: '$rate ends in its part');
        expect(label.height, lessThan(24), reason: '$rate is one line');
        left += part;
      }
    });

    testWidgets('Before connecting the fastest monitor of the PC counts; a connection asks its own window', (
      tester,
    ) async {
      // The launcher on a 60 Hz panel, a 144 Hz monitor beside it: the
      // desktop's window can open there, so 144 can be chosen beforehand.
      _monitor(60, fastest: 144);
      await open(tester, machine: _machine(maxStreamFps: 240));
      expect(_rateEnabled(tester, 144), isTrue);
      expect(_rateEnabled(tester, 165), isFalse);
      expect(_plain(tester, 'stream-rate-hint'), '자동은 모니터 주사율 144 Hz까지 올려요.');
      await tester.tap(find.text('취소'));
      await tester.pumpAndSettle();
      // The same PC, in the panel of a connection shown on the 60 Hz panel.
      await open(tester, machine: _machine(maxStreamFps: 240), reconnect: true);
      expect(_rateEnabled(tester, 60), isTrue);
      expect(_rateEnabled(tester, 90), isFalse);
      expect(_plain(tester, 'stream-rate-hint'), '자동은 모니터 주사율 60 Hz까지 올려요.');
    });

    testWidgets('A window that answers the monitor question with no number counts as 60', (
      tester,
    ) async {
      // What every other test's window channel does: it answers `true` to any
      // call. The first whole run of this change failed 16 tests on that.
      const channel = MethodChannel('multitap/window');
      messenger.setMockMethodCallHandler(channel, (_) async => true);
      addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
      await open(tester, machine: _machine(maxStreamFps: 240));
      expect(tester.takeException(), isNull);
      expect(_rateEnabled(tester, 60), isTrue);
      expect(_rateEnabled(tester, 90), isFalse);
      expect(_plain(tester, 'stream-rate-hint'), '자동은 모니터 주사율 60 Hz까지 올려요.');
    });

    testWidgets('A connection held at 60 shows 60 lit, and 자동 gives the monitor rate back', (
      tester,
    ) async {
      final results = await open(
        tester,
        initial: StreamOptions.recommended.withRateChoice(60),
      );
      expect(_windowsFps(tester), {60});
      expect(_plain(tester, 'stream-preset-label'), '화질 모드  사용자 설정');
      await tester.tap(find.byKey(const Key('stream-rate-0')));
      await tester.pump();
      expect(_plain(tester, 'stream-preset-label'), '화질 모드  작업');
      await apply(tester);
      expect(results.single!.rateCap, 0);
      expect(results.single!.fps, 60);
    });

    testWidgets('A new connection starts at 작업 (the monitor\'s rate, automatic)', (
      tester,
    ) async {
      final results = await open(tester);
      expect(_plain(tester, 'stream-preset-label'), '화질 모드  작업');
      expect(_windowsMode(tester), 'work');
      // 자동: up to the monitor's rate (0); the request itself starts from 60.
      expect(_windowsFps(tester), {0});
      expect(_plain(tester, 'stream-bitrate-label'), '영상 전송률  자동');
      await apply(tester);
      expect(results.single!.fps, 60);
      expect(results.single!.automaticBitrate, isTrue);
    });

    testWidgets(
      '절약 asks for 30 fps and at most 8 Mbps; 작업 brings back the default',
      (tester) async {
        final results = await open(tester);
        await tester.tap(find.byKey(const Key('stream-preset-saver')));
        await tester.pump();
        expect(_plain(tester, 'stream-preset-label'), '화질 모드  절약');
        expect(_windowsMode(tester), 'saver');
        expect(_windowsFps(tester), {30});
        expect(_plain(tester, 'stream-bitrate-label'), '영상 전송률  자동');
        expect(
          _plain(tester, 'stream-current-summary'),
          '30 fps · 자동 전송률 · 최대 8 Mbps',
        );
        expect(
          find.text('연결 상태에 맞춰 전송률을 조절해요. 최대 8 Mbps'),
          findsOneWidget,
        );
        await apply(tester);
        final saver = results.single!;
        expect(saver.fps, 30);
        final asked = saver.negotiated(100000000);
        expect((asked.automaticBitrate, asked.bitrate), (true, 8000000));
        expect(saver.audio, isTrue, reason: 'a mode leaves sound as it was');

        final again = await open(tester, initial: saver);
        expect(_windowsMode(tester), 'saver', reason: 'kept for the session');
        await tester.tap(find.byKey(const Key('stream-preset-work')));
        await tester.pump();
        expect(_windowsMode(tester), 'work');
        await apply(tester);
        expect(again.single!.fps, 60);
        expect(again.single!.automaticBitrate, isTrue);
      },
    );

    testWidgets('From 절약 another frame rate keeps the 8 Mbps, 직접 설정 starts '
        'there, and 자동 goes up to the desktop\'s own again', (tester) async {
      Future<StreamOptions> after(List<Finder> presses) async {
        final results = await open(tester, initial: StreamPreset.saver.options);
        expect(_windowsMode(tester), 'saver');
        for (final press in presses) {
          await tester.tap(press);
          await tester.pump();
          expect(_plain(tester, 'stream-preset-label'), '화질 모드  사용자 설정');
        }
        await apply(tester);
        return results.single!.negotiated(100000000);
      }

      final faster = await after([find.byKey(const Key('stream-rate-60'))]);
      expect(
        (faster.fps, faster.automaticBitrate, faster.bitrate),
        (60, true, 8000000),
      );
      final manual = await after([find.text('직접 설정')]);
      expect((manual.automaticBitrate, manual.bitrate), (false, 8000000));
      final automatic = await after([find.text('직접 설정'), find.text('자동 (권장)')]);
      expect(
        (automatic.fps, automatic.automaticBitrate, automatic.bitrate),
        (30, true, 100000000),
      );
    });

    testWidgets('Changing one setting reads 사용자 설정; sound is always on', (
      tester,
    ) async {
      final results = await open(tester);
      // No sound switch: sound is no choice.
      expect(find.byKey(const Key('stream-audio')), findsNothing);
      expect(_windowsMode(tester), 'work');
      await tester.tap(find.byKey(const Key('stream-rate-30')));
      await tester.pump();
      expect(_plain(tester, 'stream-preset-label'), '화질 모드  사용자 설정');
      expect(_windowsMode(tester), '');
      await apply(tester);
      expect(results.single!.fps, 30);
      expect(results.single!.automaticBitrate, isTrue);
      expect(results.single!.audio, isTrue);
    });

    testWidgets('A released Host (fixed 4-20 Mbps) shows the same modes', (
      tester,
    ) async {
      // What a released Host's connection echoes for 작업: fixed 20 Mbps.
      final results = await open(
        tester,
        machine: _machine(maxBitrate: null),
        initial: const StreamOptions(),
      );
      expect(_windowsMode(tester), 'work');
      await tester.tap(find.byKey(const Key('stream-preset-saver')));
      await tester.pump();
      expect(_plain(tester, 'stream-bitrate-label'), '영상 전송률  8 Mbps');
      expect(_plain(tester, 'stream-current-summary'), '30 fps · 8 Mbps');
      await apply(tester);
      expect(results.single!.fps, 30);
      expect(results.single!.negotiated(null).bitrate, 8000000);
    });
  });

  group('Android 스트리밍 화질', () {
    setUp(() {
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
      for (final channel in [
        const MethodChannel('multitap/pen-input'),
        AndroidSessionKeepalive.channel,
        AndroidStore.channel,
      ]) {
        messenger.setMockMethodCallHandler(channel, null);
      }
    });

    Future<(fixture.MemoryStore, _Broker)> signIn(
      WidgetTester tester, {
      String? savedQuality,
      int? maxBitrate,
    }) async {
      tester.view.devicePixelRatio = 3;
      tester.view.physicalSize = const Size(1080, 2400);
      addTearDown(tester.view.reset);
      final store = fixture.MemoryStore(
        origin: 'https://fixture.invalid',
        username: 'tester',
        prefs: {'launcher.view': 'cards', 'stream.quality': ?savedQuality},
      )..install();
      final broker = _Broker(maxBitrate: maxBitrate);
      await tester.pumpWidget(AndroidVdiApp(apiFactory: (_) => broker));
      await tester.pumpAndSettle();
      await tester.enterText(
        find.byKey(const Key('sign-in-password')),
        'fixture-password',
      );
      await tester.ensureVisible(find.byKey(const Key('login-submit')));
      await tester.tap(find.byKey(const Key('login-submit')));
      await tester.pumpAndSettle();
      addTearDown(() async {
        await tester.pumpWidget(const SizedBox());
        await tester.pumpAndSettle();
      });
      return (store, broker);
    }

    Future<void> openDialog(WidgetTester tester) async {
      // ▾ beside the main button holds 화질 옵션, as on Windows.
      await tester.ensureVisible(find.byKey(const Key('stream-modes-pve-149')));
      await tester.tap(find.byKey(const Key('stream-modes-pve-149')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('stream-settings-pve-149')));
      await tester.pumpAndSettle();
      await tester.ensureVisible(find.text('고급 설정'));
      await tester.tap(find.text('고급 설정'));
      await tester.pumpAndSettle();
    }

    bool chip(WidgetTester tester, String key) =>
        tester.widget<ChoiceChip>(find.byKey(Key(key))).selected;

    Future<void> tapChip(WidgetTester tester, String key) async {
      await tester.ensureVisible(find.byKey(Key(key)));
      await tester.tap(find.byKey(Key(key)));
      await tester.pump();
    }

    // 연결 of the dialog: what the broker is asked for.
    Future<StreamOptions> connect(WidgetTester tester, _Broker broker) async {
      await tester.tap(
        find.descendant(
          of: find.byType(AndroidStreamDialog),
          matching: find.widgetWithText(FilledButton, '연결'),
        ),
      );
      await tester.pumpAndSettle();
      await acceptStreamConnect(tester, 'pve-149');
      return broker.requests.single;
    }

    testWidgets(
      'Fresh: 작업 is chosen; 절약 sends 30 fps at 8 Mbps and is remembered',
      (tester) async {
        final (store, broker) = await signIn(tester);
        await openDialog(tester);
        expect(find.text('화질 모드 · 작업'), findsOneWidget);
        expect(chip(tester, 'preset-work'), isTrue);
        expect(chip(tester, 'preset-saver'), isFalse);
        expect(chip(tester, 'fps-60'), isTrue);
        expect(chip(tester, 'bitrate-0'), isTrue, reason: '자동');
        await tapChip(tester, 'preset-saver');
        expect(find.text('화질 모드 · 절약'), findsOneWidget);
        expect(chip(tester, 'preset-saver'), isTrue);
        expect(chip(tester, 'fps-30'), isTrue);
        expect(chip(tester, 'bitrate-8'), isTrue);
        expect(_plain(tester, 'android-c-stream-summary'), '30 fps · 8 Mbps');
        final sent = await connect(tester, broker);
        expect(sent.fps, 30);
        expect(sent.negotiated(null).bitrate, 8000000);
        expect(sent.audio, isTrue, reason: 'a mode leaves sound as it was');
        expect(
          store.prefs['stream.quality'],
          '{"fps":30,"bitrate":8,"audio":true}',
        );
      },
    );

    // The saved form is the one an earlier version wrote for its fixed 8 Mbps.
    testWidgets('A remembered 절약 opens as 절약, automatic up to 8 Mbps where '
        'the desktop is', (tester) async {
      const saved = '{"fps":30,"bitrate":8,"audio":true}';
      final (store, broker) = await signIn(
        tester,
        savedQuality: saved,
        maxBitrate: 100000000,
      );
      await openDialog(tester);
      expect(find.text('화질 모드 · 절약'), findsOneWidget);
      expect(chip(tester, 'preset-saver'), isTrue);
      expect(chip(tester, 'preset-work'), isFalse);
      expect(chip(tester, 'bitrate-8'), isTrue);
      expect(
        _plain(tester, 'android-c-stream-summary'),
        '30 fps · 자동 전송률 · 최대 8 Mbps',
      );
      final asked = (await connect(tester, broker)).negotiated(100000000);
      expect(
        (asked.fps, asked.automaticBitrate, asked.bitrate),
        (30, true, 8000000),
      );
      expect(store.prefs['stream.quality'], saved);
    });

    testWidgets('Changing one setting reads 사용자 설정 until it matches a mode', (
      tester,
    ) async {
      await signIn(tester);
      await openDialog(tester);
      await tapChip(tester, 'fps-30');
      expect(find.text('화질 모드 · 사용자 설정'), findsOneWidget);
      expect(chip(tester, 'preset-work'), isFalse);
      expect(chip(tester, 'preset-saver'), isFalse);
      await tapChip(tester, 'bitrate-8');
      expect(find.text('화질 모드 · 절약'), findsOneWidget);
      await tapChip(tester, 'preset-work');
      expect(chip(tester, 'fps-60'), isTrue);
      expect(chip(tester, 'bitrate-0'), isTrue);
    });
  });
}
