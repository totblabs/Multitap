/// edge-grab-v1 (docs/remote-session-protocol.md "Edges by finger"): the line
/// between two panes and the border of a window, for a finger of
/// touch-input-v1. Windows takes a finger for the pixel in its middle, and
/// such a line is four or five pixels wide. While a finger rests, the client
/// asks the Host whether a line that can be dragged is near
/// ([edgeAskMessage]); the Host names it ([RemoteEdgeLine]) or says nothing.
/// When the finger moves across that line the client says so
/// ([edgeTakeMessage]): from then on the contact's own touch frames move the
/// line, `up` lets go of it and `cancel` puts it back. Both go out in the same
/// order as the touch frames. Only a connection whose broker granted the
/// protocol (with touch-input-v1) may send them.
library;

import 'dart:ui' show Offset, Size;

import 'touch_input.dart' show touchInputMaxId;

const edgeGrabProtocol = 'edge-grab-v1';

/// How a line stands. It is dragged across itself; the corner of a window any
/// way.
enum RemoteEdgeWay { upright, level, corner }

/// A line the Host named for the contact [id], in shares of the picture (the
/// space of touch frames).
class RemoteEdgeLine {
  const RemoteEdgeLine({
    required this.id,
    required this.at,
    required this.from,
    required this.to,
  });

  final int id;

  /// The place of it next to the finger; for a corner the corner itself.
  final Offset at;

  /// The upper (or left) and the lower (or right) end. For a corner the frame
  /// of the window.
  final Offset from, to;

  RemoteEdgeWay get way => from.dx == to.dx
      ? RemoteEdgeWay.upright
      : from.dy == to.dy
      ? RemoteEdgeWay.level
      : RemoteEdgeWay.corner;

  /// The Host's word as the relay hands it on. Null: not such a word.
  static RemoteEdgeLine? parse(Map<String, dynamic> message) {
    const places = ['x', 'y', 'left', 'top', 'right', 'bottom'];
    final id = message['id'];
    if (message.length != places.length + 2 ||
        message['type'] != 'edge.line' ||
        id is! int ||
        id < 0 ||
        id > touchInputMaxId) {
      return null;
    }
    final values = <double>[];
    for (final place in places) {
      final value = message[place];
      if (value is! num || !value.isFinite || value < 0 || value > 1) {
        return null;
      }
      values.add(value.toDouble());
    }
    final [x, y, left, top, right, bottom] = values;
    if (left > x || x > right || top > y || y > bottom) return null;
    if (left == right && top == bottom) return null;
    return RemoteEdgeLine(
      id: id,
      at: Offset(x, y),
      from: Offset(left, top),
      to: Offset(right, bottom),
    );
  }
}

/// The contact [id] rests at [point]: is there a line within [reach]? All in
/// shares of the picture. Null when that cannot be asked.
Map<String, dynamic>? edgeAskMessage(int id, Offset point, Size reach) {
  final message = <String, dynamic>{
    'type': 'input',
    'event': 'edge',
    'id': id,
    'x': point.dx,
    'y': point.dy,
    'w': reach.width > 1 ? 1.0 : reach.width,
    'h': reach.height > 1 ? 1.0 : reach.height,
  };
  return validEdgeInputMessage(message) ? message : null;
}

/// The contact [id] now drags the line the Host named for it.
Map<String, dynamic> edgeTakeMessage(int id) => {
  'type': 'input',
  'event': 'edgeTake',
  'id': id,
};

/// Whether [message] is exactly one of the two as the relay accepts them: the
/// last check before it is sent.
bool validEdgeInputMessage(Map<String, dynamic> message) {
  final id = message['id'];
  if (message['type'] != 'input' ||
      id is! int ||
      id < 0 ||
      id > touchInputMaxId) {
    return false;
  }
  if (message['event'] == 'edgeTake') return message.length == 3;
  bool share(Object? value, {bool some = false}) =>
      value is num &&
      value.isFinite &&
      value >= 0 &&
      value <= 1 &&
      !(some && value == 0);
  return message['event'] == 'edge' &&
      message.length == 7 &&
      share(message['x']) &&
      share(message['y']) &&
      share(message['w'], some: true) &&
      share(message['h'], some: true);
}
