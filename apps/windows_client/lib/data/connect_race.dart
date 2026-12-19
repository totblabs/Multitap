import 'dart:async';
import 'dart:io';

/// connect-race-v1: a connection request that got lost does not hold up the
/// connection.
///
/// When the server's proxy restarts, or a phone changes its network, the
/// request that opens a connection can vanish without an answer. Windows,
/// Android and Linux send it again only after 1, 3 and 7 seconds, so a dial
/// that began a moment too early waited for seconds after the server was back,
/// and the mouse and keyboard with it. While an attempt has no answer yet, a
/// fresh one starts beside it; the first that is through is used and the
/// others are closed. A refusal is an answer: no further attempt starts after
/// one, and those still open decide.
///
/// An attempt ends where the connection stands (over TLS: with the server's
/// certificate checked), before any request is sent on it. A single-use token
/// is therefore never sent twice.
typedef OpenConnection = Future<ConnectionTask<Socket>> Function();

/// The waits before the second and every further attempt.
const connectRaceWaits = [
  Duration(milliseconds: 1000),
  Duration(milliseconds: 1000),
  Duration(milliseconds: 1500),
  Duration(milliseconds: 2000),
  Duration(milliseconds: 3000),
];

/// What a connection took: the attempts made and the time until one was
/// through.
typedef ConnectRaceResult = ({int attempts, Duration elapsed});

ConnectionTask<Socket> raceConnect(
  OpenConnection open, {
  List<Duration> waits = connectRaceWaits,
  void Function(ConnectRaceResult result)? onConnected,
}) {
  final race = _Race(open, waits, onConnected).._launch();
  return ConnectionTask.fromSocket(race._result.future, race._cancel);
}

class _Race {
  _Race(this._open, this._waits, this._onConnected);

  final OpenConnection _open;
  final List<Duration> _waits;
  final void Function(ConnectRaceResult)? _onConnected;
  final _result = Completer<Socket>();
  final _running = <ConnectionTask<Socket>>{};
  final _clock = Stopwatch()..start();
  Timer? _next;
  int _attempts = 0, _unanswered = 0;

  void _launch() {
    final wait = _attempts < _waits.length ? _waits[_attempts] : null;
    _attempts++;
    _unanswered++;
    _next = wait == null ? null : Timer(wait, _launch);
    unawaited(_attempt());
  }

  Future<void> _attempt() async {
    ConnectionTask<Socket>? task;
    try {
      task = await _open();
      _running.add(task);
      if (_result.isCompleted) task.cancel();
      final socket = await task.socket;
      _running.remove(task);
      _unanswered--;
      if (_result.isCompleted) {
        socket.destroy();
        return;
      }
      _settle();
      _onConnected?.call((attempts: _attempts, elapsed: _clock.elapsed));
      _result.complete(socket);
    } catch (error, trace) {
      _running.remove(task);
      _unanswered--;
      // An answer, even a refusal, is the result unless an attempt is still
      // open: the one who asked decides when to try again. Windows reports a
      // refusal only after 2 s, and attempts started meanwhile would hide it.
      _next?.cancel();
      if (_result.isCompleted || _unanswered > 0) return;
      _settle();
      _result.completeError(error, trace);
    }
  }

  void _cancel() {
    if (_result.isCompleted) return;
    _settle();
    _result.completeError(
      const SocketException('Connection attempt cancelled'),
      StackTrace.current,
    );
  }

  void _settle() {
    _next?.cancel();
    _next = null;
    for (final task in _running.toList()) {
      task.cancel();
    }
  }
}
