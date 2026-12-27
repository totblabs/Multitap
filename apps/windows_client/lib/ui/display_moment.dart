import 'dart:async';

import '../models/desktop_machine.dart';
import '../models/stream_preparation.dart';

/// display-moment-v1. A Host looks at its display again some seconds after
/// the number of monitors changed, and for a moment after a connection ended.
/// While it looks (0.05-1 s) it reports a display that is not ready. The card
/// followed at once: 'Stream' became 'Refresh' and, a moment later, 'Stream'
/// again. Each change is another button, so a press that was under way was
/// lost, and the card asked for something nobody had to do.
///
/// So a display that was ready the moment before stays ready on the card for
/// up to [limit]; a press in that time connects once the Host has finished
/// (DesktopReadiness.settling). A display that is away for longer, or that was
/// never ready, is said as before, and so is everything that needs the user.
class DisplayMoments {
  DisplayMoments(this.onEnd, {this.limit = const Duration(seconds: 5)});

  /// A moment ran out: the card has to say what is the matter now.
  final void Function() onEnd;

  /// As long as the server holds a connection request for the same reason
  /// (display-settle-v1).
  final Duration limit;

  final _ready = <String>{};
  final _running = <String, Timer>{};

  /// What a Host reports while it looks at its display.
  static bool looking(DesktopMachine m) =>
      m.hostOnline == true &&
      switch (m.streamPreparation) {
        StreamPreparation.checking || StreamPreparation.display => true,
        null => m.virtualDisplayReady == false,
        _ => false,
      };

  /// Whether the card of this desktop is in such a moment.
  bool holds(String id) => _running.containsKey(id);

  /// Every list the launcher is given.
  void listed(Iterable<DesktopMachine> machines) {
    final ids = <String>{};
    for (final m in machines) {
      ids.add(m.id);
      // The number of monitors is being changed, or a Console has the
      // display: what comes after it counts.
      if (m.display.busy || m.consoleInUse) continue;
      if (m.isReady || (m.sessionCleanup.pending && !m.cleanupStalled)) {
        _running.remove(m.id)?.cancel();
        _ready.add(m.id);
      } else if (!looking(m)) {
        _running.remove(m.id)?.cancel();
        _ready.remove(m.id);
      } else if (_ready.remove(m.id)) {
        _running[m.id] = Timer(limit, () {
          _running.remove(m.id);
          onEnd();
        });
      }
    }
    _ready.retainAll(ids);
    _running.removeWhere((id, timer) {
      if (ids.contains(id)) return false;
      timer.cancel();
      return true;
    });
  }

  /// Another sign-in: what an earlier one saw says nothing about its desktops.
  void forget() {
    dispose();
    _ready.clear();
  }

  void dispose() {
    for (final timer in _running.values) {
      timer.cancel();
    }
    _running.clear();
  }
}
