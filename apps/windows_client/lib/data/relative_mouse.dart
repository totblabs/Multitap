import 'dart:async';

import 'remote_cursor.dart' show cursorProtocol;
import 'session_activity.dart';

import 'package:flutter/services.dart';

/// relative-mouse-v1 (docs/remote-session-protocol.md). With the user's
/// "마우스 잠금" option on, a click into the picture hands the mouse to the VM:
/// the client holds the pointer in the picture and sends movement instead of
/// positions (RelativeMouseControl). When anything is uncertain the client
/// stays in normal absolute mode: a user must never be left without a pointer.
const relativeMouseProtocol = 'relative-mouse-v1';

/// Released brokers reject this connect field and strip this capability, so a
/// client that does not see it here must not send the field.
bool relativeMouseAdvertised(Object? capabilities) =>
    capabilities is Map &&
    capabilities['relativeMouseProtocol'] == relativeMouseProtocol;

/// pointer-hold-v1 (docs/remote-session-protocol.md "Held pointer"): with
/// 마우스 잠금 the pointer stays this PC's own, so it is never later than the
/// hand. It is only kept inside the picture, and the places it is at travel as
/// they do without the lock. The Host brings the desktop's pointer there with
/// its own USB mouse, which games take where they take nothing a program
/// injects, and says how it stands ([PointerStanding]).
const pointerHoldProtocol = 'pointer-hold-v1';

/// Released brokers reject this connect field and strip this capability.
bool pointerHoldAdvertised(Object? capabilities) =>
    capabilities is Map &&
    capabilities['cursorProtocol'] == cursorProtocol &&
    relativeMouseAdvertised(capabilities) &&
    capabilities['pointerHoldProtocol'] == pointerHoldProtocol;

/// The client holds the mouse (on) or let go of it.
Map<String, Object?> pointerHoldMessage(bool on) => {
  'type': 'pointer.hold',
  'on': on,
};

/// The Host's word on how the desktop's pointer stands while the client holds
/// the mouse. Places are shares of the picture: 0 its first pixel, 1 its last.
class PointerStanding {
  const PointerStanding({
    required this.device,
    required this.movement,
    this.at = Offset.zero,
    this.room = wholePicture,
  });
  static const wholePicture = Rect.fromLTRB(0, 0, 1, 1);

  /// The Host's USB mouse carries the pointer. False: a place is injected,
  /// which some games ignore.
  final bool device;

  /// The application takes movement and no place: it hides the cursor, keeps
  /// it on a spot or puts it back after every movement.
  final bool movement;

  /// Where the desktop's pointer is, and the room the application leaves it.
  final Offset at;
  final Rect room;

  /// Null: not such a word.
  static PointerStanding? parse(Map<String, dynamic> message) {
    final device = message['device'], movement = message['movement'];
    final shares = [
      for (final key in const ['x', 'y', 'left', 'top', 'right', 'bottom'])
        message[key],
    ];
    if (message['type'] != 'pointer.held' ||
        message.length != 9 ||
        device is! bool ||
        movement is! bool ||
        shares.any((share) => share is! num || !(share >= 0 && share <= 1))) {
      return null;
    }
    final [x, y, left, top, right, bottom] = [
      for (final share in shares) (share as num).toDouble(),
    ];
    if (left >= right || top >= bottom) return null;
    return PointerStanding(
      device: device,
      movement: movement,
      at: Offset(x, y),
      room: Rect.fromLTRB(left, top, right, bottom),
    );
  }
}

/// Where a capture's input goes: movement as moveRelative (injected on the
/// Host), or the 마우스 잠금 virtual USB mouse (usb_game_mouse.dart), which then
/// takes movement, buttons and wheel from the runner's raw input.
enum RelativeMousePath { injected, usb }

/// The runner's clip and raw input (windows/runner/relative_mouse.h).
abstract interface class RelativeMouseNative {
  /// The path of the capture that began now, or null: the runner refuses when
  /// it is unsure. [picture]: logical pixels of the window, where the pointer
  /// is held; without it the pointer is parked where it stands. [pin]
  /// (cursor-echo-v1): parked, then held on each VM cursor position the Host
  /// echoes, so the pointer shown is the VM's own. [conceal]
  /// (cursor-compose-v1): parked where it stands and shown as nothing at all;
  /// the Host draws the VM's cursor into the video instead.
  Future<RelativeMousePath?> engage(
    Rect? picture, {
    bool pin = false,
    bool conceal = false,
  });

  /// pointer-hold-v1: the pointer goes on as it was, shown by this PC, and is
  /// only held inside [picture]. False: the runner is unsure, as for [engage].
  Future<bool> hold(Rect picture);

  /// The same hold as the Host's [word] has it: movement (parked and shown as
  /// nothing), or places again from where the desktop's pointer is, in the room
  /// that is left. False: the runner let go of the mouse.
  Future<bool> stand(Rect picture, PointerStanding word);
  Future<void> release();

  /// Whether Ctrl+Alt+Shift+Z stays here instead of reaching the remote.
  Future<void> armKey(bool armed);

  /// The runner ended capture by itself (`focus`, `lost`, `device`), or the
  /// user pressed the release key (`toggle`).
  void listen(void Function(String event) onEvent);
  void dispose();
}

/// Android's side adds whether a mouse is connected (MainActivity,
/// AndroidGameMouse.kt): a finger never hands anything over.
abstract interface class MousePresenceNative implements RelativeMouseNative {
  /// A mouse (USB, Bluetooth, DeX) is connected now.
  Future<bool> mousePresent();

  /// A mouse came, or the last one left.
  set onMouse(void Function(bool present)? callback);
}

class ChannelRelativeMouse implements MousePresenceNative {
  static const _channel = MethodChannel('multitap/relative-mouse');
  static ChannelRelativeMouse? _listener;
  void Function(bool present)? _onMouse;

  @override
  set onMouse(void Function(bool present)? callback) => _onMouse = callback;

  @override
  Future<bool> mousePresent() async {
    try {
      return await _channel.invokeMethod<bool>('mouse') == true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  @override
  Future<RelativeMousePath?> engage(
    Rect? picture, {
    bool pin = false,
    bool conceal = false,
  }) async {
    try {
      // 0 refused, 1 injected, 2 the virtual USB mouse.
      final path = await _channel.invokeMethod<Object>(
        'engage',
        picture == null && !pin && !conceal
            ? null
            : {
                if (picture != null) ..._rect(picture),
                if (pin) 'pin': true,
                if (conceal) 'conceal': true,
              },
      );
      if (identical(_listener, this)) {
        SessionHumanSource.relative(this, path == 1 || path == 2);
      }
      return path == 2
          ? RelativeMousePath.usb
          : path == 1
          ? RelativeMousePath.injected
          : null;
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }

  @override
  Future<bool> hold(Rect picture) => _held('hold', _rect(picture));

  @override
  Future<bool> stand(Rect picture, PointerStanding word) async {
    final stands = await _held('stand', {
      ..._rect(picture),
      'movement': word.movement,
      'x': word.at.dx,
      'y': word.at.dy,
      'roomLeft': word.room.left,
      'roomTop': word.room.top,
      'roomRight': word.room.right,
      'roomBottom': word.room.bottom,
    });
    // Movement is the runner's: the pointer events that then come are none of
    // the user's. Places are ordinary pointer events.
    if (identical(_listener, this)) {
      SessionHumanSource.relative(this, stands && word.movement);
    }
    return stands;
  }

  static Map<String, Object> _rect(Rect picture) => {
    'left': picture.left,
    'top': picture.top,
    'width': picture.width,
    'height': picture.height,
  };

  Future<bool> _held(String method, Map<String, Object> arguments) async {
    try {
      return await _channel.invokeMethod<bool>(method, arguments) == true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  @override
  Future<void> release() async {
    try {
      await _call('release');
    } finally {
      SessionHumanSource.relative(this, false);
    }
  }

  @override
  Future<void> armKey(bool armed) => _call('armKey', armed);

  Future<void> _call(String method, [Object? argument]) async {
    try {
      await _channel.invokeMethod<void>(method, argument);
    } on MissingPluginException {
      // Widget tests and previews have no native window.
    } on PlatformException {
      // The runner releases by itself on every path that matters.
    }
  }

  @override
  void listen(void Function(String event) onEvent) {
    _listener = this;
    _channel.setMethodCallHandler((call) async {
      final arguments = call.arguments;
      if (call.method == 'toggle') onEvent('toggle');
      if (call.method == 'released' && arguments is String) {
        SessionHumanSource.relative(this, false);
        onEvent(arguments);
      }
      if (call.method == 'mouse' && arguments is bool) {
        _onMouse?.call(arguments);
      }
    });
  }

  @override
  void dispose() {
    SessionHumanSource.relative(this, false);
    if (!identical(_listener, this)) return;
    _listener = null;
    _channel.setMethodCallHandler(null);
  }
}

/// When capture starts and ends, for one session window (마우스 잠금,
/// like ToTB Link's 마우스 넘기기). With the option on, a click into the picture
/// hands the mouse to the VM whether or not the remote cursor is visible: the
/// local pointer is held inside the picture and only movement travels. The
/// release key, focus loss, minimize, a pen or touch, the option going off and
/// the session's end take it back; the next click (or the release key again)
/// hands it over again. Native code releases by itself on focus loss, minimize
/// and teardown; this decides the rest.
///
/// With pointer-hold-v1 ([held]) the same lock keeps the pointer as it is, only
/// inside the picture, and movement travels just while the desktop's
/// application takes nothing else ([standing]).
class RelativeMouseControl {
  RelativeMouseControl({
    required this._native,
    this.picture,
    this.pinned,
    this.composed,
    this.held,
    this.onChanged,
    this.onEngaged,
    this.onToggle,
  }) {
    _native.listen(_nativeEvent);
  }

  final RelativeMouseNative _native;

  /// The picture in logical pixels of the window: where the pointer is held.
  final Rect? Function()? picture;

  /// cursor-echo-v1 is granted: a capture holds the pointer on the VM's
  /// echoed cursor position (asked when the capture begins).
  final bool Function()? pinned;

  /// The current capture was engaged pinned.
  bool get pinnedEngaged => _engaged && _pinned;
  bool _pinned = false;

  /// The picture the current capture holds the pointer in (null: pinned or composed).
  Rect? _held;

  /// cursor-compose-v1 is granted: a capture parks the pointer, shows no
  /// cursor here and the Host draws the VM's cursor into the video (like
  /// ToTB Link). Takes precedence over [pinned].
  final bool Function()? composed;

  /// The Host draws the desktop's cursor into the video now: a capture engaged
  /// that way, or a hold while the application takes movement.
  bool get composedEngaged => _engaged && (_composed || (_holds && _movement));
  bool _composed = false;

  /// pointer-hold-v1 is granted. Takes precedence over [composed] and [pinned].
  final bool Function()? held;

  /// The current capture (or attempt) is a hold; the application takes movement.
  bool _holds = false, _movement = false;

  /// The Host's last word in this hold, and what the runner was last told of it.
  PointerStanding? _word;
  bool _asked = false;
  Rect _room = PointerStanding.wholePicture;
  int _turn = 0;

  /// The Host carries the pointer (pointer-hold-v1): from the moment the mouse
  /// is taken until it is let go.
  bool get holdsPointer => holding && _holds;

  /// How the desktop's pointer stands; null until the Host has said so.
  PointerStanding? get word => holdsPointer ? _word : null;

  /// Capture or the pointer the view must show changed.
  final void Function()? onChanged;
  final void Function()? onEngaged;

  /// Windows toggles the user's whole option, including from off. Other
  /// platforms keep their existing capture-only release action.
  final void Function()? onToggle;

  bool _available = false, _hidden = false, _owned = false, _over = false;
  bool _engaging = false, _engaged = false;
  // A click into the picture (or the release key) asked for the mouse; every
  // release clears it, so only the next click hands it over again.
  bool _wanted = false;
  // The user confirmed the option (handOver): the pointer need not be over
  // the picture. Cleared with _wanted and by the attempt it starts.
  bool _anywhere = false;
  bool _keyArmed = false, _disposed = false, _resume = false;
  bool _shortcutAvailable = false;
  int _attempt = 0;

  /// The lock has the mouse, or is taking it.
  bool get holding => _engaging || _engaged;

  /// Movement goes through native code; positions must not be sent.
  bool get capturing => holding && (!_holds || _movement);
  bool get engaged => _engaged;

  /// The virtual USB mouse takes buttons and wheel too: only the releases of
  /// buttons pressed before it began may still be sent.
  bool get usbPath => _engaged && _path == RelativeMousePath.usb;
  RelativeMousePath? _path;

  /// The remote cursor is hidden and the mouse is not handed over: show a
  /// local pointer, or the user could not find the picture or the bar. In a
  /// hold at places too, once it stays hidden: an application that hides the
  /// cursor takes movement a moment later, so this is a desktop that has no
  /// cursor of its own (a PC without a mouse).
  bool get localPointerNeeded => _available && _hidden && (!holding || _bare);
  static const _bareAfter = Duration(milliseconds: 100);
  Timer? _bareTimer;
  bool _bare = false;

  void _watchCursor() {
    if (!_engaged || !_holds || _movement || !_hidden) {
      _bareTimer?.cancel();
      _bareTimer = null;
      _bare = false;
    } else if (!_bare) {
      _bareTimer ??= Timer(_bareAfter, () {
        _bareTimer = null;
        _bare = true;
        onChanged?.call();
      });
    }
  }

  /// [available]: the option is on, granted, no RDP around this client.
  /// [hidden]: an accepted explicit remote state said so. [owned]: this window
  /// has focus and the picture owns input. [over]: the pointer is on the picture.
  void update({
    required bool available,
    required bool hidden,
    required bool owned,
    required bool over,
    bool? shortcutAvailable,
    bool paused = false,
  }) {
    if (_disposed) return;
    // [paused] (the stream is resizing): ownership goes for a moment. A capture
    // it ends comes back by itself when the resize is over.
    if (paused && holding) _resume = true;
    if (!available) _resume = false;
    final before = localPointerNeeded;
    final lost = (_available && !available) || (_owned && !owned);
    _available = available;
    _hidden = hidden && available;
    _owned = owned;
    _over = over;
    _shortcutAvailable = shortcutAvailable ?? available;
    if (_shortcutAvailable != _keyArmed) {
      _keyArmed = _shortcutAvailable;
      unawaited(_native.armKey(_keyArmed));
    }
    if (lost || !available) {
      final resume = _resume;
      _wanted = _anywhere = false;
      if (holding) _end();
      _resume = resume && available;
    }
    if (_resume && !paused && owned) {
      _resume = false;
      _wanted = _anywhere = true;
    } else if (!paused && !owned) {
      _resume = false;
    }
    _evaluate();
    _watchCursor();
    if (localPointerNeeded != before) onChanged?.call();
  }

  /// A press on the picture: the mouse goes to the VM as soon as the window
  /// owns it (the press itself still reaches the remote as a click).
  void pressed() {
    if (_disposed || !_available || holding) return;
    _wanted = true;
    _evaluate();
  }

  /// The user turned the option on and pressed 확인: the mouse goes to the VM
  /// as soon as the window owns it, wherever the pointer stands, without a
  /// click into the picture. The capture holds it in the picture, pinned on
  /// the VM's cursor where cursor-echo-v1 is granted.
  void handOver() {
    if (_disposed || !_available || holding) return;
    _wanted = _anywhere = true;
    _evaluate();
  }

  /// The clip is the picture as it was when the capture began. When the picture
  /// moves or changes size in the same window (a new remote resolution, the
  /// letterbox), the capture is taken again on the new picture, and a hold gets
  /// the new one. Pinned and composed captures do not use the picture.
  void pictureMoved() {
    if (_disposed || !_engaged || _pinned || _composed) return;
    final now = picture?.call();
    if (now == null || _held == null || now == _held) return;
    if (_holds) {
      _held = now;
      if (!_movement) unawaited(_stand());
      return;
    }
    _attempt++;
    _engaged = false;
    unawaited(_native.release());
    _wanted = _anywhere = true;
    _evaluate();
  }

  /// Takes the mouse back now, as the release key does (Android's Back, a
  /// finger on the picture); the next click hands it over again.
  void release() {
    if (!_disposed && holding) _end();
  }

  /// The Host's word (pointer-hold-v1). An application that takes movement gets
  /// it, and positions stop at once; one that gives the pointer back has it go
  /// on where the desktop's is.
  void standing(PointerStanding word) {
    if (_disposed || !holdsPointer) return;
    final device = _word?.device;
    _word = word;
    // Before the runner has the mouse the word waits for that.
    if (_engaged) _apply();
    if (word.device != device) onChanged?.call();
  }

  void _apply() {
    final word = _word;
    if (word == null) return;
    if (word.movement != _asked || (!word.movement && word.room != _room)) {
      unawaited(_stand());
    }
  }

  Future<void> _stand() async {
    final area = _held;
    if (area == null) return;
    final word =
        _word ?? const PointerStanding(device: false, movement: false);
    final attempt = _attempt, turn = ++_turn;
    _asked = word.movement;
    if (!word.movement) _room = word.room;
    if (word.movement && !_movement) {
      _movement = true;
      _watchCursor();
      onChanged?.call();
    }
    var stands = false;
    try {
      stands = await _native.stand(area, word);
    } catch (_) {
      // Let go of below.
    }
    // Let go of meanwhile, or a newer word is on its way to the runner.
    if (attempt != _attempt || turn != _turn) return;
    if (!stands) {
      _end();
    } else if (!word.movement && _movement) {
      _movement = false;
      _watchCursor();
      onChanged?.call();
    }
  }

  void _evaluate() {
    final ready = _wanted && _available && _owned && (_over || _anywhere);
    if (!_disposed && !holding && ready) unawaited(_engage());
  }

  Future<void> _engage() async {
    final attempt = ++_attempt;
    final hold = held?.call() == true;
    _holds = hold;
    _movement = _asked = false;
    _word = null;
    _room = PointerStanding.wholePicture;
    _engaging = true;
    _anywhere = false;
    onChanged?.call();
    RelativeMousePath? path;
    final compose = !hold && composed?.call() == true;
    final pin = !hold && !compose && pinned?.call() == true;
    try {
      final area = compose || pin ? null : picture?.call();
      _held = area;
      if (hold) {
        if (area != null && await _native.hold(area)) {
          path = RelativeMousePath.injected;
        }
      } else {
        path = compose
            ? await _native.engage(null, conceal: true)
            : await _native.engage(area, pin: pin);
      }
    } catch (_) {
      // Stays absolute.
    }
    // A release or native notice already answered this attempt, in order.
    if (attempt != _attempt) return;
    final accepted = path != null;
    _path = path;
    _pinned = accepted && pin;
    _composed = accepted && compose;
    _engaging = false;
    _engaged = accepted;
    // Refused: absolute until the next click, never a retry loop.
    if (!accepted) _wanted = false;
    _watchCursor();
    onChanged?.call();
    if (accepted) onEngaged?.call();
    // What the Host said meanwhile.
    if (hold && _engaged && attempt == _attempt) _apply();
  }

  void _end() {
    _attempt++;
    _engaged = _engaging = false;
    _wanted = _anywhere = false;
    _watchCursor();
    unawaited(_native.release());
    onChanged?.call();
  }

  void _nativeEvent(String event) {
    if (_disposed) return;
    if (event == 'toggle') {
      final toggle = onToggle;
      if (toggle == null) {
        _toggle();
      } else if (_shortcutAvailable) {
        // Clear the Dart capture immediately too; the Windows runner already
        // released its native clip before delivering this method call.
        if (holding) _end();
        toggle();
      }
    } else if (holding) {
      // `focus`, `lost`, `device` (a pen or touch): the runner already let go.
      _attempt++;
      _engaged = _engaging = false;
      _wanted = _anywhere = false;
      _watchCursor();
      onChanged?.call();
    }
  }

  // The release key: lets go, or hands the mouse over again as a click would.
  void _toggle() {
    if (holding) {
      _end();
    } else if (_available && _owned) {
      _wanted = true;
      _evaluate();
    }
  }

  void dispose() {
    if (_disposed) return;
    _disposed = true;
    _attempt++;
    if (holding) unawaited(_native.release());
    _engaged = _engaging = false;
    _bareTimer?.cancel();
    if (_keyArmed) unawaited(_native.armKey(false));
    _native.dispose();
  }
}
