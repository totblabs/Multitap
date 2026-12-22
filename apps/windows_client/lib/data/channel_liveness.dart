import 'dart:io';

/// How a side channel that moves data in bulk (shared folders, USB devices)
/// notices a line that died without a word.
///
/// A line can die with nothing said: a router that lost its table, a gateway
/// that dropped one connection. The broker notices within two of its
/// heartbeats and ends the pair, but its close never arrives here, so the
/// socket stayed open for good: the folders and devices were shown as
/// connected while the desktop had lost them, and nothing dialled again,
/// because only a channel that ended is dialled again (channel_redial.dart).
///
/// The rule is the broker's own (relay.mjs, checkHeartbeat): whatever arrives
/// proves the line, so the question is asked only after [silence] without
/// anything, and the channel ends after as long again without an answer or
/// anything else. A plain `pingInterval` counts answers only: on these two
/// channels an answer can wait behind megabytes of file or device data, and a
/// slow line that works would be ended in the middle of a copy.
class ChannelLiveness {
  ChannelLiveness(this.socket, {this.silence = const Duration(seconds: 10)}) {
    socket.pingInterval = silence;
  }

  final WebSocket socket;

  /// How long nothing may arrive before the line is asked, and again before
  /// it is taken for dead.
  final Duration silence;
  final _sinceStart = Stopwatch()..start();

  /// Something arrived on [socket].
  void heard() {
    // Setting the interval starts the wait over, at the cost of a timer: a
    // few times per [silence] is exact enough (the question then goes out
    // after three quarters of it at the earliest).
    if (_sinceStart.elapsed * 4 < silence) return;
    _sinceStart.reset();
    socket.pingInterval = silence;
  }
}
