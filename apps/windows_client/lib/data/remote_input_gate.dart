import 'dart:async';

/// Preserve the physical key order while a permitted clipboard copy commits.
/// No OS input is generated here; all events stay inside the authorized relay.
class RemoteInputGate {
  RemoteInputGate({
    required this.send,
    required this.preparePaste,
    required this.pasteEnabled,
    required this.onPasteBlocked,
    this.onPasteSettled,
    this.onBlockedEscape,
    this.pasteTimeout = const Duration(seconds: 30),
    this.observationEnabled,
    this.nowUs,
    this.onWaitObserved,
  });
  final void Function(Map<String, dynamic>) send;
  final Future<bool> Function() preparePaste;
  final bool Function() pasteEnabled;
  final void Function() onPasteBlocked;
  final void Function()? onPasteSettled, onBlockedEscape;
  final Duration pasteTimeout;
  final bool Function()? observationEnabled;
  final int Function()? nowUs;
  final void Function(int waitUs, int queuedPackets)? onWaitObserved;
  bool get _observing {
    try {
      return observationEnabled?.call() == true;
    } catch (_) {
      return false;
    }
  }

  int? _waitBeganUs;
  int get queuedPackets => _queue.length;
  int? get observedWaitUs {
    final began = _waitBeganUs;
    if (began == null || !_observing) return null;
    try {
      final now = nowUs?.call();
      return now != null && now >= began ? now - began : null;
    } catch (_) {
      return null;
    }
  }

  void _finishObservation() {
    final elapsed = observedWaitUs;
    _waitBeganUs = null;
    if (elapsed == null) return;
    try {
      onWaitObserved?.call(elapsed, _queue.length);
    } catch (_) {
      // An observer must never change paste ordering, reset or cancellation.
    }
  }

  final _modifiers = <int, Map<String, dynamic>>{};
  final _queue = <Map<String, dynamic>>[];

  /// The key of the paste being prepared, and the one of a refused paste for
  /// as long as it is held down.
  int? _pasteKey, _refusedKey;
  int _generation = 0;
  bool _waiting = false;
  bool _clipboardBlocked = false;
  bool get preparingPaste => _waiting;

  /// A key held down repeats 30 times a second. While a paste waits, each
  /// repeat of its key would paste once more when it is over, and a held
  /// modifier would fill the queue: they are down already. Letting go and
  /// pressing again still counts, and so do letters typed by holding a key.
  bool _alreadyDown(int vk) {
    if (vk != 0x56 && vk != 0x2d && !_modifierKeys.contains(vk)) return false;
    for (final queued in _queue.reversed) {
      if (queued['event'] == 'key' && queued['vk'] == vk) {
        return queued['down'] == true;
      }
    }
    return false;
  }

  /// Block new input without revoking the one paste already being prepared.
  /// What was typed or clicked after it, before the block, still follows it.
  /// A real ownership reset still always revokes that paste.
  void setClipboardBlocked(bool blocked) {
    if (_clipboardBlocked == blocked) return;
    _clipboardBlocked = blocked;
    if (blocked && _waiting) _queue.add({'type': 'input.reset'});
    // The input goes on without a new click on the picture: a modifier that is
    // still held down (or was pressed meanwhile) is down in the desktop too.
    if (!blocked && !_waiting) {
      for (final held in _modifiers.values.toList()) {
        send(Map<String, dynamic>.from(held));
      }
    }
  }

  static const _modifierKeys = {
    0x10,
    0x11,
    0x12,
    0xa0,
    0xa1,
    0xa2,
    0xa3,
    0xa4,
    0xa5,
    0x5b,
    0x5c,
  };

  void reset() {
    _finishObservation();
    _generation++;
    _waiting = false;
    _refusedKey = null;
    _queue.clear();
    _modifiers.clear();
  }

  /// The paste stays here, and so does what was typed after it. The hand is
  /// mostly still on the keys: a modifier that is held down is down in the
  /// desktop again, as after a paste that went. Without it the next V, pressed
  /// with Ctrl still down, would be typed as a letter. The key of the paste
  /// itself counts again once it has been let go of.
  void _refuse() {
    final held = [
      if (pasteEnabled())
        for (final event in _modifiers.values) Map<String, dynamic>.from(event),
    ];
    final key = _pasteKey, down = key != null && _alreadyDown(key);
    reset();
    send({'type': 'input.reset'});
    for (final event in held) {
      _modifiers[event['vk'] as int] = event;
      // (While input is blocked they follow with the end of the block.)
      if (!_clipboardBlocked) send(Map<String, dynamic>.from(event));
    }
    if (down) _refusedKey = key;
    onPasteBlocked();
  }

  void add(Map<String, dynamic> event) {
    if (event['type'] == 'input.reset') {
      reset();
      send(event);
      return;
    }
    final key = event['type'] == 'input' && event['event'] == 'key';
    final vk = event['vk'];
    if (key && vk is int && _modifierKeys.contains(vk)) {
      if (event['down'] == true) {
        _modifiers[vk] = Map.from(event);
      } else {
        _modifiers.remove(vk);
      }
    }
    if (key && vk != null && vk == _refusedKey) {
      if (event['down'] != true) _refusedKey = null;
      return;
    }
    if (_clipboardBlocked) {
      if (key && vk == 0x1b && event['down'] == true) {
        reset();
        send({'type': 'input.reset'});
        onBlockedEscape?.call();
      }
      return;
    }
    if (_waiting) {
      if (_mergeMove(event)) return;
      if (key && vk is int && event['down'] == true && _alreadyDown(vk)) return;
      _queue.add(Map.from(event));
      if (_queue.length > 128) _refuse();
      return;
    }
    final ctrl = _modifiers.keys.any(
      (vk) => const {0x11, 0xa2, 0xa3}.contains(vk),
    );
    final other = _modifiers.keys.any(
      (vk) => const {0x12, 0xa4, 0xa5, 0x5b, 0x5c}.contains(vk),
    );
    final shift = _modifiers.keys.any(
      (vk) => const {0x10, 0xa0, 0xa1}.contains(vk),
    );
    final pasteKey = (vk == 0x56 && ctrl) || (vk == 0x2d && shift && !ctrl);
    if (key && pasteKey && event['down'] == true && !other && pasteEnabled()) {
      _waiting = true;
      _pasteKey = vk as int;
      if (_observing) {
        try {
          _waitBeganUs = nowUs?.call();
        } catch (_) {}
      }
      final generation = ++_generation;
      // Release modifiers already sent before Ctrl+V or Shift+Insert. Restore
      // their physical events only after publication, then replay the sequence.
      send({'type': 'input.reset'});
      _queue.addAll(
        _modifiers.values.map((event) => Map<String, dynamic>.from(event)),
      );
      _queue.add(Map.from(event));
      unawaited(_finishPaste(generation));
    } else {
      send(event);
    }
  }

  /// The relay's bound on one relative move (relativeMouseMaxDelta in
  /// server/src/relative-mouse.mjs).
  static const _relativeMaxDelta = 16384;

  /// While a paste waits, a pointer move right after another takes its place
  /// (a position on the same track) or is added to it (a relative move).
  /// Moves come up to every 4 ms and would fill the queue, and drop the
  /// paste, within a second. Only moves next to each other merge, so their
  /// order against buttons and keys stays. A relative move that cancels out
  /// is not sent at all: the relay refuses one of zero.
  /// A pen (pen-input-v1) that hovers or goes on does the same: its frames
  /// come as often, and the newest says all that the one before it did.
  bool _mergeMove(Map<String, dynamic> event) {
    if (_queue.isEmpty || event['type'] != 'input') return false;
    final last = _queue.last;
    if (last['type'] != 'input' || last['event'] != event['event']) {
      return false;
    }
    if (event['event'] == 'move') {
      if (last['track'] != event['track']) return false;
      _queue[_queue.length - 1] = Map.from(event);
      return true;
    }
    if (event['event'] == 'pen') {
      final phase = event['phase'];
      if (phase != last['phase'] || (phase != 'hover' && phase != 'move')) {
        return false;
      }
      _queue[_queue.length - 1] = Map.from(event);
      return true;
    }
    if (event['event'] != 'moveRelative') return false;
    final lastX = last['dx'], lastY = last['dy'];
    final x = event['dx'], y = event['dy'];
    if (lastX is! int || lastY is! int || x is! int || y is! int) return false;
    final sumX = lastX + x, sumY = lastY + y;
    if (sumX.abs() > _relativeMaxDelta || sumY.abs() > _relativeMaxDelta) {
      return false;
    }
    if (sumX == 0 && sumY == 0) {
      _queue.removeLast();
    } else {
      _queue[_queue.length - 1] = {...event, 'dx': sumX, 'dy': sumY};
    }
    return true;
  }

  Future<void> _finishPaste(int generation) async {
    try {
      await _prepareAndReplay(generation);
    } finally {
      onPasteSettled?.call();
    }
  }

  Future<void> _prepareAndReplay(int generation) async {
    var accepted = false;
    try {
      accepted = await preparePaste().timeout(pasteTimeout);
    } catch (_) {}
    if (generation != _generation || !_waiting) return;
    _finishObservation();
    _waiting = false;
    if (!accepted || !pasteEnabled()) return _refuse();
    final pending = List<Map<String, dynamic>>.from(_queue);
    _queue.clear();
    for (final event in pending) {
      if (generation != _generation) return;
      send(event);
    }
  }
}
