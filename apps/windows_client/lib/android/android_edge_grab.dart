import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';

import '../data/edge_grab.dart';
import '../data/touch_input.dart' show touchInputMaxId;
import '../ui/session_menu.dart' show SessionChrome;
import 'android_touch.dart';

/// The touch contacts of a session that also takes hold of the lines beside a
/// finger (edge-grab-v1). Points and [askEdge]'s reach are shares of the
/// picture; the answer comes to [AndroidEdgeGrab.line].
abstract interface class AndroidEdgeContacts implements AndroidTouchContacts {
  bool get edges;
  void askEdge(int id, Offset point, Size reach);
  void takeEdge(int id);
}

/// What is drawn of the line beside the finger: the line itself, how far the
/// finger has taken it (shares of the picture), and whether it is held.
@immutable
class AndroidEdgeMark {
  const AndroidEdgeMark(
    this.line,
    this.finger, {
    this.moved = Offset.zero,
    this.held = false,
  });
  final RemoteEdgeLine line;
  final Offset finger, moved;
  final bool held;

  /// The line where it is now: across itself only, never out of the picture.
  Offset get at {
    final x = line.way == RemoteEdgeWay.level ? 0.0 : moved.dx;
    final y = line.way == RemoteEdgeWay.upright ? 0.0 : moved.dy;
    return Offset(
      (line.at.dx + x).clamp(0.0, 1.0),
      (line.at.dy + y).clamp(0.0, 1.0),
    );
  }
}

/// A finger in 터치 mode takes hold of the border of a window or of the line
/// between two panes without hitting its few pixels.
///
/// One finger that rests asks the desktop for a line near it. A line that is
/// there lights up, the sooner the nearer it is, and from then on it goes
/// along with every movement across it, slow or fast. A finger that sets out
/// sooner takes an upright line and a corner all the same; across a level one
/// that is a scroll. Everything else stays what it was: a tap, a swipe that
/// begins at once, one along the line, two fingers and a long press reach
/// Windows as touch.
class AndroidEdgeGrab {
  AndroidEdgeGrab({required this.view, this.onCue});

  final AndroidPictureView Function() view;
  final void Function(AndroidTouchCue cue, Offset? at)? onCue;

  /// What to draw (null: nothing).
  final mark = ValueNotifier<AndroidEdgeMark?>(null);

  /// One millimetre in Android's measure.
  static const millimetre = 160 / 25.4;

  /// How far from the finger a line may be: an upright one 3 mm, a level one
  /// 2 mm (fingers scroll up and down, across level lines).
  static const reach = 3 * millimetre, levelReach = 2 * millimetre;

  /// Less is a finger that rests; more is one that moves.
  static const still = millimetre, begun = 1.2 * millimetre;

  /// By then the way it goes is clear, also where it began aslant. A tap does
  /// not wander that far, so a line that is not lit yet is not taken sooner.
  static const clear = 2 * millimetre;

  /// A movement is kept from the desktop for no longer than this while its
  /// answer is on the way.
  static const kept = 3 * millimetre;

  /// Within 35 degrees of a direction a movement goes that way.
  static final _slant = math.tan(35 * math.pi / 180);

  static const _step = Duration(milliseconds: 10);

  /// Steps since the finger came down: when the desktop is asked, until when
  /// its answer is waited for (it looks for 0.3 s at the most), and when a
  /// finger that still has not moved is a long press and nothing else.
  static const _askAfter = 4, _answerBy = 40, _giveUp = 120;

  /// The steps after which a line that far away lights up. A level one takes
  /// its time.
  static int lightAfter(RemoteEdgeWay way, double distance) {
    final mm = distance / millimetre;
    return (way == RemoteEdgeWay.level ? 20 + 4 * mm : 8 + 6 * mm).ceil();
  }

  AndroidEdgeContacts? _sink;
  _Grab _state = _Grab.off;
  int? _pointer;
  Timer? _timer;
  Offset _start = Offset.zero, _at = Offset.zero;

  /// Where the finger was when the desktop was asked (a held line keeps its
  /// distance from there, on the Host too), and when the line lit up.
  Offset _asked = Offset.zero, _lit = Offset.zero;
  RemoteEdgeLine? _line;
  int _lightAt = 0;

  /// The finger has moved, and the desktop was not told.
  bool _owed = false;

  /// The finger holds a line: its touch is the desktop's mouse now.
  bool get taken => _state == _Grab.taken;
  bool follows(int pointer) => _state != _Grab.off && pointer == _pointer;

  /// The only finger came down on the desktop.
  void down(int pointer, Offset position, AndroidEdgeContacts sink) {
    _stop();
    _sink = sink;
    _pointer = pointer;
    _start = _at = position;
    _state = _Grab.waiting;
    _timer = Timer.periodic(_step, _tick);
  }

  void _tick(Timer timer) {
    if (!identical(timer, _timer)) return;
    if (_state == _Grab.waiting && timer.tick >= _askAfter) {
      final v = view(), point = v.normalize(_at);
      if (point == null || v.rect.isEmpty || (_at - _start).distance >= still) {
        return _stop();
      }
      _asked = _at;
      _state = _Grab.asked;
      _sink!.askEdge(
        _pointer!,
        point,
        Size(reach / v.rect.width, levelReach / v.rect.height),
      );
    } else if (_state == _Grab.near && timer.tick >= _lightAt) {
      _state = _Grab.lit;
      // One that has just set out goes on from where it rested.
      _lit = (_at - _asked).distance < begun ? _at : _asked;
      _show();
      onCue?.call(AndroidTouchCue.edge, null);
    } else if (timer.tick >= _giveUp) {
      _stop();
    }
  }

  /// The desktop's answer.
  void line(RemoteEdgeLine line) {
    if (_state != _Grab.asked || line.id != _pointer! & touchInputMaxId) return;
    final away = view().point(line.at) - _asked;
    _line = line;
    _lightAt = lightAfter(line.way, switch (line.way) {
      RemoteEdgeWay.upright => away.dx.abs(),
      RemoteEdgeWay.level => away.dy.abs(),
      RemoteEdgeWay.corner => away.distance,
    });
    _state = _Grab.near;
    if (!_owed) return;
    // The finger has set out already, and the desktop has not heard of it.
    final pointer = _pointer!, sink = _sink!;
    if (_decided()) {
      sink.contact(
        pointer,
        view().normalizeClamped(_at),
        AndroidContactPhase.move,
      );
    }
  }

  /// The finger moved. True: that is not for the desktop (yet).
  bool move(Offset position) {
    _at = position;
    switch (_state) {
      case _Grab.off:
        return false;
      case _Grab.waiting:
        if ((position - _start).distance > begun) _stop();
        return false;
      // The Host looks, and names a line, for a finger that stays in its
      // place: it hears nothing more of this one before it is clear what it
      // does.
      case _Grab.asked || _Grab.near || _Grab.lit:
        _owed = true;
        return !_decided();
      case _Grab.taken:
        _show();
        return false;
    }
  }

  /// Whether it is clear by now what the finger does; then that is done.
  bool _decided() {
    final takes = _takes();
    if (takes == null) return false;
    if (takes) {
      _state = _Grab.taken;
      _owed = false;
      _timer?.cancel();
      _sink!.takeEdge(_pointer!);
      _show();
      onCue?.call(AndroidTouchCue.edgeTake, null);
    } else {
      final lit = _state == _Grab.lit;
      _stop();
      if (lit) onCue?.call(AndroidTouchCue.edgePass, null);
    }
    return true;
  }

  /// Whether the finger takes the line (true) or does something else (false).
  /// Null: that is not clear yet.
  bool? _takes() {
    final lit = _state == _Grab.lit, way = _line?.way;
    final moved = _at - (lit ? _lit : _asked), far = moved.distance;
    if (far < begun) return null;
    if (lit && way == RemoteEdgeWay.corner) return true;
    // People scroll up and down: a level line is theirs only once it is lit.
    if (!lit && way == RemoteEdgeWay.level) return false;
    final x = moved.dx.abs(), y = moved.dy.abs();
    final (across, along) = way == RemoteEdgeWay.level ? (y, x) : (x, y);
    if (across <= along * _slant) return false;
    if (way == null) {
      return far < kept && _timer!.tick < _answerBy ? null : false;
    }
    if (far < clear && (!lit || along > across * _slant)) return null;
    return way == RemoteEdgeWay.corner || across >= along;
  }

  void _show() {
    final v = view(), size = v.rect.size;
    if (size.isEmpty) return;
    final moved = taken ? _at - _asked : Offset.zero;
    mark.value = AndroidEdgeMark(
      _line!,
      v.normalizeClamped(_at),
      moved: Offset(moved.dx / size.width, moved.dy / size.height),
      held: taken,
    );
  }

  /// Another finger came, or this one went: whether the desktop still has to
  /// hear where the finger is.
  bool end() {
    final held = taken, owed = _owed;
    _stop();
    if (held) onCue?.call(AndroidTouchCue.edgeEnd, null);
    return owed;
  }

  void _stop() {
    _timer?.cancel();
    _timer = null;
    _state = _Grab.off;
    _pointer = null;
    _sink = null;
    _line = null;
    _owed = false;
    mark.value = null;
  }

  void dispose() {
    _stop();
    mark.dispose();
  }
}

enum _Grab { off, waiting, asked, near, lit, taken }

/// Draws the lit line over the picture, with a grip beside the finger that
/// says which way it goes: the finger itself hides the place it is at.
class AndroidEdgeLight extends StatefulWidget {
  const AndroidEdgeLight({super.key, required this.mark, required this.view});
  final ValueListenable<AndroidEdgeMark?> mark;
  final AndroidPictureView? Function() view;

  @override
  State<AndroidEdgeLight> createState() => _AndroidEdgeLightState();
}

class _AndroidEdgeLightState extends State<AndroidEdgeLight> {
  AndroidEdgeMark? _last;

  @override
  Widget build(BuildContext context) => IgnorePointer(
    child: ValueListenableBuilder(
      valueListenable: widget.mark,
      builder: (context, mark, _) {
        if (mark != null) _last = mark;
        final shown = _last;
        return AnimatedOpacity(
          opacity: mark == null ? 0 : 1,
          duration: const Duration(milliseconds: 90),
          onEnd: () {
            if (widget.mark.value == null) setState(() => _last = null);
          },
          child: shown == null
              ? const SizedBox.expand()
              : RepaintBoundary(
                  child: CustomPaint(
                    key: const Key('android-edge-light'),
                    size: Size.infinite,
                    painter: AndroidEdgePainter(
                      shown,
                      widget.view(),
                      SessionChrome.of(context).accent,
                    ),
                  ),
                ),
        );
      },
    ),
  );
}

class AndroidEdgePainter extends CustomPainter {
  const AndroidEdgePainter(this.mark, this.view, this.accent);
  final AndroidEdgeMark mark;
  final AndroidPictureView? view;
  final Color accent;

  /// How far from the finger the grip is, and how far it stays from the ends.
  static const _beside = 68.0, _margin = 26.0;

  @override
  void paint(Canvas canvas, Size size) {
    final v = view;
    if (v == null) return;
    final screen = Offset.zero & size, finger = v.point(mark.finger);
    final at = v.point(mark.at);
    final from = v.point(mark.line.from), to = v.point(mark.line.to);
    void line(Offset a, Offset b) {
      final width = mark.held ? 4.0 : 3.0;
      // A dark edge keeps it visible on a light and on a dark picture.
      canvas
        ..drawLine(
          a,
          b,
          Paint()
            ..strokeWidth = width + 2
            ..strokeCap = StrokeCap.round
            ..color = const Color(0x66000000),
        )
        ..drawLine(
          a,
          b,
          Paint()
            ..strokeWidth = width
            ..strokeCap = StrokeCap.round
            ..color = accent,
        );
    }

    // On the far side of the finger, where the hand does not hide it, if
    // there is room.
    double beside(double finger, double low, double high) {
      final first = finger - _beside;
      if (first >= low + _margin) return first;
      return math.min(finger + _beside, math.max(low, high - _margin));
    }

    canvas.save();
    canvas.clipRect(v.rect);
    switch (mark.line.way) {
      case RemoteEdgeWay.upright:
        line(Offset(at.dx, from.dy), Offset(at.dx, to.dy));
        canvas.restore();
        _grip(
          canvas,
          Offset(
            at.dx,
            beside(
              finger.dy,
              math.max(from.dy, screen.top),
              math.min(to.dy, screen.bottom),
            ),
          ),
          0,
        );
      case RemoteEdgeWay.level:
        line(Offset(from.dx, at.dy), Offset(to.dx, at.dy));
        canvas.restore();
        _grip(
          canvas,
          Offset(
            beside(
              finger.dx,
              math.max(from.dx, screen.left),
              math.min(to.dx, screen.right),
            ),
            at.dy,
          ),
          math.pi / 2,
        );
      case RemoteEdgeWay.corner:
        // The two edges that meet there, and the grip inside of the window.
        final right = mark.line.at.dx == mark.line.to.dx;
        final bottom = mark.line.at.dy == mark.line.to.dy;
        line(Offset(right ? from.dx : to.dx, at.dy), at);
        line(Offset(at.dx, bottom ? from.dy : to.dy), at);
        canvas.restore();
        _grip(
          canvas,
          at + Offset(right ? -48 : 48, bottom ? -48 : 48),
          right == bottom ? math.pi / 4 : -math.pi / 4,
        );
    }
  }

  /// Two arrow heads on a small plate, along [angle].
  void _grip(Canvas canvas, Offset at, double angle) {
    canvas
      ..save()
      ..translate(at.dx, at.dy)
      ..rotate(angle);
    final plate = RRect.fromRectAndRadius(
      Rect.fromCenter(center: Offset.zero, width: 46, height: 26),
      const Radius.circular(13),
    );
    canvas
      ..drawRRect(plate.inflate(1.5), Paint()..color = const Color(0x66000000))
      ..drawRRect(plate, Paint()..color = accent);
    for (final side in const [-1.0, 1.0]) {
      canvas.drawPath(
        Path()
          ..moveTo(side * 15, 0)
          ..lineTo(side * 7, -6)
          ..lineTo(side * 7, 6)
          ..close(),
        Paint()..color = const Color(0xFF1B1D21),
      );
    }
    canvas.restore();
  }

  @override
  bool shouldRepaint(AndroidEdgePainter old) =>
      old.mark != mark || old.view != view || old.accent != accent;
}
