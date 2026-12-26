import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/appearance_settings.dart';
import 'package:multitap_client/ui/components.dart';
import 'package:multitap_client/ui/themed_app.dart';

void main() {
  RawImage picture(WidgetTester tester) => tester.widget<RawImage>(
    find.descendant(
      of: find.byKey(const Key('scene-background-image')),
      matching: find.byType(RawImage),
    ),
  );

  Future<void> show(WidgetTester tester, {required bool dark}) {
    final appearance = AppAppearance(
      mode: dark ? ThemeMode.dark : ThemeMode.light,
    );
    addTearDown(appearance.dispose);
    return tester.pumpWidget(
      ThemedApp(
        appearance: appearance,
        title: 'Multitap',
        home: const SceneBackground(child: SizedBox()),
      ),
    );
  }

  setUp(() => imageCache
    ..clear()
    ..clearLiveImages());

  Future<void> read(WidgetTester tester) => tester.runAsync(() async {
    for (var i = 0; i < 200 && imageCache.currentSize == 0; i++) {
      await Future<void>.delayed(const Duration(milliseconds: 25));
    }
  });

  for (final dark in [true, false]) {
    testWidgets('A scene read ahead stands behind the first frame ($dark)', (
      tester,
    ) async {
      SceneBackground.prepare(BackgroundScene.peaks, dark: dark);
      await read(tester);
      expect(imageCache.currentSize, 1);
      await show(tester, dark: dark);
      expect(picture(tester).image, isNotNull);
      // The screen used the one that was read, and read no other.
      expect(imageCache.currentSize, 1);
    });
  }

  testWidgets('Without it the first frame has no picture', (tester) async {
    await show(tester, dark: true);
    expect(picture(tester).image, isNull);
    await read(tester);
  });
}
