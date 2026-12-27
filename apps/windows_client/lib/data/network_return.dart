import 'dart:async';

import 'broker_api.dart';

/// network-return-v1: a connection lost because this PC or phone has no
/// network is recovered for a while (30 s on Windows, 90 s on Android). A
/// router that restarts takes two or three minutes: every open desktop then
/// stood on its card until somebody pressed 다시 연결 in each window.
///
/// Once the recovery gave up, this asks the server a small read-only question
/// every [every]. As soon as anything answers, the window connects again by
/// itself, as it would have within the recovery's time. [limit] counts from
/// the first such wait until a picture is back or the person connects
/// ([renew]), also across connections that fail again.
///
/// It also waits for a server that stays away longer than
/// [ServerRestartWait] does: then a closed port, or a proxy that answers for
/// the server, is no answer yet.
class NetworkReturn {
  static const limit = Duration(minutes: 30);
  static const every = Duration(seconds: 5);
  static const answer = Duration(seconds: 8);

  /// The server was not reached for want of a network. Any answer of its own,
  /// also a refusal, says that the network is back.
  static bool away(Object error) =>
      error is TimeoutException ||
      (error is BrokerException && error.networkUnavailable);

  Future<void> Function()? _ask;
  void Function()? _back, _over;
  Timer? _next, _end;
  bool _asking = false, _paused = false, _spent = false, _server = false;
  bool _early = false;
  int _run = 0;

  /// The window connects again by itself once the network is back.
  bool get waiting => _ask != null;

  /// A server that was away answers before this wait began: the window may
  /// begin its recovery anew for that, once until [renew]. A server that
  /// answers a question and then gives no connection would otherwise be asked
  /// for one without end.
  bool backEarly() {
    if (_early) return false;
    return _early = true;
  }

  /// It waits for the server, not for the network.
  bool get waitingForServer => waiting && _server;

  /// [ask] is the question, [back] is called once when it is answered, [over]
  /// when [limit] has passed without an answer. [server]: the server itself
  /// is away.
  void start({
    required Future<void> Function() ask,
    required void Function() back,
    required void Function() over,
    bool server = false,
  }) {
    stop();
    if (_spent) return;
    _server = server;
    _ask = ask;
    _back = back;
    _over = over;
    _next = Timer(every, _question);
    _end ??= Timer(limit, () {
      final over = _over;
      _spent = true;
      stop();
      over?.call();
    });
  }

  /// A network came (Android says so), or the person is back in the app:
  /// asked at once, not at the next turn.
  void now() {
    _paused = false;
    if (!waiting || _asking) return;
    _next?.cancel();
    unawaited(_question());
  }

  /// Away from the app nothing is asked until [now].
  void pause() {
    _paused = true;
    _next?.cancel();
  }

  void stop() {
    _run++;
    _next?.cancel();
    _next = null;
    _ask = null;
    _back = _over = null;
    _asking = _paused = false;
  }

  /// A picture is back, or the person asked for the connection: the next loss
  /// has the whole time again.
  void renew() {
    stop();
    _end?.cancel();
    _end = null;
    _spent = _early = false;
  }

  Future<void> _question() async {
    final run = _run, ask = _ask;
    if (ask == null) return;
    _asking = true;
    var gone = false;
    try {
      await ask().timeout(answer);
    } catch (error) {
      gone =
          away(error) ||
          (waitingForServer &&
              error is BrokerException &&
              error.serverRestarting);
    }
    // Stopped meanwhile, or started anew for a later loss.
    if (run != _run) return;
    _asking = false;
    if (gone) {
      if (!_paused) _next = Timer(every, _question);
      return;
    }
    final back = _back!;
    stop();
    back();
  }
}
