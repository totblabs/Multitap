import 'package:flutter/material.dart';

/// How the parts of 모니터링 (monitoring_window.dart) come on screen ("아쉬운것
/// 다 해보삼", the owner, 2026-12-30): each part once, in a few hundred
/// milliseconds, and nothing that keeps moving by itself. A window that is
/// left open on a weak PC costs nothing between two answers of the server.
/// Where the system asks for no animations every part is simply there.

/// Comes in once: [child] fades in and rises [rise] pixels, [delay] after it
/// was first built. [play] is read when it is first built only: false shows
/// it at once (a part that was on screen before and is built anew, as a row
/// that was scrolled away and back).
class UsageEnter extends StatefulWidget {
  const UsageEnter({
    super.key,
    required this.child,
    this.play = true,
    this.delay = Duration.zero,
    this.rise = 10,
    this.duration = const Duration(milliseconds: 280),
  });
  final Widget child;
  final bool play;
  final Duration delay, duration;
  final double rise;

  /// The parts of one list follow each other this closely, and the list is
  /// all there after [most] of them.
  static Duration stagger(int order, {int step = 34, int most = 10}) =>
      Duration(milliseconds: step * order.clamp(0, most));

  @override
  State<UsageEnter> createState() => _UsageEnterState();
}

class _UsageEnterState extends State<UsageEnter>
    with SingleTickerProviderStateMixin {
  late final AnimationController _run = AnimationController(
    vsync: this,
    duration: widget.delay + widget.duration,
    value: widget.play ? 0 : 1,
  );
  late final CurvedAnimation _shown = CurvedAnimation(
    parent: _run,
    curve: Interval(
      widget.delay.inMicroseconds /
          (widget.delay + widget.duration).inMicroseconds.clamp(1, 1 << 40),
      1,
      curve: Curves.easeOutCubic,
    ),
  );
  bool _started = false;

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    if (_started) return;
    _started = true;
    if (!widget.play) return;
    if (MediaQuery.disableAnimationsOf(context)) {
      _run.value = 1;
    } else {
      _run.forward();
    }
  }

  @override
  void dispose() {
    _shown.dispose();
    _run.dispose();
    super.dispose();
  }

  // The part keeps what it holds (a chart that has grown, a field's text)
  // when what stands around it goes.
  final _part = GlobalKey();

  @override
  Widget build(BuildContext context) => AnimatedBuilder(
    animation: _shown,
    child: KeyedSubtree(key: _part, child: widget.child),
    builder: (context, child) {
      final shown = _shown.value;
      // All there: nothing stands between the part and the screen (no layer
      // of its own is kept for a part that no longer moves).
      if (shown >= 1) return child!;
      return Opacity(
        opacity: shown,
        child: Transform.translate(
          offset: Offset(0, widget.rise * (1 - shown)),
          child: child,
        ),
      );
    },
  );
}

/// Shows [child] from its left edge to its right, once, when first built:
/// a day's line is drawn as the day went.
class UsageSweep extends StatefulWidget {
  const UsageSweep({
    super.key,
    required this.child,
    this.play = true,
    this.delay = Duration.zero,
    this.duration = const Duration(milliseconds: 520),
  });
  final Widget child;
  final bool play;
  final Duration delay, duration;

  @override
  State<UsageSweep> createState() => _UsageSweepState();
}

class _UsageSweepState extends State<UsageSweep>
    with SingleTickerProviderStateMixin {
  late final AnimationController _run = AnimationController(
    vsync: this,
    duration: widget.delay + widget.duration,
    value: widget.play ? 0 : 1,
  );
  late final CurvedAnimation _shown = CurvedAnimation(
    parent: _run,
    curve: Interval(
      widget.delay.inMicroseconds /
          (widget.delay + widget.duration).inMicroseconds.clamp(1, 1 << 40),
      1,
      curve: Curves.easeOutCubic,
    ),
  );
  bool _started = false;

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    if (_started) return;
    _started = true;
    if (!widget.play) return;
    if (MediaQuery.disableAnimationsOf(context)) {
      _run.value = 1;
    } else {
      _run.forward();
    }
  }

  @override
  void dispose() {
    _shown.dispose();
    _run.dispose();
    super.dispose();
  }

  final _part = GlobalKey();

  @override
  Widget build(BuildContext context) => AnimatedBuilder(
    animation: _shown,
    child: KeyedSubtree(key: _part, child: widget.child),
    builder: (context, child) => _shown.value >= 1
        ? child!
        : ClipRect(clipper: _SweepClip(_shown.value), child: child),
  );
}

class _SweepClip extends CustomClipper<Rect> {
  const _SweepClip(this.part);
  final double part;

  // What a mark draws above or under its line (a tip, a ring) is not cut.
  @override
  Rect getClip(Size size) =>
      Rect.fromLTRB(-8, -40, size.width * part, size.height + 40);

  @override
  bool shouldReclip(_SweepClip old) => old.part != part;
}

/// A length from nothing to [share] of the room (0 to 1), as a bar: it grows
/// to its place when first built with [play], and moves to a new one.
class UsageShareBar extends StatelessWidget {
  const UsageShareBar({
    super.key,
    required this.share,
    required this.color,
    required this.track,
    this.height = 8,
    this.radius = 4,
    this.play = true,
    this.delay = Duration.zero,
  });
  final double share;
  final Color color, track;
  final double height, radius;
  final bool play;
  final Duration delay;

  @override
  Widget build(BuildContext context) {
    final still = MediaQuery.disableAnimationsOf(context);
    final end = share.clamp(0.0, 1.0);
    return ClipRRect(
      borderRadius: BorderRadius.circular(radius),
      child: SizedBox(
        height: height,
        child: Stack(
          fit: StackFit.expand,
          children: [
            ColoredBox(color: track),
            TweenAnimationBuilder<double>(
              tween: Tween(begin: play && !still ? 0 : end, end: end),
              duration: still
                  ? Duration.zero
                  : const Duration(milliseconds: 460) + delay,
              curve: Interval(
                delay.inMilliseconds / (460 + delay.inMilliseconds),
                1,
                curve: Curves.easeOutCubic,
              ),
              builder: (context, value, _) => FractionallySizedBox(
                alignment: Alignment.centerLeft,
                widthFactor: value.clamp(0.0, 1.0),
                child: ColoredBox(color: color),
              ),
            ),
          ],
        ),
      ),
    );
  }
}

/// One picture after another in the same place: the new one comes over the
/// old one instead of taking its place at once. [id] says which picture
/// [child] is.
class UsageCrossFade extends StatelessWidget {
  const UsageCrossFade({super.key, required this.id, required this.child});
  final Object id;
  final Widget child;

  @override
  Widget build(BuildContext context) => AnimatedSwitcher(
    duration: MediaQuery.disableAnimationsOf(context)
        ? Duration.zero
        : const Duration(milliseconds: 420),
    switchInCurve: Curves.easeOut,
    switchOutCurve: Curves.easeIn,
    layoutBuilder: (current, previous) => Stack(
      fit: StackFit.expand,
      children: [...previous, ?current],
    ),
    child: KeyedSubtree(key: ValueKey(id), child: child),
  );
}
