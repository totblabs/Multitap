// The Android frame rate choice (목표 프레임): the same one as on Windows, 자동
// and the fixed rates, before a connection and in the session's 화질; and how
// the screen's own rate is learned (screen-rate-v1, ScreenRate.kt).
import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_session_ui.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/android/android_stream_preparation.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/connect_timing.dart';
import 'package:multitap_client/data/stream_capacity.dart';
import 'package:multitap_client/data/stream_size.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/app_theme.dart';

/// Writes what the two places look like, in the app's own font, where given.
const _captureRoot = String.fromEnvironment('MULTITAP_RATE_CAPTURE');
const _captureKey = Key('android-frame-rate-render');

BrokerDesktop _desktop({int fps = 240, bool sizes = true}) => BrokerDesktop(
  id: 'pve-149',
  name: 'TESTER',
  kind: 'vm',
  description: '',
  os: 'Windows 11',
  status: 'online',
  canConnect: true,
  canStream: true,
  hostConnected: true,
  streamSizeV2: sizes,
  maxStreamFps: fps,
  maxBitrate: 100000000,
);

/// What the screen says of itself, for one test.
void _screen(int hz) {
  final before = viewRefreshRate;
  viewRefreshRate = (_) async => hz;
  addTearDown(() => viewRefreshRate = before);
}

Future<void> _capture(WidgetTester tester, String name) async {
  if (_captureRoot.isEmpty) return;
  await tester.runAsync(() async {
    final image = await tester
        .renderObject<RenderRepaintBoundary>(find.byKey(_captureKey))
        .toImage(pixelRatio: 2);
    final data = await image.toByteData(format: ui.ImageByteFormat.png);
    image.dispose();
    await Directory(_captureRoot).create(recursive: true);
    await File('$_captureRoot/$name.png').writeAsBytes(
      data!.buffer.asUint8List(),
    );
  });
}

Future<void> _tap(WidgetTester tester, String key) async {
  final target = find.byKey(Key(key));
  await tester.ensureVisible(target);
  await tester.pumpAndSettle();
  await tester.tap(target, warnIfMissed: false);
  await tester.pumpAndSettle();
}

ChoiceChip _chip(WidgetTester tester, int rate) =>
    tester.widget<ChoiceChip>(find.byKey(Key('fps-$rate')));

/// The texts of the choices, in their order.
List<String> _labels(WidgetTester tester, String prefix, List<int> rates) => [
  for (final rate in rates)
    tester
        .widgetList<RichText>(
          find.descendant(
            of: find.byKey(Key('$prefix-$rate')),
            matching: find.byType(RichText),
          ),
        )
        // The line breaks a Korean text may take are kept out of the words.
        .map((text) => text.text.toPlainText().replaceAll('\u2060', ''))
        .join('/'),
];

/// The line under the choices.
String? _hint(WidgetTester tester) =>
    tester.widget<Text>(find.byKey(const Key('fps-hint'))).data;

void _oneLine(WidgetTester tester, Finder within) {
  for (final box in tester.renderObjectList<RenderParagraph>(
    find.descendant(of: within, matching: find.byType(RichText)),
  )) {
    final lines = box.getBoxesForSelection(
      TextSelection(
        baseOffset: 0,
        extentOffset: box.text.toPlainText().length,
      ),
    );
    expect(
      lines.map((line) => line.top.round()).toSet().length,
      lessThanOrEqualTo(1),
      reason: box.text.toPlainText(),
    );
    expect(box.didExceedMaxLines, isFalse, reason: box.text.toPlainText());
  }
}

Future<List<StreamOptions?>> _window(
  WidgetTester tester, {
  required BrokerDesktop desktop,
  AndroidStreamQuality initial = AndroidStreamQuality.recommended,
  Size size = const Size(412, 915),
  Brightness brightness = Brightness.dark,
}) async {
  final results = <StreamOptions?>[];
  tester.view.physicalSize = size;
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    RepaintBoundary(
      key: _captureKey,
      child: MaterialApp(
        theme: buildAppTheme(brightness: brightness),
        home: Builder(
          builder: (context) => Scaffold(
            body: TextButton(
              onPressed: () async => results.add(
                await showDialog<StreamOptions>(
                  context: context,
                  builder: (_) =>
                      AndroidStreamDialog(desktop: desktop, initial: initial),
                ),
              ),
              child: const Text('open'),
            ),
          ),
        ),
      ),
    ),
  );
  await tester.tap(find.text('open'));
  await tester.pumpAndSettle();
  await _tap(tester, 'android-c-stream-advanced');
  return results;
}

Future<List<StreamOptions>> _panel(
  WidgetTester tester, {
  required StreamOptions options,
  int desktopFps = 240,
  Size size = const Size(412, 915),
  Brightness brightness = Brightness.dark,
}) async {
  final applied = <StreamOptions>[];
  tester.view.physicalSize = size;
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    MaterialApp(
      theme: buildAppTheme(brightness: brightness),
      home: RepaintBoundary(
        key: _captureKey,
        child: Scaffold(
          body: AndroidStreamSettingsPanel(
            key: UniqueKey(),
            options: options,
            maxBitrate: 100000000,
            maxStreamFps: desktopFps,
            onApply: applied.add,
            onCancel: () {},
          ),
        ),
      ),
    ),
  );
  await tester.pumpAndSettle();
  return applied;
}

void main() {
  setUpAll(() async {
    // The app's own font: what fits in one line is measured in it.
    await (FontLoader('Pretendard')
          ..addFont(rootBundle.load('assets/fonts/Pretendard-Regular.otf'))
          ..addFont(rootBundle.load('assets/fonts/Pretendard-SemiBold.otf')))
        .load();
  });
  tearDown(() => AppLanguageController.instance.select(AppLanguage.auto));

  test('the choice is kept as on Windows, and older forms still read', () {
    const quality = AndroidStreamQuality.recommended;
    expect(quality.rate, 0);
    for (final rate in [0, 165, 144, 120, 90, 60, 30]) {
      final chosen = quality.withRate(rate).withBitrate(40);
      expect(chosen.rate, rate);
      expect(chosen.fps, rate == 30 ? 30 : 60);
      expect(chosen.options.rateChoice, rate);
      expect(chosen.options.toJson().containsKey('rateCap'), isFalse);
      expect(AndroidStreamQuality.of(chosen.options).rate, rate);
      final read = AndroidStreamQuality.parse(chosen.encode());
      expect((read.rate, read.fps, read.bitrate), (rate, chosen.fps, 40));
    }
    // 자동 and 30 are written as every version so far wrote them.
    expect(quality.encode(), '{"fps":60,"bitrate":0,"audio":true}');
    expect(
      quality.withRate(30).encode(),
      '{"fps":30,"bitrate":0,"audio":true}',
    );
    expect(
      quality.withRate(90).encode(),
      '{"fps":60,"bitrate":0,"audio":true,"rateCap":90}',
    );
    // What the store takes at most (AndroidPreferencePolicy.kt).
    expect(
      quality.withRate(165).withBitrate(100).encode().length,
      lessThan(128),
    );
    // A saved ceiling that is none of the choices is 자동.
    for (final odd in ['61', '0', '"90"', '300', 'true', 'null', '30']) {
      final read = AndroidStreamQuality.parse(
        '{"fps":60,"bitrate":8,"audio":true,"rateCap":$odd}',
      );
      expect((read.rate, read.bitrate), (0, 8), reason: odd);
    }
    expect(
      AndroidStreamQuality.parse(
        '{"fps":30,"bitrate":8,"audio":true,"rateCap":90}',
      ).rate,
      30,
    );
    // The rate a connection was made for is not a choice.
    expect(
      AndroidStreamQuality.of(StreamOptions.recommended.withFps(120)).rate,
      0,
    );
  });

  test('a mode is not read into a rate the user holds', () {
    const quality = AndroidStreamQuality.recommended;
    expect(StreamPreset.of(quality.options, 100000000), StreamPreset.work);
    for (final rate in [120, 90, 60]) {
      expect(StreamPreset.of(quality.withRate(rate).options, 100000000), null);
    }
    expect(
      StreamPreset.of(quality.withRate(30).withBitrate(8).options, 100000000),
      StreamPreset.saver,
    );
  });

  test('which rates are listed, which of them reach, and what sets the top', () {
    expect(AndroidStreamQuality.rates(60), [0, 120, 90, 60, 30]);
    expect(AndroidStreamQuality.rates(120), [0, 120, 90, 60, 30]);
    expect(AndroidStreamQuality.rates(144), [0, 144, 120, 90, 60, 30]);
    expect(AndroidStreamQuality.rates(165), [0, 165, 144, 120, 90, 60, 30]);
    for (final (screen, desktop, top, hint, greyed) in [
      (120, 240, 120, '자동은 이 화면의 120 Hz까지 올려요.', false),
      (120, 120, 120, '자동은 이 화면의 120 Hz까지 올려요.', false),
      (165, 240, 165, '자동은 이 화면의 165 Hz까지 올려요.', false),
      (144, 120, 120, '이 데스크톱은 120 fps까지 보내요.', true),
      (120, 60, 60, '이 데스크톱은 60 fps까지 보내요.', true),
      (60, 60, 60, '이 데스크톱은 60 fps까지 보내요.', true),
      (60, 240, 60, '자동은 이 화면의 60 Hz까지 올려요.', true),
      (90, 240, 90, '자동은 이 화면의 90 Hz까지 올려요.', true),
      (30, 240, 60, '자동은 이 화면의 60 Hz까지 올려요.', true),
      // Not answered yet: only what the desktop says is known.
      (null, 240, 240, null, false),
      (null, 60, 60, '이 데스크톱은 60 fps까지 보내요.', true),
    ]) {
      final what = '$screen/$desktop';
      expect(androidRateTop(screen, desktop), top, reason: what);
      expect(androidRateHint(screen, desktop), hint, reason: what);
      expect(
        androidRateReason(screen, desktop),
        greyed ? hint : null,
        reason: what,
      );
    }
  });

  test('the chosen rate holds the connection, whatever the screen shows', () {
    for (final (rate, asked) in [(0, 120), (120, 120), (90, 90), (60, 60), (30, 30)]) {
      final options = androidViewportOptions(
        const Size(2960, 1848),
        AndroidStreamQuality.recommended.withRate(rate).options,
      );
      expect(options.rateChoice, rate);
      expect(
        admitDisplayRefresh(
          const [StreamSourceSize(2960, 1848)],
          options.fps,
          240,
          120,
          (sources, fps) async => DecoderAdmission(DecoderLimits.safeDefault, sources),
          cap: options.rateCap,
        ).then((said) => said.$1),
        completion(asked),
      );
    }
  });

  test('the screen\'s answer: its rate, and how it came, for the record', () async {
    expect(
      screenRateFacts({'hz': 120, 'before': 60, 'fastest': 120, 'ms': 96}),
      {'hz': 120, 'rateBefore': 60, 'rateFastest': 120, 'rateLookMs': 96},
    );
    // Nothing was waited for; a television is only read.
    expect(
      screenRateFacts({'hz': 120, 'before': 120, 'fastest': 120, 'ms': 0}),
      {'hz': 120, 'rateBefore': 120, 'rateFastest': 120},
    );
    expect(screenRateFacts({'hz': 60}), {'hz': 60});
    for (final none in [
      null,
      120,
      'x',
      <Object?, Object?>{},
      {'hz': 0},
      {'hz': -5},
      {'hz': 5000},
      {'hz': 59.9},
    ]) {
      expect(screenRateFacts(none), isNull, reason: '$none');
    }
    final facts = screenRateFacts({
      'hz': 120,
      'before': 60,
      'fastest': 120,
      'ms': 96,
    })!..remove('hz');
    expect(connectRateFields, containsAll(facts.keys));
    final (hz, admission) = await admitDisplayRefresh(
      const [StreamSourceSize(1920, 1080)],
      60,
      240,
      120,
      (sources, fps) async => DecoderAdmission(DecoderLimits.safeDefault, sources),
      screen: facts,
    );
    expect(hz, 120);
    expect(admission.facts, {
      'rateDisplay': 120,
      'rateCeiling': 240,
      'rateCap': 0,
      'rateLearned': 0,
      'rateBefore': 60,
      'rateFastest': 120,
      'rateLookMs': 96,
      'rateAsked': 120,
    });
  });

  testWidgets('before a connection: what 자동 goes up to, a number is asked for', (
    tester,
  ) async {
    _screen(120);
    final results = await _window(tester, desktop: _desktop());
    expect(_labels(tester, 'fps', [0, 120, 90, 60, 30]), [
      '자동',
      '120',
      '90',
      '60',
      '30',
    ]);
    expect(find.byKey(const Key('fps-144')), findsNothing);
    expect(_hint(tester), '자동은 이 화면의 120 Hz까지 올려요.');
    for (final rate in [0, 120, 90, 60, 30]) {
      expect(_chip(tester, rate).selected, rate == 0, reason: '$rate');
      expect(_chip(tester, rate).onSelected, isNotNull, reason: '$rate');
    }
    await _capture(tester, 'window-412-ko');
    await _tap(tester, 'fps-90');
    expect(_chip(tester, 90).selected, isTrue);
    expect(_chip(tester, 0).selected, isFalse);
    expect(find.text('화질 모드 · 사용자 설정'), findsOneWidget);
    expect(
      tester.widget<Text>(find.byKey(const Key('android-c-stream-summary'))).data,
      '90 fps · 자동',
    );
    await tester.tap(find.widgetWithText(FilledButton, '연결'));
    await tester.pumpAndSettle();
    expect((results.single!.rateCap, results.single!.fps), (90, 60));
    expect(results.single!.automaticBitrate, isTrue);
    expect(tester.takeException(), isNull);
  });

  testWidgets('a desktop without a fast card: 120 and 90 stay out of reach', (
    tester,
  ) async {
    _screen(120);
    final results = await _window(tester, desktop: _desktop(fps: 60));
    for (final rate in [120, 90]) {
      expect(_chip(tester, rate).onSelected, isNull, reason: '$rate');
      await _tap(tester, 'fps-$rate');
      expect(_chip(tester, rate).selected, isFalse, reason: '$rate');
    }
    expect(_hint(tester), '이 데스크톱은 60 fps까지 보내요.');
    await _capture(tester, 'window-412-desktop60');
    await _tap(tester, 'fps-60');
    await tester.tap(find.widgetWithText(FilledButton, '연결'));
    await tester.pumpAndSettle();
    expect((results.single!.rateCap, results.single!.fps), (60, 60));
    // A Host that cannot take another picture size never runs above 60.
    await tester.tap(find.text('open'));
    await tester.pumpAndSettle();
    expect(tester.takeException(), isNull);
  });

  testWidgets('a 60 Hz phone says it is the screen; a remembered 90 shows as it is', (
    tester,
  ) async {
    _screen(60);
    await _window(
      tester,
      desktop: _desktop(),
      initial: AndroidStreamQuality.recommended.withRate(90),
      size: const Size(360, 800),
    );
    expect(_hint(tester), '자동은 이 화면의 60 Hz까지 올려요.');
    // Still the user's choice (it holds on the next faster screen), and 자동 is one press away.
    expect(_chip(tester, 90).selected, isTrue);
    expect(_chip(tester, 90).onSelected, isNull);
    await _capture(tester, 'window-360-screen60');
    await _tap(tester, 'fps-0');
    expect(_chip(tester, 0).selected, isTrue);
    expect(tester.takeException(), isNull);
  });

  testWidgets('a desktop whose Host keeps one picture size stays at 60', (
    tester,
  ) async {
    _screen(120);
    await _window(tester, desktop: _desktop(fps: 240, sizes: false));
    expect(_hint(tester), '이 데스크톱은 60 fps까지 보내요.');
    expect(_chip(tester, 120).onSelected, isNull);
  });

  testWidgets('in a session: the same choices, applied by 다시 연결', (
    tester,
  ) async {
    _screen(120);
    // The connection runs at 120; the choice behind it is 자동.
    final applied = await _panel(
      tester,
      options: StreamOptions.recommended.withFps(120),
    );
    expect(_labels(tester, 'stream-fps', [0, 120, 90, 60, 30]), [
      '자동/최대 120',
      '120',
      '90',
      '60',
      '30',
    ]);
    expect(find.text('이 데스크톱은 60 fps까지 보내요.'), findsNothing);
    await _capture(tester, 'panel-412-ko');
    await _tap(tester, 'apply-stream-settings');
    expect(applied, isEmpty, reason: 'nothing changed');
    await _tap(tester, 'stream-fps-60');
    await _tap(tester, 'apply-stream-settings');
    expect((applied.single.rateCap, applied.single.fps), (60, 60));
    await _tap(tester, 'stream-fps-0');
    await _tap(tester, 'apply-stream-settings');
    expect(applied, hasLength(1), reason: 'back where it was');
    await _tap(tester, 'stream-fps-30');
    await _tap(tester, 'apply-stream-settings');
    expect((applied.last.rateCap, applied.last.fps), (0, 30));
    expect(tester.takeException(), isNull);
  });

  testWidgets('in a session on a desktop at 60: 120 and 90 do nothing and say why', (
    tester,
  ) async {
    _screen(120);
    final applied = await _panel(
      tester,
      options: StreamOptions.recommended,
      desktopFps: 60,
    );
    expect(find.text('이 데스크톱은 60 fps까지 보내요.'), findsOneWidget);
    await _capture(tester, 'panel-412-desktop60');
    await _tap(tester, 'stream-fps-120');
    await _tap(tester, 'apply-stream-settings');
    expect(applied, isEmpty);
    expect(tester.takeException(), isNull);
  });

  // No two-line text on a phone, in either language, on the narrowest phones
  // and on its side.
  for (final language in [AppLanguage.ko, AppLanguage.en]) {
    for (final (name, size) in const [
      ('360', Size(360, 780)),
      ('412', Size(412, 915)),
      ('side', Size(800, 360)),
      ('tablet', Size(1480, 924)),
    ]) {
      testWidgets('one line each: ${language.name}, $name', (tester) async {
        await AppLanguageController.instance.select(language);
        for (final (hz, fps) in const [(120, 240), (165, 240), (120, 60), (60, 240)]) {
          _screen(hz);
          await _window(tester, desktop: _desktop(fps: fps), size: size);
          for (final rate in AndroidStreamQuality.rates(hz)) {
            _oneLine(tester, find.byKey(Key('fps-$rate')));
          }
          final hint = tester.renderObject<RenderParagraph>(
            find.descendant(
              of: find.byKey(const Key('fps-hint')),
              matching: find.byType(RichText),
            ),
          );
          expect(
            hint.size.height,
            lessThan(12 * 1.5 * 1.5),
            reason: hint.text.toPlainText(),
          );
          // The five usual choices in one row, but on the narrowest phones.
          if (hz <= 120 && size.width > 400) {
            expect(
              {
                for (final rate in AndroidStreamQuality.rates(hz))
                  tester.getTopLeft(find.byKey(Key('fps-$rate'))).dy.round(),
              },
              hasLength(1),
              reason: '$hz',
            );
          }
          await _capture(tester, 'window-$name-${language.name}-$hz-$fps');
          expect(tester.takeException(), isNull);
          await _panel(
            tester,
            options: StreamOptions.recommended,
            desktopFps: fps,
            size: size,
          );
          _oneLine(tester, find.byKey(const Key('stream-fps')));
          await _capture(tester, 'panel-$name-${language.name}-$hz-$fps');
          expect(tester.takeException(), isNull);
        }
      });
    }
  }
}
