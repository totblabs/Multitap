// 다른 데스크톱 in the session menu of a phone: the other desktops of the list,
// and the one question that covers leaving this one and connecting to it. The
// real remote view with a picture; the desktop list itself is a fake (what it
// does with a choice is in android_shortcuts_test.dart).
import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/android/android_toolbar.dart';
import 'package:multitap_client/android/android_tv.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/print_session.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/app_theme.dart';

import '../clipboard_session_test.dart' as base;
import '../remote_session_test.dart' show SessionSocket;
import 'android_session_contract_test.dart' show AndroidNativeFake;

const _pen = MethodChannel('multitap/pen-input');
TestDefaultBinaryMessenger get _messenger =>
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;

/// The VM's printer sends a document, which is not whole yet.
class _Printer extends PrintSession {
  _Printer()
    : super(
        url: Uri.parse('wss://fixture.invalid/api/v1/sessions/other/print'),
        token: 'not-persisted',
        sessionId: 'other',
      );
  @override
  bool get receiving => true;
}

class _Phone {
  _Phone(this.t);
  final WidgetTester t;
  late RemoteSession session;
  final listed = ValueNotifier(0);
  int reads = 0, left = 0, gone = 0;
  final chosen = <String>[];
  List<AndroidOtherDesktop> others = [
    (id: 'b', name: '개발 VM', state: null, opens: true),
    (id: 'c', name: '회의실 PC', state: '꺼짐', opens: true),
  ];
  late final AndroidRemoteHandle handle = AndroidRemoteHandle(
    others: (desktopId) {
      expect(desktopId, 'a');
      return others;
    },
    listed: listed,
    read: () => reads++,
    choose: (id) async {
      chosen.add(id);
      final next = others.firstWhere((other) => other.id == id).name;
      asked = await handle.leaveFor(next, () => left++, source: 6);
    },
  );
  bool? asked;
  late SessionSocket stream;

  /// Connections asked for, and what the server answers to the next ones.
  int loads = 0;
  final refusals = <Object>[];

  Future<void> frames([int count = 6]) async {
    for (var i = 0; i < count; i++) {
      await t.pump(const Duration(milliseconds: 40));
    }
  }

  Future<void> open({
    Size size = const Size(412, 915),
    bool television = false,
    double text = 1,
    bool picture = true,
  }) async {
    t.view.physicalSize = size;
    t.view.devicePixelRatio = 1;
    addTearDown(t.view.reset);
    final view = AndroidRemoteView(
      name: '업무 PC',
      desktopId: 'a',
      token: 'not-persisted',
      handle: handle,
      options: const StreamOptions(),
      settings: const AndroidSessionSettings(helpSeen: true),
      decoderLimits: () async => null,
      density: () async => null,
      load: (options, _, scale) async {
        loads++;
        if (refusals.isNotEmpty) throw refusals.removeAt(0);
        return BrokerConnection(
          sessionId: base.sessionId,
          webSocketUrl: Uri.parse(
            'wss://fixture.invalid/api/v1/sessions/${base.sessionId}',
          ),
          options: options,
        );
      },
      sessionFactory: (connection, media, _) => session = RemoteSession(
        connection: connection,
        token: 'not-persisted',
        media: media,
        dialer: (_, _) async => stream = SessionSocket(),
      ),
      pictureBuilder: (_) => const ColoredBox(color: Color(0xFF2B4C6F)),
    );
    await t.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(brightness: Brightness.dark),
        builder: (context, child) => MediaQuery(
          data: MediaQuery.of(
            context,
          ).copyWith(textScaler: TextScaler.linear(text)),
          child: AndroidTvScope(
            television: television,
            child: RepaintBoundary(key: const Key('screen'), child: child!),
          ),
        ),
        home: Builder(
          builder: (context) => TextButton(
            onPressed: () async {
              await Navigator.of(
                context,
              ).push(MaterialPageRoute<void>(builder: (_) => view));
              gone++;
            },
            child: const Text('list'),
          ),
        ),
      ),
    );
    await t.tap(find.text('list'));
    await frames(12);
    if (!picture) return;
    stream.incoming.add(
      jsonEncode({
        'type': 'stream.info',
        'codec': 'h264',
        'width': 1280,
        'height': 720,
        'sourceWidth': 1280,
        'sourceHeight': 720,
      }),
    );
    await t.pump(const Duration(milliseconds: 20));
    stream.incoming.add(
      Uint8List(17)
        ..[0] = 1
        ..[1] = 1
        ..setAll(12, [0, 0, 0, 1, 0x65]),
    );
    await frames();
  }

  /// What is on screen, only where ANDROID_OTHER_CAPTURE_DIR names a folder.
  Future<void> look(String name) async {
    final directory = Platform.environment['ANDROID_OTHER_CAPTURE_DIR'];
    if (directory == null) return;
    await t.pump(const Duration(milliseconds: 300));
    final screen = t.renderObject<RenderRepaintBoundary>(
      find.byKey(const Key('screen')),
    );
    await t.runAsync(() async {
      final image = await screen.toImage(pixelRatio: 2);
      final bytes = await image.toByteData(format: ui.ImageByteFormat.png);
      await File('$directory/$name.png').writeAsBytes(bytes!.buffer.asUint8List());
      image.dispose();
    });
  }

  Future<void> press(Finder what) async {
    await t.ensureVisible(what);
    await frames(2);
    await t.tap(what);
    await frames();
  }

  /// A shortcut of the phone's screen asks the same question, also while the
  /// connection is on its way back.
  Future<void> question() async {
    unawaited(handle.leaveFor('개발 VM', () => left++));
    await frames();
    expect(_question, findsOneWidget);
  }

  /// The relay socket ends without a reason (Wi-Fi gone).
  Future<void> drop() async {
    unawaited(stream.incoming.close());
    await frames(2);
  }

  Future<void> no() async {
    await press(find.byKey(const Key('cancel-leave-for')));
    expect(_question, findsNothing);
  }

  Future<void> menu() => press(find.byKey(const Key('expand-session-toolbar')));

  Future<void> close() async {
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 7));
  }
}

final _row = find.byKey(const Key('android-session-others'));
final _question = find.byKey(const Key('leave-for-dialog'));

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  setUpAll(() async {
    final font = FontLoader('Pretendard');
    for (final weight in ['Regular', 'Medium', 'SemiBold', 'Bold']) {
      font.addFont(rootBundle.load('assets/fonts/Pretendard-$weight.otf'));
    }
    await font.load();
    await (FontLoader(
      'MaterialIcons',
    )..addFont(rootBundle.load('fonts/MaterialIcons-Regular.otf'))).load();
  });
  setUp(() {
    AndroidNativeFake().install();
    _messenger.setMockMethodCallHandler(_pen, (_) async => null);
    _messenger.setMockMethodCallHandler(
      AndroidSessionKeepalive.channel,
      (call) async => call.method == 'start' ? 'started' : true,
    );
  });
  tearDown(() {
    AndroidNativeFake.uninstall();
    _messenger.setMockMethodCallHandler(_pen, null);
    _messenger.setMockMethodCallHandler(AndroidSessionKeepalive.channel, null);
  });

  void phone(String name, Future<void> Function(_Phone p) body) =>
      testWidgets(name, (t) async {
        final p = _Phone(t);
        try {
          await body(p);
          expect(t.takeException(), isNull);
        } finally {
          await p.close();
        }
      });

  phone('the row leads to the others, and a yes leaves for the chosen one', (
    p,
  ) async {
    await p.open();
    await p.menu();
    expect(find.text('다른 데스크톱'), findsOneWidget);
    await p.look('menu');
    // Before the one that ends the connection, which stays the last.
    expect(
      p.t.getTopLeft(_row).dy,
      lessThan(p.t.getTopLeft(find.byKey(const Key('session-disconnect'))).dy),
    );
    expect(p.reads, 0);
    await p.press(_row);
    expect(p.reads, 1, reason: 'the list is as old as this connection');
    expect(find.text('개발 VM'), findsOneWidget);
    expect(find.text('회의실 PC'), findsOneWidget);
    expect(find.text('꺼짐'), findsOneWidget);
    await p.look('list');
    await p.press(find.byKey(const Key('other-desktop-b')));
    expect(_question, findsOneWidget);
    await p.look('question');
    expect(find.text('개발 VM에 연결할까요?'), findsOneWidget);
    expect(find.text('업무 PC 연결은 끊겨요.'), findsOneWidget);
    expect(p.left, 0);
    await p.press(find.byKey(const Key('confirm-leave-for')));
    await p.t.pump(const Duration(seconds: 1));
    expect(p.chosen, ['b']);
    expect((p.left, p.gone, p.asked), (1, 1, true));
    expect(find.byType(AndroidRemoteView), findsNothing);
  });

  phone('a no goes on with this one', (p) async {
    await p.open();
    await p.menu();
    await p.press(_row);
    await p.press(find.byKey(const Key('other-desktop-c')));
    await p.press(find.byKey(const Key('cancel-leave-for')));
    expect((p.left, p.gone), (0, 0));
    expect(find.byType(AndroidRemoteView), findsOneWidget);
    // And can be asked again.
    await p.menu();
    await p.press(_row);
    await p.press(find.byKey(const Key('other-desktop-b')));
    expect(_question, findsOneWidget);
  });

  phone('a document on its way from the printer goes with the connection, and both questions say so', (
    p,
  ) async {
    await p.open();
    final gone = find.textContaining('저장하지 않은 문서 1개는 사라져요');
    await p.question();
    expect(gone, findsNothing);
    await p.no();
    p.session.printer = _Printer();
    await p.question();
    expect(gone, findsOneWidget);
    await p.no();
    await p.menu();
    await p.press(find.byKey(const Key('session-disconnect')));
    expect(find.text('연결을 끊을까요?'), findsOneWidget);
    expect(gone, findsOneWidget);
    await p.press(find.text('취소'));
    expect(p.gone, 0);
    expect(find.byType(AndroidRemoteView), findsOneWidget);
  });

  phone('the open list follows what the server says', (p) async {
    await p.open();
    await p.menu();
    await p.press(_row);
    p.others = [(id: 'c', name: '회의실 PC', state: null, opens: true)];
    p.listed.value++;
    await p.frames();
    expect(find.text('개발 VM'), findsNothing);
    expect(find.text('회의실 PC'), findsOneWidget);
    expect(find.text('꺼짐'), findsNothing);
    // None is left: back to the menu's rows, without this one.
    p.others = [];
    p.listed.value++;
    await p.frames();
    expect(_row, findsNothing);
    expect(find.text('회의실 PC'), findsNothing);
    await p.press(find.byKey(const Key('expand-session-toolbar')));
    await p.menu();
    expect(find.byKey(const Key('session-disconnect')), findsOneWidget);
    expect(_row, findsNothing);
  });

  phone('one that cannot be connected to says why and is not left for', (
    p,
  ) async {
    p.others = [
      ...p.others,
      (id: 'd', name: '설계 VM', state: 'Windows 시작 중', opens: false),
    ];
    await p.open();
    await p.menu();
    await p.press(_row);
    expect(find.text('Windows 시작 중'), findsOneWidget);
    await p.look('blocked');
    await p.press(find.byKey(const Key('other-desktop-d')));
    expect(p.chosen, isEmpty);
    expect(_question, findsNothing);
    expect(find.byType(AndroidRemoteView), findsOneWidget);
  });

  group('at a no, the connection that', () {
    phone('dropped under the question comes back', (p) async {
      await p.open();
      await p.question();
      await p.drop();
      await p.t.pump(const Duration(seconds: 5));
      expect(p.loads, 1, reason: 'the question is answered first');
      await p.no();
      await p.t.pump(const Duration(seconds: 1));
      await p.frames();
      expect(p.loads, 2);
      expect((p.left, p.gone), (0, 0));
    });

    phone('was about to be tried again is tried again', (p) async {
      await p.open();
      await p.drop();
      await p.question();
      await p.t.pump(const Duration(seconds: 5));
      expect(p.loads, 1);
      await p.no();
      expect(p.loads, 2, reason: 'its time had come');
      // And its tries go on as before, at growing distances while no picture
      // comes.
      p.refusals.add(const BrokerException('network_error'));
      await p.drop();
      await p.t.pump(const Duration(seconds: 2));
      await p.frames();
      expect(p.loads, 3);
      await p.t.pump(const Duration(seconds: 4));
      await p.frames();
      expect(p.loads, 4);
    });

    phone('dropped while the app was away comes back', (p) async {
      final binding = p.t.binding;
      await p.open();
      await p.question();
      for (final state in const [
        AppLifecycleState.inactive,
        AppLifecycleState.hidden,
        AppLifecycleState.paused,
      ]) {
        binding.handleAppLifecycleStateChanged(state);
      }
      await p.drop();
      await p.t.pump(const Duration(seconds: 20));
      for (final state in const [
        AppLifecycleState.hidden,
        AppLifecycleState.inactive,
        AppLifecycleState.resumed,
      ]) {
        binding.handleAppLifecycleStateChanged(state);
      }
      await p.frames();
      await p.t.pump(const Duration(seconds: 2));
      expect(p.loads, 1);
      await p.no();
      await p.t.pump(const Duration(seconds: 1));
      await p.frames();
      expect(p.loads, 2);
    });

    phone('waited for the server to restart goes on', (p) async {
      p.refusals.add(const BrokerException('server_restarting', 502));
      await p.open(picture: false);
      expect(p.loads, 1);
      await p.question();
      await p.t.pump(const Duration(seconds: 5));
      expect(p.loads, 1);
      await p.no();
      await p.frames();
      expect(p.loads, 2);
    });
  });

  phone('the list is asked for as long as the menu is open', (p) async {
    await p.open();
    expect(p.handle.othersShown, isFalse);
    await p.menu();
    expect(p.handle.othersShown, isTrue);
    await p.press(_row);
    expect(p.handle.othersShown, isTrue);
    // Back goes to the menu, then closes it.
    final bar = p.t.state<AndroidSessionBarState>(
      find.byType(AndroidSessionBar),
    );
    bar.back();
    await p.frames();
    expect(p.handle.othersShown, isTrue);
    bar.back();
    await p.frames();
    expect(p.handle.othersShown, isFalse);
    await p.menu();
    await p.close();
    expect(p.handle.othersShown, isFalse, reason: 'the desktop was left');
  });

  phone('with one desktop there is no row', (p) async {
    p.others = [];
    await p.open();
    await p.menu();
    expect(find.byKey(const Key('session-disconnect')), findsOneWidget);
    expect(_row, findsNothing);
  });

  phone('a television keeps its own menu', (p) async {
    await p.open(television: true, size: const Size(960, 540));
    expect(_row, findsNothing);
  });

  for (final (name, size, text) in [
    ('a small phone', const Size(320, 568), 1.0),
    ('a phone on its side', const Size(915, 412), 1.0),
    ('large text', const Size(360, 740), 2.0),
  ]) {
    phone('many long names fit $name', (p) async {
      p.others = [
        for (var n = 0; n < 24; n++)
          (
            id: 'd$n',
            name: '아주 긴 이름을 가진 개발용 데스크톱 번호 $n (Windows 11 Pro)',
            state: n % 4 == 1
                ? 'Windows 응답이 없어요. 화면이 멈춘 것 같아요'
                : n.isOdd
                ? '꺼짐'
                : null,
            opens: n % 4 != 1,
          ),
      ];
      await p.open(size: size, text: text);
      await p.menu();
      await p.look('$name menu');
      await p.press(_row);
      await p.look('$name list');
      await p.press(find.byKey(const Key('other-desktop-d23')));
      expect(p.chosen, ['d23']);
      expect(_question, findsOneWidget);
    });
  }
}
