import 'dart:async';

/// Whether the Console of a 로컬 PC can be opened, while the card of a
/// connection that ended because Windows is locked there is on the screen.
///
/// A PC's Console is served by its own Host, and the broker offers it only
/// while Windows is locked: from a moment after the lock that ended the
/// stream. The desktop as it was read before therefore says nothing, and it
/// is read a few times more, then left alone (every read is a row of the
/// connection's record).
class LockedPcConsole {
  LockedPcConsole(this._changed);

  /// Before each read, from the one before it.
  static const waits = [
    Duration.zero,
    Duration(seconds: 1),
    Duration(seconds: 2),
    Duration(seconds: 4),
    Duration(seconds: 8),
  ];

  final void Function() _changed;
  Object? _card;
  Timer? _next;
  bool _offered = false;

  /// The broker offered the Console in one of the reads for this card.
  bool get offered => _offered;

  /// [card] is the one on the screen now, null for none: another one starts
  /// anew. [read] asks the broker; a read that fails offers nothing.
  void watch(Object? card, Future<bool> Function() read) {
    if (card == _card) return;
    _next?.cancel();
    _card = card;
    _offered = false;
    if (card != null) _ask(card, read, 0);
  }

  void _ask(Object card, Future<bool> Function() read, int turn) {
    _next = Timer(waits[turn], () async {
      var offered = false;
      try {
        offered = await read().timeout(const Duration(seconds: 8));
      } catch (_) {}
      if (card != _card) return;
      if (offered) {
        _offered = true;
        _changed();
      } else if (turn + 1 < waits.length) {
        _ask(card, read, turn + 1);
      }
    });
  }

  void dispose() {
    _next?.cancel();
    _card = null;
  }
}
