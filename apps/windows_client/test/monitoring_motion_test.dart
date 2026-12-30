// How the parts of 모니터링 come on screen (lib/ui/monitoring_motion.dart):
// once each, for a few hundred milliseconds, and not at all where the system
// asks for no animations. In-process only.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/ui/monitoring_charts.dart';
import 'package:multitap_client/ui/monitoring_motion.dart';

/// Holds a count of its own: a part whose state must outlive its entrance.
class _Counter extends StatefulWidget {
  const _Counter();
  @override
  State<_Counter> createState() => _CounterState();
}

class _CounterState extends State<_Counter> {
  int count = 0;
  @override
  Widget build(BuildContext context) => GestureDetector(
    onTap: () => setState(() => count++),
    child: SizedBox(width: 120, height: 40, child: Text('count $count')),
  );
}

void main() {
  Widget host(Widget child, {bool still = false}) => MediaQuery(
    data: MediaQueryData(disableAnimations: still),
    child: Directionality(
      textDirection: TextDirection.ltr,
      child: Center(child: SizedBox(width: 200, child: child)),
    ),
  );

  /// How much of the part shows; 1 once nothing stands around it any more.
  double shown(WidgetTester t) {
    final found = find.byType(Opacity);
    return found.evaluate().isEmpty ? 1 : t.widget<Opacity>(found).opacity;
  }

  testWidgets('a part comes in once, after its delay, and keeps what it holds', (t) async {
    await t.pumpWidget(
      host(
        const UsageEnter(
          delay: Duration(milliseconds: 100),
          duration: Duration(milliseconds: 200),
          child: _Counter(),
        ),
      ),
    );
    expect(shown(t), 0);
    // It can be pressed from its first frame.
    await t.tap(find.text('count 0'));
    await t.pump(const Duration(milliseconds: 90));
    expect(find.text('count 1'), findsOneWidget);
    expect(shown(t), 0);
    await t.pump(const Duration(milliseconds: 110));
    expect(shown(t), inExclusiveRange(0, 1));
    expect(
      t.widget<Transform>(find.byType(Transform)).transform.getTranslation().y,
      inExclusiveRange(0, 10),
    );
    await t.pump(const Duration(milliseconds: 120));
    // All there: nothing stands around it, and what it held is still its own.
    expect(find.byType(Opacity), findsNothing);
    expect(find.byType(Transform), findsNothing);
    expect(find.text('count 1'), findsOneWidget);
    // Built anew with the same key it does not come in again.
    await t.pumpWidget(
      host(
        const UsageEnter(
          delay: Duration(milliseconds: 100),
          duration: Duration(milliseconds: 200),
          child: _Counter(),
        ),
      ),
    );
    expect(shown(t), 1);
    expect(find.text('count 1'), findsOneWidget);
    expect(t.binding.hasScheduledFrame, isFalse);
  });

  testWidgets('a part that was on screen before, or a system without animations: there at once', (
    t,
  ) async {
    await t.pumpWidget(host(const UsageEnter(play: false, child: _Counter())));
    expect(find.byType(Opacity), findsNothing);
    expect(t.binding.hasScheduledFrame, isFalse);
    await t.pumpWidget(const SizedBox());
    await t.pumpWidget(host(const UsageEnter(child: _Counter()), still: true));
    expect(find.byType(Opacity), findsNothing);
    await t.pumpWidget(const SizedBox());
    await t.pumpWidget(host(const UsageSweep(child: _Counter()), still: true));
    expect(find.byType(ClipRect), findsNothing);
    await t.pumpWidget(const SizedBox());
    await t.pumpWidget(
      host(
        const UsageShareBar(share: .5, color: Colors.blue, track: Colors.grey),
        still: true,
      ),
    );
    expect(
      t.widget<FractionallySizedBox>(find.byType(FractionallySizedBox)).widthFactor,
      .5,
    );
  });

  test('the parts of a list follow each other closely, and the list is soon all there', () {
    expect(UsageEnter.stagger(0), Duration.zero);
    expect(UsageEnter.stagger(3), const Duration(milliseconds: 102));
    expect(UsageEnter.stagger(10), UsageEnter.stagger(200));
    expect(UsageEnter.stagger(200), lessThan(const Duration(milliseconds: 400)));
  });

  testWidgets('a day\'s line is drawn from its left to its right, once', (t) async {
    await t.pumpWidget(
      host(
        const UsageSweep(
          duration: Duration(milliseconds: 400),
          child: _Counter(),
        ),
      ),
    );
    Rect clip() {
      final box = t.renderObject<RenderBox>(find.byType(ClipRect));
      return t.widget<ClipRect>(find.byType(ClipRect)).clipper!.getClip(box.size);
    }

    expect(clip().right, 0);
    await t.pump(const Duration(milliseconds: 200));
    expect(clip().right, inExclusiveRange(0, 200));
    // What a mark draws over or under its line is not cut.
    expect(clip().top, lessThan(0));
    await t.tap(find.text('count 0'));
    await t.pump(const Duration(milliseconds: 220));
    expect(find.byType(ClipRect), findsNothing);
    expect(find.text('count 1'), findsOneWidget);
  });

  testWidgets('a bar grows to its length, and moves to a new one', (t) async {
    double part() =>
        t.widget<FractionallySizedBox>(find.byType(FractionallySizedBox)).widthFactor!;
    Widget bar(double share, {bool play = true}) => host(
      UsageShareBar(share: share, color: Colors.blue, track: Colors.grey, play: play),
    );
    await t.pumpWidget(bar(.8));
    expect(part(), 0);
    await t.pump(const Duration(milliseconds: 200));
    expect(part(), inExclusiveRange(0, .8));
    await t.pumpAndSettle();
    expect(part(), .8);
    await t.pumpWidget(bar(.4));
    await t.pump(const Duration(milliseconds: 100));
    expect(part(), inExclusiveRange(.4, .8));
    await t.pumpAndSettle();
    expect(part(), .4);
    // More than the whole is the whole; a row seen before stands at once.
    await t.pumpWidget(const SizedBox());
    await t.pumpWidget(bar(1.7, play: false));
    expect(part(), 1);
  });

  testWidgets('a new picture comes over the one before it', (t) async {
    Widget shot(int id) => host(
      SizedBox(
        height: 100,
        child: UsageCrossFade(id: id, child: Text('picture $id')),
      ),
    );
    await t.pumpWidget(shot(1));
    await t.pumpAndSettle();
    await t.pumpWidget(shot(2));
    await t.pump(const Duration(milliseconds: 200));
    expect(find.text('picture 1'), findsOneWidget);
    expect(find.text('picture 2'), findsOneWidget);
    await t.pumpAndSettle();
    expect(find.text('picture 1'), findsNothing);
    expect(find.text('picture 2'), findsOneWidget);
    // The same picture again changes nothing.
    await t.pumpWidget(shot(2));
    expect(t.binding.hasScheduledFrame, isFalse);
    // No animations: the new one is there at once.
    Widget plain(int id) => host(
      SizedBox(
        height: 100,
        child: UsageCrossFade(id: id, child: Text('picture $id')),
      ),
      still: true,
    );
    await t.pumpWidget(const SizedBox());
    await t.pumpWidget(plain(3));
    await t.pumpWidget(plain(4));
    await t.pump();
    expect(find.text('picture 3'), findsNothing);
    expect(find.text('picture 4'), findsOneWidget);
  });

  test('a chart\'s scale: a few minutes are not drawn against a quarter of an hour', () {
    const minute = 60000;
    expect(usageScale(40000), (minute, minute));
    expect(usageScale(3 * minute), (3 * minute, minute));
    expect(usageScale(4 * minute), (4 * minute, 2 * minute));
    expect(usageScale(6 * minute), (6 * minute, 2 * minute));
    // From there on as before.
    expect(usageScale(7 * minute), (10 * minute, 5 * minute));
    expect(usageScale(42 * minute), (45 * minute, 15 * minute));
    expect(usageScale(5 * 60 * minute), (6 * 60 * minute, 2 * 60 * minute));
    expect(usageScale(0), (60 * minute, 30 * minute));
  });
}
