import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/app_opening.dart';
import 'package:multitap_client/data/client_diagnostics.dart';
import 'package:multitap_client/data/product_log.dart';

void main() {
  const channel = MethodChannel('multitap/window');
  tearDown(() => AppOpening.debugSet(null));

  Future<int?> answered(WidgetTester tester, Object? value) async {
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      channel,
      (call) async => call.method == 'openedMs' ? value : null,
    );
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    await tester.pumpWidget(const SizedBox());
    // No frame is rasterized in a test.
    await AppOpening.load(firstFrame: Future.value());
    return AppOpening.take();
  }

  testWidgets('The runner says how long the start took, once', (tester) async {
    expect(await answered(tester, 1720), 1720);
    expect(AppOpening.take(), isNull);
  });

  testWidgets('An answer that is no such time is not told', (tester) async {
    for (final value in [null, -1, 3600001, '1720', 1.5]) {
      expect(await answered(tester, value), isNull, reason: '$value');
    }
  });

  testWidgets('A runner without the answer leaves it out', (tester) async {
    final messenger = tester.binding.defaultBinaryMessenger;
    // What a runner that does not know the name answers.
    messenger.setMockMessageHandler(channel.name, (_) async => null);
    addTearDown(() => messenger.setMockMessageHandler(channel.name, null));
    await tester.pumpWidget(const SizedBox());
    await AppOpening.load(firstFrame: Future.value());
    expect(AppOpening.take(), isNull);
  });

  test('It goes with the first records of the run, and with no later ones', () async {
    Future<Map<Object?, Object?>> started() async {
      final sent = <Map<String, Object?>>[];
      final diagnostics = ClientDiagnostics(
        log: ProductLog(),
        interval: Duration.zero,
        send: (report) async {
          sent.add(report);
          return DiagnosticDelivery.accepted;
        },
      );
      addTearDown(diagnostics.close);
      for (var i = 0; i < 50 && sent.isEmpty; i++) {
        await Future<void>.delayed(const Duration(milliseconds: 5));
      }
      final row = (sent.single['events']! as List).single as Map;
      expect(row['event'], 'appStarted');
      return row['values']! as Map;
    }

    AppOpening.debugSet(1720);
    expect(await started(), {'openMs': 1720});
    expect(await started(), isEmpty);
  });
}
