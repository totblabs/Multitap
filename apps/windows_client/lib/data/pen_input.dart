/// pen-input-v1 (docs/remote-session-protocol.md "Pen input"): what a pen
/// does (the Android app's S Pen), sent as
/// `{"type":"input","event":"pen","phase":...}` and injected by the Host as a
/// Windows pen. Windows then decides what a stroke means, as it does for a
/// pen on a PC and over Remote Desktop: a drag pans, a drag after a rest or
/// with the side button selects and drags, and ink follows pressure and tilt.
/// Only a connection whose broker granted the protocol (a Host that
/// advertised it) may send it; elsewhere the pen stays a mouse.
library;

import 'dart:math' as math;

const penInputProtocol = 'pen-input-v1';

/// `hover`: in range above the glass. `down`, `move`, `up`: a contact.
/// `out`: the pen left (a contact still down is lifted first). `cancel`: the
/// contact was not meant (a palm, a gesture of Android's): it ends without
/// counting as a tap, and the pen is taken away.
enum RemotePenPhase { hover, down, move, up, out, cancel }

/// One frame of the pen. [x] and [y] are 0..1 over the streamed picture (the
/// remote source rectangle, the same space as mouse input). [pressure] is
/// 0..1; [tiltX] and [tiltY] (both or neither) are degrees from upright,
/// -90..90, positive to the right and towards the user. [barrel] is the side
/// button, [eraser] the other end of the pen.
class RemotePenFrame {
  const RemotePenFrame({
    required this.phase,
    required this.x,
    required this.y,
    this.pressure,
    this.tiltX,
    this.tiltY,
    this.barrel = false,
    this.eraser = false,
  });
  final RemotePenPhase phase;
  final double x, y;
  final double? pressure, tiltX, tiltY;
  final bool barrel, eraser;

  bool get valid {
    bool unit(double value) => value.isFinite && value >= 0 && value <= 1;
    bool angle(double? value) =>
        value != null && value.isFinite && value >= -90 && value <= 90;
    return unit(x) &&
        unit(y) &&
        (pressure == null || unit(pressure!)) &&
        (tiltX == null) == (tiltY == null) &&
        (tiltX == null || (angle(tiltX) && angle(tiltY)));
  }

  Map<String, Object> toJson() => {
    'type': 'input',
    'event': 'pen',
    'phase': phase.name,
    'x': x,
    'y': y,
    'pressure': ?pressure,
    if (tiltX != null && tiltY != null) ...{'tiltX': tiltX!, 'tiltY': tiltY!},
    if (barrel) 'barrel': true,
    if (eraser) 'eraser': true,
  };
}

/// The pen-input-v1 message for [frame], or null when it is invalid (the
/// relay would end the session for it).
Map<String, dynamic>? penInputMessage(RemotePenFrame frame) =>
    frame.valid ? frame.toJson() : null;

const _penFields = {
  'type',
  'event',
  'phase',
  'x',
  'y',
  'pressure',
  'tiltX',
  'tiltY',
  'barrel',
  'eraser',
};

/// Whether [message] is exactly one pen frame as the relay accepts it: the
/// last check before it is sent.
bool validPenInputMessage(Map<String, dynamic> message) {
  bool number(Object? value, double low, double high) =>
      value is num && value.isFinite && value >= low && value <= high;
  if (message.keys.any((key) => !_penFields.contains(key)) ||
      message['type'] != 'input' ||
      message['event'] != 'pen' ||
      !RemotePenPhase.values.any((phase) => phase.name == message['phase']) ||
      !number(message['x'], 0, 1) ||
      !number(message['y'], 0, 1)) {
    return false;
  }
  if (message.containsKey('pressure') && !number(message['pressure'], 0, 1)) {
    return false;
  }
  final tilted = message.containsKey('tiltX');
  if (tilted != message.containsKey('tiltY') ||
      (tilted &&
          (!number(message['tiltX'], -90, 90) ||
              !number(message['tiltY'], -90, 90)))) {
    return false;
  }
  for (final key in const ['barrel', 'eraser']) {
    if (message.containsKey(key) && message[key] is! bool) return false;
  }
  return true;
}

/// The tilt of a pen as pen-input-v1 names it, from how Android and Flutter
/// name it: [tilt] is the angle from upright in radians (0 upright, pi/2 flat
/// on the glass) and [orientation] the direction the tip points to on the
/// glass (0 away from the user, pi/2 to the right, -pi/2 to the left). The
/// body leans the other way, which is what Windows asks for: positive x to
/// the right, positive y towards the user. Null for values no pen gives.
({double x, double y})? penTilt(double tilt, double orientation) {
  if (!tilt.isFinite ||
      !orientation.isFinite ||
      tilt < 0 ||
      tilt > math.pi / 2 + 1e-6) {
    return null;
  }
  final lean = math.sin(tilt), up = math.cos(tilt);
  double degrees(double radians) =>
      (radians * 180 / math.pi).clamp(-90.0, 90.0).toDouble();
  return (
    x: degrees(math.atan2(math.sin(-orientation) * lean, up)),
    y: degrees(math.atan2(math.cos(-orientation) * lean, up)),
  );
}
