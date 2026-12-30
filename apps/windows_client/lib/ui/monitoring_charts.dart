import 'dart:math' as math;

import 'package:flutter/material.dart';

import 'app_theme.dart';

/// The pictures of 모니터링 (monitoring_window.dart): how many were connected
/// at once over a day, connected time day by day, by hour of the week and
/// on a calendar, a small line of a row's days, and a day as a line per
/// person.
///
/// One rule for all of them: a mark says how much, a text says what. The
/// marks are thin, stand on one baseline, and answer the pointer (or a
/// finger) with their value; every value is also in a list of the window, so
/// nothing is told by a tooltip alone.

/// The fills of the charts. Each pair was checked against the window's two
/// surfaces (the tile and its well) for a lightness that sits in the band of
/// the surface, 3:1 against it, and for telling the three apart with a
/// colour-vision deficiency (worst pair ΔE 10.5 light, 10.9 dark): the
/// palette's own blue, amber and green are tones for text and icons and are
/// too light for a fill on the dark surface.
class UsageChartColors {
  const UsageChartColors(this.p);
  final AppPalette p;

  /// Connected time: the one series of every chart.
  Color get series =>
      p.dark ? const Color(0xFF4A98EA) : const Color(0xFF286CB2);

  /// The one row that is looked at, over everyone's.
  Color get accent =>
      p.dark ? const Color(0xFFD28E05) : const Color(0xFFC47A00);

  /// Running now.
  Color get live => p.dark ? const Color(0xFF2DB683) : const Color(0xFF147652);

  /// A hairline one step off the surface, and the line a chart stands on.
  Color get grid => p.tileLine;
  Color get baseline =>
      p.dark ? const Color(0xFF3A434A) : const Color(0xFFC3CBD1);

  /// From nothing (the surface's own quiet step) to the most: one hue.
  Color heat(double share, Color surface) => share <= 0
      ? p.quiet
      : Color.alphaBlend(
          series.withValues(alpha: .16 + .84 * share.clamp(0.0, 1.0)),
          surface,
        );
}

TextStyle _tabular(TextStyle style) =>
    style.copyWith(fontFeatures: const [FontFeature.tabularFigures()]);

/// What a mark says under the pointer.
class UsageTipBubble extends StatelessWidget {
  const UsageTipBubble(this.text, {super.key});
  final String text;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context);
    return IgnorePointer(
      child: Container(
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 5),
        decoration: BoxDecoration(
          color: p.toast,
          borderRadius: BorderRadius.circular(7),
          border: Border.all(color: AppPalette.toastEdge),
        ),
        child: Text(
          text,
          maxLines: 1,
          softWrap: false,
          style: _tabular(
            uiText(
              size: 12,
              weight: FontWeight.w600,
              color: AppPalette.toastInk,
            ),
          ),
        ),
      ),
    );
  }
}

/// A painted chart that answers the pointer: [hit] says which mark is under
/// it, [paint] draws that mark lifted, and [tip] is what the mark says, in a
/// bubble at [anchor]. A finger does the same by touching a mark, and takes
/// it back by touching it again. The marks grow from the baseline once, when
/// the chart first shows.
class UsagePlot extends StatefulWidget {
  const UsagePlot({
    super.key,
    required this.height,
    required this.paint,
    required this.hit,
    required this.tip,
    required this.anchor,
    this.label,
  });
  final double height;
  final CustomPainter Function(int? hovered, double grown) paint;
  final int? Function(Offset at, Size size) hit;
  final String? Function(int index) tip;
  final Offset Function(int index, Size size) anchor;

  /// What a screen reader says for the whole chart.
  final String? label;

  @override
  State<UsagePlot> createState() => _UsagePlotState();
}

class _UsagePlotState extends State<UsagePlot>
    with SingleTickerProviderStateMixin {
  late final _grow = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 420),
  );
  int? _hover;
  bool _started = false;

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    if (_started) return;
    _started = true;
    if (MediaQuery.disableAnimationsOf(context)) {
      _grow.value = 1;
    } else {
      _grow.forward();
    }
  }

  @override
  void dispose() {
    _grow.dispose();
    super.dispose();
  }

  void _set(int? value) {
    if (value != _hover && mounted) setState(() => _hover = value);
  }

  @override
  Widget build(BuildContext context) => Semantics(
    container: true,
    label: widget.label,
    child: ExcludeSemantics(
      child: SizedBox(
        height: widget.height,
        child: LayoutBuilder(
          builder: (context, box) {
            final size = Size(box.maxWidth, widget.height);
            final hovered = _hover;
            final tip = hovered == null ? null : widget.tip(hovered);
            final at = hovered == null || tip == null
                ? null
                : widget.anchor(hovered, size);
            return MouseRegion(
              onHover: (event) => _set(widget.hit(event.localPosition, size)),
              onExit: (_) => _set(null),
              child: GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTapDown: (details) {
                  final index = widget.hit(details.localPosition, size);
                  _set(index == _hover ? null : index);
                },
                child: Stack(
                  clipBehavior: Clip.none,
                  children: [
                    Positioned.fill(
                      child: AnimatedBuilder(
                        animation: _grow,
                        builder: (context, _) => CustomPaint(
                          painter: widget.paint(
                            hovered,
                            Curves.easeOutCubic.transform(_grow.value),
                          ),
                        ),
                      ),
                    ),
                    if (at != null)
                      Positioned(
                        left: at.dx,
                        top: at.dy,
                        // Over the mark, and never past the chart's sides: at
                        // the left edge the bubble begins at the mark, at the
                        // right edge it ends there.
                        child: FractionalTranslation(
                          translation: Offset(
                            -(at.dx / math.max(1, size.width)).clamp(0.0, 1.0),
                            -1.25,
                          ),
                          child: UsageTipBubble(tip!),
                        ),
                      ),
                  ],
                ),
              ),
            );
          },
        ),
      ),
    ),
  );
}

void _text(
  Canvas canvas,
  String text,
  TextStyle style,
  Offset at, {
  TextScaler scaler = TextScaler.noScaling,
  double align = 0,
  double maxWidth = double.infinity,
}) {
  final painter = TextPainter(
    text: TextSpan(text: text, style: style),
    textDirection: TextDirection.ltr,
    textScaler: scaler,
    maxLines: 1,
  )..layout(maxWidth: maxWidth);
  painter.paint(canvas, Offset(at.dx - painter.width * align, at.dy));
  painter.dispose();
}

double _width(String text, TextStyle style, TextScaler scaler) {
  final painter = TextPainter(
    text: TextSpan(text: text, style: style),
    textDirection: TextDirection.ltr,
    textScaler: scaler,
    maxLines: 1,
  )..layout();
  final width = painter.width;
  painter.dispose();
  return width;
}

/// The top of a scale for [most] milliseconds and the step of its lines: a
/// round length (a quarter of an hour … days) with at most three lines.
(int, int) usageScale(int most) {
  const minute = 60000;
  // From a minute on: a day with a few minutes on it is not drawn against
  // a quarter of an hour.
  const steps = [
    1, 2, 5, 10, 15, 30, 60, 120, 180, 240, 360, 480, 720, 1440, 2880, 4320,
    7200, 14400, 28800, 43200,
  ];
  if (most <= 0) return (60 * minute, 30 * minute);
  for (final step in steps) {
    final lines = (most / (step * minute)).ceil();
    if (lines <= 3) return (lines * step * minute, step * minute);
  }
  final step = steps.last * minute;
  return ((most / step).ceil() * step, ((most / step).ceil() / 3).ceil() * step);
}

/// Columns on one baseline: connected time of each day (or hour), with at
/// most three quiet lines that name the scale. With [over], a part of each
/// column is the one row that is looked at (the rest steps back). Every
/// column has its place drawn, so a period with little in it still reads as
/// a row of days; the tallest says its length ([value]), and a period with
/// nothing says so ([empty]).
class UsageBars extends StatelessWidget {
  const UsageBars({
    super.key,
    required this.values,
    required this.labels,
    required this.tip,
    required this.scale,
    this.over,
    this.height = 132,
    this.label,
    this.value,
    this.empty,
  });

  /// The tallest column's length in words ("2시간 10분"), over it.
  final String Function(int ms)? value;

  /// What stands in the chart when no column holds anything.
  final String? empty;

  /// Milliseconds per column.
  final List<int> values;

  /// The part of each column that is the chosen row's.
  final List<int>? over;

  /// What stands under a column; null for none. One that would run into the
  /// one before it is left out.
  final List<String?> labels;
  final String Function(int index) tip;

  /// A length on the scale ("8시간").
  final String Function(int ms) scale;
  final double height;
  final String? label;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context);
    final scaler = MediaQuery.textScalerOf(context);
    _BarsPainter painter(int? hovered, double grown) => _BarsPainter(
      values: values,
      over: over,
      labels: labels,
      scale: scale,
      value: value,
      empty: empty,
      colors: UsageChartColors(p),
      p: p,
      scaler: scaler,
      hovered: hovered,
      grown: grown,
    );
    return UsagePlot(
      height: height + scaler.scale(11) + 8,
      label: label,
      paint: painter,
      hit: (at, size) => painter(null, 1).hit(at, size),
      tip: tip,
      anchor: (index, size) => painter(null, 1).anchor(index, size),
    );
  }
}

class _BarsPainter extends CustomPainter {
  _BarsPainter({
    required this.values,
    required this.over,
    required this.labels,
    required this.scale,
    required this.value,
    required this.empty,
    required this.colors,
    required this.p,
    required this.scaler,
    required this.hovered,
    required this.grown,
  });
  final List<int> values;
  final List<int>? over;
  final List<String?> labels;
  final String Function(int ms) scale;
  final String Function(int ms)? value;
  final String? empty;
  final UsageChartColors colors;
  final AppPalette p;
  final TextScaler scaler;
  final int? hovered;
  final double grown;

  TextStyle get _axis => _tabular(uiText(size: 11, color: p.faintText));

  (int, int) get _top => usageScale(values.fold<int>(0, math.max));

  /// The room of the columns: right of the scale's names, over the names of
  /// the columns.
  Rect _plot(Size size) {
    final (top, step) = _top;
    var gutter = 0.0;
    for (var at = step; at <= top; at += step) {
      gutter = math.max(gutter, _width(scale(at), _axis, scaler));
    }
    return Rect.fromLTRB(
      gutter + 8,
      // Room for the tallest column's words over it.
      value == null ? 6 : scaler.scale(11) + 10,
      size.width,
      size.height - scaler.scale(11) - 8,
    );
  }

  int? hit(Offset at, Size size) {
    final plot = _plot(size);
    if (values.isEmpty || at.dx < plot.left || at.dx >= plot.right) return null;
    return ((at.dx - plot.left) / plot.width * values.length)
        .floor()
        .clamp(0, values.length - 1);
  }

  Offset anchor(int index, Size size) {
    final plot = _plot(size);
    final (top, _) = _top;
    final slot = plot.width / math.max(1, values.length);
    final value = index < values.length ? values[index] : 0;
    return Offset(
      plot.left + slot * (index + .5),
      plot.bottom - plot.height * value / top,
    );
  }

  @override
  void paint(Canvas canvas, Size size) {
    final plot = _plot(size);
    final (top, step) = _top;
    final line = Paint()
      ..color = colors.grid
      ..strokeWidth = 1;
    for (var at = step; at <= top; at += step) {
      final y = plot.bottom - plot.height * at / top;
      canvas.drawLine(Offset(plot.left, y), Offset(plot.right, y), line);
      _text(
        canvas,
        scale(at),
        _axis,
        Offset(plot.left - 8, y - scaler.scale(11) * .7),
        scaler: scaler,
        align: 1,
      );
    }
    final count = values.length;
    if (count > 0) {
      final slot = plot.width / count;
      // Never the whole slot: the rest of it is air between the columns.
      final width = math.min(24.0, math.max(2.0, slot - 2));
      final radius = Radius.circular(math.min(4, width / 2));
      final chosen = over;
      if (hovered case final index? when index < count) {
        canvas.drawRect(
          Rect.fromLTWH(plot.left + slot * index, plot.top, slot, plot.height),
          Paint()..color = p.hover,
        );
      }
      // Each column's place, one step off the surface.
      final place = Paint()..color = p.quiet.withValues(alpha: p.dark ? .5 : .6);
      for (var i = 0; i < count; i++) {
        canvas.drawRRect(
          RRect.fromRectAndCorners(
            Rect.fromLTWH(
              plot.left + slot * i + (slot - width) / 2,
              plot.top,
              width,
              plot.height,
            ),
            topLeft: radius,
            topRight: radius,
          ),
          place,
        );
      }
      for (var i = 0; i < count; i++) {
        final left = plot.left + slot * i + (slot - width) / 2;
        void column(int value, Color color) {
          if (value <= 0) return;
          final tall = math.max(2.0, plot.height * value / top * grown);
          canvas.drawRRect(
            RRect.fromRectAndCorners(
              Rect.fromLTWH(left, plot.bottom - tall, width, tall),
              topLeft: radius,
              topRight: radius,
            ),
            Paint()..color = color,
          );
        }

        column(
          values[i],
          chosen == null || i == hovered
              ? colors.series
              : colors.series.withValues(alpha: .34),
        );
        if (chosen != null && i < chosen.length) {
          column(math.min(chosen[i], values[i]), colors.accent);
        }
      }
      // The tallest column says its length (the pointer's bubble says any
      // column's, and stands where these words would).
      final most = values.fold<int>(0, math.max);
      if (value case final words? when most > 0 && hovered == null) {
        final at = values.indexOf(most);
        final style = _tabular(
          uiText(
            size: 11,
            weight: FontWeight.w600,
            color: p.ink2.withValues(alpha: grown.clamp(0.0, 1.0)),
          ),
        );
        final text = words(most);
        final wide = _width(text, style, scaler);
        final tall = math.max(2.0, plot.height * most / top * grown);
        _text(
          canvas,
          text,
          style,
          Offset(
            (plot.left + slot * (at + .5) - wide / 2)
                .clamp(plot.left, math.max(plot.left, plot.right - wide))
                .toDouble(),
            plot.bottom - tall - scaler.scale(11) - 6,
          ),
          scaler: scaler,
        );
      } else if (empty case final text? when most <= 0) {
        // Across the middle of the plot, between the foot and the line
        // above it (an empty scale has its one line half way up, which
        // would go through the words), and cut with "…" where it is longer.
        final painter = TextPainter(
          text: TextSpan(
            text: text,
            style: uiText(size: 12, color: p.faintText),
          ),
          textDirection: TextDirection.ltr,
          textScaler: scaler,
          maxLines: 1,
          ellipsis: '…',
        )..layout(maxWidth: math.max(0, plot.width));
        painter.paint(
          canvas,
          Offset(
            plot.center.dx - painter.width / 2,
            plot.bottom - plot.height / 4 - painter.height / 2,
          ),
        );
        painter.dispose();
      }
      var free = double.negativeInfinity;
      for (var i = 0; i < count && i < labels.length; i++) {
        final text = labels[i];
        if (text == null) continue;
        final wide = _width(text, _axis, scaler);
        final center = plot.left + slot * (i + .5);
        final left = (center - wide / 2)
            .clamp(plot.left, math.max(plot.left, plot.right - wide))
            .toDouble();
        if (left < free) continue;
        _text(canvas, text, _axis, Offset(left, plot.bottom + 6), scaler: scaler);
        free = left + wide + 6;
      }
    }
    canvas.drawLine(
      Offset(plot.left, plot.bottom),
      Offset(plot.right, plot.bottom),
      Paint()
        ..color = colors.baseline
        ..strokeWidth = 1,
    );
  }

  @override
  bool shouldRepaint(_BarsPainter old) =>
      old.values != values ||
      old.over != over ||
      old.empty != empty ||
      old.hovered != hovered ||
      old.grown != grown ||
      old.p.dark != p.dark ||
      old.scaler != scaler;
}

/// 요일 × 시간: a week of 24 hours, each hour as dark as the connected time
/// that fell into it.
class UsageHeatmap extends StatelessWidget {
  const UsageHeatmap({
    super.key,
    required this.hours,
    required this.weekdays,
    required this.tip,
    required this.surface,
    this.label,
  });

  /// 168 values, Monday 00:00 first.
  final List<int> hours;

  /// The seven names, Monday first.
  final List<String> weekdays;
  final String Function(int weekday, int hour, int ms) tip;
  final Color surface;
  final String? label;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context);
    final scaler = MediaQuery.textScalerOf(context);
    _HeatPainter painter(int? hovered, double grown) => _HeatPainter(
      hours: hours,
      weekdays: weekdays,
      colors: UsageChartColors(p),
      p: p,
      scaler: scaler,
      surface: surface,
      hovered: hovered,
      grown: grown,
    );
    return LayoutBuilder(
      builder: (context, box) => UsagePlot(
        height: painter(null, 1).height(box.maxWidth),
        label: label,
        paint: painter,
        hit: (at, size) => painter(null, 1).hit(at, size),
        tip: (index) => tip(index ~/ 24, index % 24, hours[index]),
        anchor: (index, size) => painter(null, 1).anchor(index, size),
      ),
    );
  }
}

class _HeatPainter extends CustomPainter {
  _HeatPainter({
    required this.hours,
    required this.weekdays,
    required this.colors,
    required this.p,
    required this.scaler,
    required this.surface,
    required this.hovered,
    required this.grown,
  });
  final List<int> hours;
  final List<String> weekdays;
  final UsageChartColors colors;
  final AppPalette p;
  final TextScaler scaler;
  final Color surface;
  final int? hovered;
  final double grown;

  static const _gap = 2.0;
  TextStyle get _axis => _tabular(uiText(size: 11, color: p.faintText));
  double get _gutter =>
      weekdays.fold<double>(0, (m, d) => math.max(m, _width(d, _axis, scaler))) +
      8;

  /// A cell is as wide as the room gives and at most as tall as it is wide.
  (double, double) _cell(double width) {
    final wide = math.max(4.0, (width - _gutter) / 24);
    return (wide, math.min(wide, 20).clamp(11, 20).toDouble());
  }

  double height(double width) =>
      _cell(width).$2 * 7 + scaler.scale(11) + 8;

  int? hit(Offset at, Size size) {
    final (wide, tall) = _cell(size.width);
    final column = ((at.dx - _gutter) / wide).floor();
    final row = (at.dy / tall).floor();
    if (column < 0 || column > 23 || row < 0 || row > 6) return null;
    return row * 24 + column;
  }

  Offset anchor(int index, Size size) {
    final (wide, tall) = _cell(size.width);
    return Offset(_gutter + wide * (index % 24 + .5), tall * (index ~/ 24));
  }

  @override
  void paint(Canvas canvas, Size size) {
    final (wide, tall) = _cell(size.width);
    final most = hours.fold<int>(0, math.max);
    final line = scaler.scale(11);
    for (var day = 0; day < 7; day++) {
      if (day < weekdays.length) {
        _text(
          canvas,
          weekdays[day],
          _axis,
          Offset(_gutter - 8, tall * day + (tall - _gap - line * 1.35) / 2),
          scaler: scaler,
          align: 1,
        );
      }
      for (var hour = 0; hour < 24; hour++) {
        final index = day * 24 + hour;
        final value = index < hours.length ? hours[index] : 0;
        final rect = RRect.fromRectAndRadius(
          Rect.fromLTWH(
            _gutter + wide * hour,
            tall * day,
            wide - _gap,
            tall - _gap,
          ),
          const Radius.circular(3),
        );
        canvas.drawRRect(
          rect,
          Paint()
            ..color = colors.heat(
              most <= 0 ? 0 : value / most * grown,
              surface,
            ),
        );
        if (index == hovered) {
          canvas.drawRRect(
            rect.inflate(1),
            Paint()
              ..style = PaintingStyle.stroke
              ..strokeWidth = 1.5
              ..color = p.ink,
          );
        }
      }
    }
    for (final hour in const [0, 6, 12, 18, 24]) {
      _text(
        canvas,
        '$hour',
        _axis,
        Offset(_gutter + wide * hour - (hour == 24 ? _gap : 0), tall * 7 + 4),
        scaler: scaler,
        align: hour == 0 ? 0 : (hour == 24 ? 1 : .5),
      );
    }
  }

  @override
  bool shouldRepaint(_HeatPainter old) =>
      old.hours != hours ||
      old.hovered != hovered ||
      old.grown != grown ||
      old.p.dark != p.dark ||
      old.scaler != scaler;
}

/// "적음 ▢▢▢▢ 많음" under a chart of shades.
class UsageHeatLegend extends StatelessWidget {
  const UsageHeatLegend({
    super.key,
    required this.less,
    required this.more,
    required this.surface,
  });
  final String less, more;
  final Color surface;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context), colors = UsageChartColors(p);
    final style = uiText(size: 11, color: p.faintText);
    return ExcludeSemantics(
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Text(less, style: style),
          const SizedBox(width: 6),
          for (final share in const [0.0, .25, .5, .75, 1.0])
            Container(
              width: 11,
              height: 11,
              margin: const EdgeInsets.only(right: 2),
              decoration: BoxDecoration(
                color: colors.heat(share, surface),
                borderRadius: BorderRadius.circular(3),
              ),
            ),
          const SizedBox(width: 4),
          Text(more, style: style),
        ],
      ),
    );
  }
}

/// A row's days on a calendar: weeks side by side, Monday on top, each day
/// as dark as its connected time. [values] begins on a Monday.
class UsageCalendar extends StatelessWidget {
  const UsageCalendar({
    super.key,
    required this.values,
    required this.tip,
    required this.month,
    required this.weekdays,
    required this.surface,
    this.label,
  });

  /// Milliseconds per day, the first one a Monday; the last one is today.
  final List<int> values;
  final String Function(int index) tip;

  /// The name of the month a day opens ("12월"), or null where none begins.
  final String? Function(int index) month;
  final List<String> weekdays;
  final Color surface;
  final String? label;

  static const _cell = 15.0;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context);
    final scaler = MediaQuery.textScalerOf(context);
    _CalendarPainter painter(int? hovered, double grown) => _CalendarPainter(
      values: values,
      month: month,
      weekdays: weekdays,
      colors: UsageChartColors(p),
      p: p,
      scaler: scaler,
      surface: surface,
      hovered: hovered,
      grown: grown,
    );
    final weeks = (values.length / 7).ceil();
    final sample = painter(null, 1);
    return Align(
      alignment: Alignment.centerLeft,
      child: SingleChildScrollView(
        scrollDirection: Axis.horizontal,
        // The newest weeks are the ones looked at first.
        reverse: true,
        child: SizedBox(
          width: sample.gutter + weeks * _cell,
          child: UsagePlot(
            height: scaler.scale(11) + 6 + 7 * _cell,
            label: label,
            paint: painter,
            hit: (at, size) => painter(null, 1).hit(at),
            tip: tip,
            anchor: (index, size) => painter(null, 1).anchor(index),
          ),
        ),
      ),
    );
  }
}

class _CalendarPainter extends CustomPainter {
  _CalendarPainter({
    required this.values,
    required this.month,
    required this.weekdays,
    required this.colors,
    required this.p,
    required this.scaler,
    required this.surface,
    required this.hovered,
    required this.grown,
  });
  final List<int> values;
  final String? Function(int index) month;
  final List<String> weekdays;
  final UsageChartColors colors;
  final AppPalette p;
  final TextScaler scaler;
  final Color surface;
  final int? hovered;
  final double grown;

  static const _cell = UsageCalendar._cell, _gap = 3.0;
  TextStyle get _axis => _tabular(uiText(size: 11, color: p.faintText));
  double get _top => scaler.scale(11) + 6;

  /// Monday, Wednesday and Friday are named.
  double get gutter {
    var wide = 0.0;
    for (final day in const [0, 2, 4]) {
      if (day < weekdays.length) {
        wide = math.max(wide, _width(weekdays[day], _axis, scaler));
      }
    }
    return wide + 8;
  }

  int? hit(Offset at) {
    final column = ((at.dx - gutter) / _cell).floor();
    final row = ((at.dy - _top) / _cell).floor();
    if (column < 0 || row < 0 || row > 6) return null;
    final index = column * 7 + row;
    return index < values.length ? index : null;
  }

  Offset anchor(int index) =>
      Offset(gutter + _cell * (index ~/ 7 + .5) - _gap / 2, _top + _cell * (index % 7));

  @override
  void paint(Canvas canvas, Size size) {
    final most = values.fold<int>(0, math.max);
    final line = scaler.scale(11);
    for (final day in const [0, 2, 4]) {
      if (day >= weekdays.length) continue;
      _text(
        canvas,
        weekdays[day],
        _axis,
        Offset(gutter - 8, _top + _cell * day + (_cell - _gap - line * 1.35) / 2),
        scaler: scaler,
        align: 1,
      );
    }
    var free = double.negativeInfinity;
    for (var i = 0; i < values.length; i++) {
      final left = gutter + _cell * (i ~/ 7);
      final rect = RRect.fromRectAndRadius(
        Rect.fromLTWH(left, _top + _cell * (i % 7), _cell - _gap, _cell - _gap),
        const Radius.circular(3),
      );
      canvas.drawRRect(
        rect,
        Paint()
          ..color = colors.heat(
            most <= 0 ? 0 : values[i] / most * grown,
            surface,
          ),
      );
      if (i == hovered) {
        canvas.drawRRect(
          rect.inflate(1),
          Paint()
            ..style = PaintingStyle.stroke
            ..strokeWidth = 1.5
            ..color = p.ink,
        );
      }
      final name = month(i);
      if (name != null && left >= free) {
        _text(canvas, name, _axis, Offset(left, 0), scaler: scaler);
        free = left + _width(name, _axis, scaler) + 6;
      }
    }
  }

  @override
  bool shouldRepaint(_CalendarPainter old) =>
      old.values != values ||
      old.hovered != hovered ||
      old.grown != grown ||
      old.p.dark != p.dark ||
      old.scaler != scaler;
}

/// A row's days as one small line, with a dot on the last of them. It says
/// the shape only; the row and what it opens hold the numbers.
class UsageSparkline extends StatelessWidget {
  const UsageSparkline({super.key, required this.values, this.size = const Size(72, 22)});
  final List<int> values;
  final Size size;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context);
    return ExcludeSemantics(
      child: CustomPaint(
        size: size,
        painter: _SparkPainter(values, UsageChartColors(p), p),
      ),
    );
  }
}

class _SparkPainter extends CustomPainter {
  _SparkPainter(this.values, this.colors, this.p);
  final List<int> values;
  final UsageChartColors colors;
  final AppPalette p;

  @override
  void paint(Canvas canvas, Size size) {
    if (values.length < 2) return;
    final most = values.fold<int>(0, math.max);
    const pad = 4.0;
    Offset point(int i) => Offset(
      pad + (size.width - pad * 2) * i / (values.length - 1),
      size.height -
          pad -
          (most <= 0 ? 0 : (size.height - pad * 2) * values[i] / most),
    );
    final path = Path()..moveTo(point(0).dx, point(0).dy);
    for (var i = 1; i < values.length; i++) {
      path.lineTo(point(i).dx, point(i).dy);
    }
    canvas.drawPath(
      path,
      Paint()
        ..style = PaintingStyle.stroke
        ..strokeWidth = 2
        ..strokeJoin = StrokeJoin.round
        ..strokeCap = StrokeCap.round
        ..color = most <= 0 ? p.disabled : colors.series,
    );
    if (most > 0) {
      final last = point(values.length - 1);
      canvas.drawCircle(last, 3, Paint()..color = colors.series);
    }
  }

  @override
  bool shouldRepaint(_SparkPainter old) =>
      old.values != values || old.p.dark != p.dark;
}

/// The hours along a day whose two ends are [start] and [end]: where this
/// device's clock shows a multiple of six hours, as (part of the day from 0
/// to 1, the hour). The day is the server's; its hours are worded as every
/// other time of the window is, by this device's clock, so a bar stands
/// under the hour its words say. A day of this device's own time zone gives
/// 0, 6, 12, 18 and 24.
List<(double, int)> usageDayHours(DateTime start, DateTime end) {
  final span = end.difference(start).inMicroseconds;
  if (span <= 0) return const [];
  final from = start.toLocal();
  var time = DateTime(from.year, from.month, from.day, from.hour - from.hour % 6);
  if (time.isBefore(from)) {
    time = DateTime(time.year, time.month, time.day, time.hour + 6);
  }
  final hours = <(double, int)>[];
  while (!time.isAfter(end) && hours.length < 8) {
    final at = time.difference(start).inMicroseconds / span;
    hours.add((at, time.hour == 0 && at >= 1 ? 24 : time.hour));
    time = DateTime(time.year, time.month, time.day, time.hour + 6);
  }
  return hours;
}

/// [usageDayHours] of a day in this device's own time zone.
const usagePlainDayHours = <(double, int)>[
  (0, 0),
  (.25, 6),
  (.5, 12),
  (.75, 18),
  (1, 24),
];

bool _sameHours(List<(double, int)> a, List<(double, int)> b) {
  if (identical(a, b)) return true;
  if (a.length != b.length) return false;
  for (var i = 0; i < a.length; i++) {
    if (a[i] != b[i]) return false;
  }
  return true;
}

/// How many were connected at once over a day: steps over the day's 24
/// hours, filled as far as the day has come, with a dot where it is now.
class UsageAtOnce extends StatelessWidget {
  const UsageAtOnce({
    super.key,
    required this.steps,
    required this.until,
    required this.tip,
    required this.surface,
    this.running = false,
    this.height = 64,
    this.axis = true,
    this.hours = usagePlainDayHours,
    this.label,
  });

  /// (part of the day from 0 to 1, how many from there on), by time.
  final List<(double, int)> steps;

  /// How far the day has come (0 to 1); nothing is drawn past it.
  final double until;

  /// What a moment says: the part of the day and how many.
  final String Function(double at, int count) tip;
  final Color surface;

  /// The day is today: the line ends in a dot.
  final bool running;
  final double height;

  /// The hours under the chart ([usageDayHours]).
  final bool axis;
  final List<(double, int)> hours;
  final String? label;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context);
    final scaler = MediaQuery.textScalerOf(context);
    _AtOncePainter painter(int? hovered, double grown) => _AtOncePainter(
      steps: steps,
      until: until,
      running: running,
      axis: axis,
      hours: hours,
      colors: UsageChartColors(p),
      p: p,
      scaler: scaler,
      surface: surface,
      hovered: hovered,
      grown: grown,
    );
    return UsagePlot(
      height: height + (axis ? scaler.scale(11) + 6 : 0),
      label: label,
      paint: painter,
      hit: (at, size) => painter(null, 1).hit(at, size),
      tip: (x) {
        final sample = painter(null, 1);
        return tip(sample.part(x), sample.count(sample.part(x)));
      },
      anchor: (x, size) => painter(null, 1).anchor(x, size),
    );
  }
}

class _AtOncePainter extends CustomPainter {
  _AtOncePainter({
    required this.steps,
    required this.until,
    required this.running,
    required this.axis,
    required this.hours,
    required this.colors,
    required this.p,
    required this.scaler,
    required this.surface,
    required this.hovered,
    required this.grown,
  });
  final List<(double, int)> steps;
  final double until;
  final bool running, axis;
  final List<(double, int)> hours;
  final UsageChartColors colors;
  final AppPalette p;
  final TextScaler scaler;
  final Color surface;

  /// The pointer's place in thousandths of the day.
  final int? hovered;
  final double grown;

  TextStyle get _axisStyle => _tabular(uiText(size: 11, color: p.faintText));
  int get _most => steps.fold<int>(0, (m, step) => math.max(m, step.$2));
  double get _gutter => axis ? _width('$_most', _axisStyle, scaler) + 8 : 0;

  Rect _plot(Size size) => Rect.fromLTRB(
    _gutter,
    6,
    size.width - (axis ? 6 : 0),
    size.height - (axis ? scaler.scale(11) + 6 : 0),
  );

  double part(int thousandths) => thousandths / 1000;

  int count(double at) {
    var value = 0;
    for (final (from, many) in steps) {
      if (from > at) break;
      value = many;
    }
    return value;
  }

  int? hit(Offset at, Size size) {
    final plot = _plot(size);
    if (at.dx < plot.left || at.dx > plot.right) return null;
    final where = (at.dx - plot.left) / plot.width;
    return where > until ? null : (where * 1000).round();
  }

  double _y(Rect plot, num value) =>
      plot.bottom - (plot.height - 4) * value / math.max(1, _most) * grown;

  Offset anchor(int thousandths, Size size) {
    final plot = _plot(size), at = part(thousandths);
    return Offset(plot.left + plot.width * at, _y(plot, count(at)));
  }

  @override
  void paint(Canvas canvas, Size size) {
    final plot = _plot(size), most = _most;
    final hair = Paint()
      ..color = colors.grid
      ..strokeWidth = 1;
    if (axis) {
      for (final (at, hour) in hours) {
        final x = plot.left + plot.width * at;
        if (at > 0 && at < 1) {
          canvas.drawLine(Offset(x, plot.top), Offset(x, plot.bottom), hair);
        }
        _text(
          canvas,
          '$hour',
          _axisStyle,
          Offset(x, plot.bottom + 5),
          scaler: scaler,
          // An hour at an end of the day stays inside the chart.
          align: at < .03 ? 0 : (at > .97 ? 1 : .5),
        );
      }
      if (most > 0) {
        final y = _y(plot, most);
        canvas.drawLine(Offset(plot.left, y), Offset(plot.right, y), hair);
        _text(
          canvas,
          '$most',
          _axisStyle,
          Offset(plot.left - 8, y - scaler.scale(11) * .7),
          scaler: scaler,
          align: 1,
        );
      }
    }
    canvas.drawLine(
      Offset(plot.left, plot.bottom),
      Offset(plot.right, plot.bottom),
      Paint()
        ..color = colors.baseline
        ..strokeWidth = 1,
    );
    if (steps.isEmpty || until <= 0) return;
    final line = Path(), area = Path();
    var last = Offset(plot.left, plot.bottom);
    area.moveTo(last.dx, last.dy);
    for (var i = 0; i < steps.length; i++) {
      final (from, many) = steps[i];
      if (from >= until) break;
      final x = plot.left + plot.width * from, y = _y(plot, many);
      if (i == 0) {
        line.moveTo(x, y);
      } else {
        line.lineTo(x, last.dy);
        line.lineTo(x, y);
      }
      area
        ..lineTo(x, last.dy)
        ..lineTo(x, y);
      last = Offset(x, y);
    }
    final end = Offset(plot.left + plot.width * until, last.dy);
    line.lineTo(end.dx, end.dy);
    area
      ..lineTo(end.dx, end.dy)
      ..lineTo(end.dx, plot.bottom)
      ..close();
    canvas.drawPath(area, Paint()..color = colors.series.withValues(alpha: .12));
    canvas.drawPath(
      line,
      Paint()
        ..style = PaintingStyle.stroke
        ..strokeWidth = 2
        ..strokeJoin = StrokeJoin.round
        ..strokeCap = StrokeCap.round
        ..color = colors.series,
    );
    if (hovered case final x?) {
      final at = anchor(x, size);
      canvas.drawLine(
        Offset(at.dx, plot.top),
        Offset(at.dx, plot.bottom),
        Paint()
          ..color = p.muted
          ..strokeWidth = 1,
      );
      canvas.drawCircle(at, 5, Paint()..color = surface);
      canvas.drawCircle(at, 3.5, Paint()..color = colors.series);
    }
    if (running) {
      canvas.drawCircle(end, 6, Paint()..color = surface);
      canvas.drawCircle(end, 4, Paint()..color = colors.series);
    }
  }

  @override
  bool shouldRepaint(_AtOncePainter old) =>
      old.steps != steps ||
      old.until != until ||
      old.hovered != hovered ||
      old.grown != grown ||
      old.p.dark != p.dark ||
      old.scaler != scaler;
}

/// A dot that beats once whenever [beat] changes: the window read the
/// server again, and what stands beside the dot is that fresh.
class UsageLiveDot extends StatefulWidget {
  const UsageLiveDot({super.key, required this.color, required this.beat, this.size = 7});
  final Color color;
  final int beat;
  final double size;

  @override
  State<UsageLiveDot> createState() => _UsageLiveDotState();
}

class _UsageLiveDotState extends State<UsageLiveDot>
    with SingleTickerProviderStateMixin {
  late final _ring = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 900),
    value: 1,
  );

  @override
  void didUpdateWidget(UsageLiveDot old) {
    super.didUpdateWidget(old);
    if (old.beat != widget.beat && !MediaQuery.disableAnimationsOf(context)) {
      _ring.forward(from: 0);
    }
  }

  @override
  void dispose() {
    _ring.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => ExcludeSemantics(
    child: SizedBox.square(
      dimension: widget.size + 8,
      child: AnimatedBuilder(
        animation: _ring,
        builder: (context, _) => CustomPaint(
          painter: _DotPainter(widget.color, widget.size / 2, _ring.value),
        ),
      ),
    ),
  );
}

class _DotPainter extends CustomPainter {
  _DotPainter(this.color, this.radius, this.ring);
  final Color color;
  final double radius, ring;

  @override
  void paint(Canvas canvas, Size size) {
    final center = size.center(Offset.zero);
    if (ring < 1) {
      canvas.drawCircle(
        center,
        radius + 4 * Curves.easeOut.transform(ring),
        Paint()..color = color.withValues(alpha: .45 * (1 - ring)),
      );
    }
    canvas.drawCircle(center, radius, Paint()..color = color);
  }

  @override
  bool shouldRepaint(_DotPainter old) =>
      old.ring != ring || old.color != color || old.radius != radius;
}

/// A number that runs to its new value instead of jumping there.
class UsageCountText extends StatelessWidget {
  const UsageCountText({
    super.key,
    required this.value,
    required this.format,
    required this.style,
    this.textKey,
  });

  /// The key of the text itself, for whoever looks for the words.
  final Key? textKey;

  /// Null: not known yet ("—").
  final int? value;
  final String Function(int value) format;
  final TextStyle style;

  @override
  Widget build(BuildContext context) {
    final value = this.value;
    if (value == null) {
      return Text('—', key: textKey, maxLines: 1, style: style);
    }
    if (MediaQuery.disableAnimationsOf(context)) {
      return Text(
        format(value),
        key: textKey,
        maxLines: 1,
        overflow: TextOverflow.ellipsis,
        style: style,
      );
    }
    return TweenAnimationBuilder<double>(
      tween: Tween(end: value.toDouble()),
      duration: const Duration(milliseconds: 320),
      curve: Curves.easeOutCubic,
      // A screen reader hears where the count ends, not every step to it.
      builder: (context, shown, _) => Text(
        format(shown.round()),
        key: textKey,
        semanticsLabel: format(value),
        maxLines: 1,
        overflow: TextOverflow.ellipsis,
        style: style,
      ),
    );
  }
}

/// One mark of a day's line: a connection (a bar) or a sign-in (the thin
/// line under the bars), from [from] to [to] as parts of the day.
@immutable
class UsageTimelineMark {
  const UsageTimelineMark({
    required this.id,
    required this.from,
    required this.to,
    required this.tip,
    this.name,
    this.live = false,
    this.bar = true,
  });

  /// Which mark it is, for the one that is chosen.
  final int id;
  final double from, to;

  /// What it says under the pointer, and to a screen reader.
  final String tip;

  /// What is written into a bar that is wide enough for it.
  final String? name;
  final bool live, bar;
}

/// What the marks of a day's lines are: a connection that goes on, one that
/// ended, and a sign-in.
class UsageTimelineLegend extends StatelessWidget {
  const UsageTimelineLegend({
    super.key,
    required this.live,
    required this.ended,
    required this.login,
  });
  final String live, ended, login;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context), colors = UsageChartColors(p);
    final style = uiText(size: 11.5, color: p.muted);
    Widget item(Color color, String text, {double height = 10}) => Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Container(
          width: 12,
          height: height,
          decoration: BoxDecoration(
            color: color,
            borderRadius: BorderRadius.circular(height > 4 ? 3 : 2),
          ),
        ),
        const SizedBox(width: 5),
        Text(text, maxLines: 1, style: style),
      ],
    );
    return Wrap(
      spacing: 12,
      runSpacing: 2,
      crossAxisAlignment: WrapCrossAlignment.center,
      children: [
        item(colors.live, live),
        item(colors.series, ended),
        item(p.disabled, login, height: 3),
      ],
    );
  }
}

/// One person's line of a day: their sign-ins as a thin line, and on it
/// their connections as bars over the 24 hours.
class UsageTimelineTrack extends StatelessWidget {
  const UsageTimelineTrack({
    super.key,
    required this.marks,
    required this.now,
    required this.selected,
    required this.onSelect,
    required this.surface,
    this.hours = usagePlainDayHours,
    this.height = 30,
  });
  final List<UsageTimelineMark> marks;

  /// The hours behind the line ([usageDayHours]).
  final List<(double, int)> hours;

  /// Where the day is now (0 to 1); null on a day that is over.
  final double? now;
  final int? selected;
  final ValueChanged<int> onSelect;
  final Color surface;
  final double height;

  static const _bar = 16.0;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context), colors = UsageChartColors(p);
    final scaler = MediaQuery.textScalerOf(context);
    // A name on a bar: dark on the bright fills of the dark theme, white on
    // the deep ones of the light theme.
    final style = uiText(
      size: 11,
      weight: FontWeight.w600,
      color: p.dark ? const Color(0xFF0B0E10) : Colors.white,
    );
    return SizedBox(
      height: height,
      child: LayoutBuilder(
        builder: (context, box) {
          final width = box.maxWidth;
          final top = (height - _bar) / 2;
          return Stack(
            clipBehavior: Clip.none,
            children: [
              Positioned.fill(
                child: CustomPaint(
                  painter: _TrackPainter(colors, now, hours),
                ),
              ),
              for (final mark in marks)
                if (!mark.bar)
                  Positioned(
                    left: width * mark.from,
                    width: math.max(2, width * (mark.to - mark.from)),
                    top: top + _bar + 2,
                    height: 3,
                    // The words are the mark's name for a screen reader (a
                    // tooltip alone is no name on Android).
                    child: Semantics(
                      container: true,
                      label: mark.tip,
                      child: Tooltip(
                        message: mark.tip,
                        excludeFromSemantics: true,
                        waitDuration: const Duration(milliseconds: 250),
                        child: DecoratedBox(
                          decoration: BoxDecoration(
                            color: p.disabled,
                            borderRadius: BorderRadius.circular(2),
                          ),
                        ),
                      ),
                    ),
                  ),
              for (final mark in marks)
                if (mark.bar)
                  Builder(
                    builder: (context) {
                      // Two bars that meet keep a sliver of the surface
                      // between them; a short one stays wide enough to hit.
                      final raw = width * (mark.to - mark.from);
                      final wide = math.max(4.0, raw - (raw > 6 ? 1 : 0));
                      final name = mark.name;
                      final fits =
                          name != null &&
                          _width(name, style, scaler) + 12 <= wide;
                      final chosen = mark.id == selected;
                      return Positioned(
                        left: math.min(width * mark.from, width - wide),
                        width: wide,
                        top: top,
                        height: _bar,
                        child: Semantics(
                          container: true,
                          button: true,
                          selected: chosen,
                          label: mark.tip,
                          child: Tooltip(
                          message: mark.tip,
                          excludeFromSemantics: true,
                          waitDuration: const Duration(milliseconds: 250),
                          child: GestureDetector(
                            behavior: HitTestBehavior.opaque,
                            onTap: () => onSelect(mark.id),
                            child: DecoratedBox(
                              position: DecorationPosition.foreground,
                              decoration: BoxDecoration(
                                borderRadius: BorderRadius.circular(4),
                                // A sliver of the surface around a bar: one
                                // that lies over another stands apart.
                                border: chosen
                                    ? Border.all(color: p.ink, width: 1.5)
                                    : wide >= 8
                                    ? Border.all(color: surface, width: 1)
                                    : null,
                              ),
                              child: DecoratedBox(
                                decoration: BoxDecoration(
                                  color: mark.live ? colors.live : colors.series,
                                  borderRadius: BorderRadius.circular(4),
                                ),
                                child: fits
                                    ? Padding(
                                        padding: const EdgeInsets.symmetric(
                                          horizontal: 6,
                                        ),
                                        child: Align(
                                          alignment: Alignment.centerLeft,
                                          child: ExcludeSemantics(
                                            child: Text(
                                              name,
                                              maxLines: 1,
                                              softWrap: false,
                                              style: style,
                                            ),
                                          ),
                                        ),
                                      )
                                    : const SizedBox.expand(),
                              ),
                            ),
                          ),
                          ),
                        ),
                      );
                    },
                  ),
            ],
          );
        },
      ),
    );
  }
}

class _TrackPainter extends CustomPainter {
  _TrackPainter(this.colors, this.now, this.hours);
  final UsageChartColors colors;
  final double? now;
  final List<(double, int)> hours;

  @override
  void paint(Canvas canvas, Size size) {
    final hair = Paint()
      ..color = colors.grid
      ..strokeWidth = 1;
    for (final (at, _) in hours) {
      final x = (size.width * at).clamp(.5, size.width - .5);
      canvas.drawLine(Offset(x, 0), Offset(x, size.height), hair);
    }
    if (now case final at?) {
      final x = size.width * at;
      canvas.drawLine(
        Offset(x, 0),
        Offset(x, size.height),
        Paint()
          ..color = colors.p.ink2
          ..strokeWidth = 1.5,
      );
    }
  }

  @override
  bool shouldRepaint(_TrackPainter old) =>
      old.now != now ||
      old.colors.p.dark != colors.p.dark ||
      !_sameHours(old.hours, hours);
}

/// The hours over the lines of a day ([usageDayHours]: 0, 6, 12, 18 and 24
/// in this device's own time zone), and where it is now.
class UsageTimelineAxis extends StatelessWidget {
  const UsageTimelineAxis({
    super.key,
    this.now,
    this.nowLabel,
    this.hours = usagePlainDayHours,
  });
  final double? now;
  final String? nowLabel;
  final List<(double, int)> hours;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context);
    final scaler = MediaQuery.textScalerOf(context);
    return ExcludeSemantics(
      child: SizedBox(
        height: scaler.scale(11) * 1.5 + 2,
        child: CustomPaint(
          painter: _AxisPainter(p, scaler, now, nowLabel, hours),
        ),
      ),
    );
  }
}

class _AxisPainter extends CustomPainter {
  _AxisPainter(this.p, this.scaler, this.now, this.nowLabel, this.hours);
  final AppPalette p;
  final TextScaler scaler;
  final double? now;
  final String? nowLabel;
  final List<(double, int)> hours;

  @override
  void paint(Canvas canvas, Size size) {
    final style = _tabular(uiText(size: 11, color: p.faintText));
    final strong = _tabular(
      uiText(size: 11, weight: FontWeight.w600, color: p.ink2),
    );
    final label = nowLabel, at = now;
    // "지금" where the day is; an hour that would run into it steps aside.
    (double, double)? taken;
    if (label != null && at != null) {
      final wide = _width(label, strong, scaler);
      final left = (size.width * at - wide / 2)
          .clamp(0.0, math.max(0.0, size.width - wide))
          .toDouble();
      taken = (left - 6, left + wide + 6);
      _text(canvas, label, strong, Offset(left, 0), scaler: scaler);
    }
    for (final (part, hour) in hours) {
      final text = '$hour', wide = _width(text, style, scaler);
      // In the middle of its place, and inside the axis at both ends.
      final left = (size.width * part - wide / 2)
          .clamp(0.0, math.max(0.0, size.width - wide))
          .toDouble();
      if (taken != null && left < taken.$2 && left + wide > taken.$1) continue;
      _text(canvas, text, style, Offset(left, 0), scaler: scaler);
    }
  }

  @override
  bool shouldRepaint(_AxisPainter old) =>
      old.now != now ||
      old.nowLabel != nowLabel ||
      old.p.dark != p.dark ||
      old.scaler != scaler ||
      !_sameHours(old.hours, hours);
}
