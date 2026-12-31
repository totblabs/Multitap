import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

import '../data/relative_mouse.dart' show PointerStanding;

/// What Android said to a request for its pointer.
enum HeldMouseAnswer {
  /// The pointer is the app's: the mouse says movement from now on.
  taken,

  /// Android did not give it although the window was there to take it.
  refused,

  /// Nothing was asked: the window does not have the focus, or another
  /// request still waits. Asked again a little later.
  notNow,
}

/// Android's pointer capture for a session with pointer-hold-v1
/// (AndroidGameMouse.kt, "multitap/held-mouse"). Taken, the mouse's movement
/// and wheel reach the desktop natively; its buttons come here as a mask
/// (left 1, right 2, middle 4, x1 8, x2 16), first with the first event and
/// then at every change.
abstract interface class HeldMouseNative {
  Future<HeldMouseAnswer> take();

  /// Gives it back. [at] (device pixels of the app's view): where the pointer
  /// goes on, null: where it was before.
  Future<void> letGo([Offset? at]);

  /// pointer-keep-v1 (KeptPointer.kt): the app moves a pointer of its own
  /// [inside] this part of its window (device pixels) instead of Android's,
  /// whose bars and side panels come out where it touches the edge of the
  /// screen; null: Android's. The mouse stays an ordinary one here: its
  /// places, buttons and wheel come as before.
  Future<void> keep(Rect? inside);
  set onButtons(void Function(int mask)? callback);

  /// Android took the pointer back ("focus"), or it came from a touchpad that
  /// does not say how large it is ("touchpad").
  set onLost(void Function(String reason)? callback);
  void dispose();
}

class ChannelHeldMouse implements HeldMouseNative {
  static const _channel = MethodChannel('multitap/held-mouse');
  static ChannelHeldMouse? _listener;
  void Function(int mask)? _onButtons;
  void Function(String reason)? _onLost;

  void _listen() {
    if (identical(_listener, this)) return;
    _listener = this;
    _channel.setMethodCallHandler((call) async {
      switch (call.method) {
        case 'buttons':
          final mask = call.arguments;
          if (mask is int) _onButtons?.call(mask);
        case 'lost':
          final reason = call.arguments;
          if (reason is String) _onLost?.call(reason);
      }
    });
  }

  @override
  set onButtons(void Function(int mask)? callback) => _onButtons = callback;

  @override
  set onLost(void Function(String reason)? callback) => _onLost = callback;

  @override
  Future<HeldMouseAnswer> take() async {
    _listen();
    try {
      return switch (await _channel.invokeMethod<String>('take')) {
        'taken' => HeldMouseAnswer.taken,
        'unfocused' || 'busy' => HeldMouseAnswer.notNow,
        _ => HeldMouseAnswer.refused,
      };
    } on MissingPluginException {
      return HeldMouseAnswer.refused;
    } on PlatformException {
      return HeldMouseAnswer.refused;
    }
  }

  @override
  Future<void> letGo([Offset? at]) =>
      _tell('letGo', at == null ? null : [at.dx, at.dy]);

  @override
  Future<void> keep(Rect? inside) => _tell(
    'keep',
    inside == null
        ? null
        : [
            inside.left.floor(),
            inside.top.floor(),
            inside.right.ceil(),
            inside.bottom.ceil(),
          ],
  );

  Future<void> _tell(String method, [Object? argument]) async {
    try {
      await _channel.invokeMethod<void>(method, argument);
    } on MissingPluginException {
      // Nothing was taken there.
    } on PlatformException {
      // The same.
    }
  }

  @override
  void dispose() {
    if (!identical(_listener, this)) return;
    _listener = null;
    _channel.setMethodCallHandler(null);
  }
}

enum _Phase { free, asking, taken }

/// What keeps the pointer Android's although the desktop takes movement.
enum _Yield {
  none,

  /// Back gave it back: until the mouse is pressed on the picture.
  press,

  /// A finger or a pen came down, or the mouse left: until a mouse is used.
  mouse,
}

/// pointer-hold-v1 on Android: nothing is turned on. The mouse is an ordinary
/// pointer (Android's, or the app's own one in its place: pointer-keep-v1,
/// [keep]) whose places go to the desktop while the desktop's application
/// takes places, and the app takes the mouse's movement by itself
/// while the Host says that the application takes movement (a game that hides
/// its cursor): then the mouse says movement, which is what such a game reads.
/// When the Host says places again the pointer goes back by itself.
///
/// Not on the Host's word alone: an application that only hides its cursor
/// while it is typed in (Windows' "hide pointer while typing"), a film or a
/// slide show shows it again as soon as the mouse moves, and the Host says
/// places a round trip later. So the pointer is taken when the Host still
/// says movement [settle] after the mouse's first event that follows its
/// word. Until then the mouse goes on as an ordinary pointer, whose places
/// the Host gives the application as movement.
///
/// What must hold, whatever ends a capture and whenever it comes back:
/// - no click is eaten: until Android has given the pointer every event goes on
///   as an ordinary one, and a refused request changes nothing;
/// - no button stays down on the desktop, and none is pressed twice: this owns
///   every button that is down across a change ([_down]). A press that began
///   on the ordinary pointer goes on in the capture ([cancelled], [carry]), one
///   that began in the capture goes on as an ordinary press ([adopt]), and what
///   was let go of in between is let go of on the desktop with the first event
///   that shows it ([pointer], the native mask);
/// - the person always reaches the app: Back gives the pointer back until the
///   next press on the picture, a finger or a pen until the mouse is used
///   again, and a menu, a dialog, a resize, a break or another app in front
///   end the capture by [owned].
class AndroidHeldMouse {
  AndroidHeldMouse({
    required this.native,
    required this.owned,
    required this.touchpad,
    required this.carry,
    required this.send,
    required this.changed,
    required this.refused,
    this.place,
    this.roundTrip,
    this.record,
  }) {
    native.onButtons = _buttons;
    native.onLost = _lost;
  }

  final HeldMouseNative native;

  /// The session has the input and nothing but its picture is under the
  /// mouse: no menu, no dialog, no resize, no break, and the app is in front.
  final bool Function() owned;

  /// A touchpad moves Android's pointer now, not a mouse.
  final bool Function() touchpad;

  /// The buttons the ordinary pointer holds down on the desktop, given over
  /// (as the native mask): Android has the pointer, they go on in the capture.
  final int Function() carry;

  /// Buttons without a place, in their order.
  final void Function(List<Map<String, dynamic>> events) send;

  /// [taken] changed.
  final VoidCallback changed;

  /// Android did not give the pointer, or the touchpad cannot be read: the
  /// mouse goes on as an ordinary pointer. The view says so once in a session.
  final VoidCallback refused;

  /// The application shows its cursor again at this place of the picture (0 to
  /// 1): the view goes on from there. Where that is on the screen, in device
  /// pixels of the app's view. Null: no picture there.
  final Offset? Function(Offset at)? place;

  /// How long a word to the Host and back takes now, null while not known.
  final Duration? Function()? roundTrip;

  /// For the connection record: stage 38 the Host was asked to hold the
  /// pointer (ok: the request could be sent), 39 the Host's word (reason: 1
  /// its USB mouse carries the pointer, plus 2 the application takes
  /// movement), 40 Android's answer (ok: taken; reason 1 refused, 2 a
  /// touchpad that cannot be read). Only what is new is recorded, and of the
  /// words the first [recordedWords].
  final void Function(int stage, bool ok, int reason)? record;

  static const names = ['left', 'right', 'middle', 'x1', 'x2'];
  static const _all = 0x1F, _side = 0x18;
  static const recordedWords = 12;

  /// A request that was not asked is tried again after [soon], a refused one
  /// after [later]; each further one in a row waits twice as long, at most
  /// [longest]. A press on the picture does not wait.
  static const soon = Duration(milliseconds: 250);

  /// How long the Host must go on saying movement, from the mouse's first
  /// event after it said so, before the pointer is taken: longer than the word
  /// that the cursor is back needs on an ordinary network, and no longer, as a
  /// game turns by the ordinary pointer's speed until then. On a slower
  /// network as long as the word takes, at most [settleLongest].
  static const settle = Duration(milliseconds: 100);
  static const settleLongest = Duration(milliseconds: 300);
  static const _wordTakes = Duration(milliseconds: 30);

  Duration _settle() {
    final way = roundTrip?.call();
    if (way == null) return settle;
    final word = way + _wordTakes;
    return word < settle
        ? settle
        : (word > settleLongest ? settleLongest : word);
  }
  static const later = Duration(seconds: 1);
  static const longest = Duration(seconds: 30);

  /// The Host's last word since the connection last broke: the application
  /// takes movement. Null: no word yet.
  bool? _movement;
  bool? _device;
  _Phase _phase = _Phase.free;
  _Yield _yield = _Yield.none;

  /// Buttons this answers for: down on the desktop, in the capture or left
  /// over from one.
  int _down = 0;
  int _request = 0;
  Timer? _wait;
  int _waits = 0;

  /// The mouse was used after the Host's word, and the word stood [settle].
  bool _settled = false;
  Timer? _settling;

  /// What the captured mouse said before Android's answer was heard: a call
  /// from the device can overtake the answer.
  int? _earlyMask;
  String? _earlyLost;
  bool _padUnreadable = false;
  bool _asked = false, _askFailed = false;
  bool _recordedTaken = false, _recordedRefused = false, _recordedPad = false;
  int _words = 0;
  bool _disposed = false;
  Rect? _kept;

  /// A desktop's picture is on the screen: the mouse does not reach the edge
  /// of the screen ([HeldMouseNative.keep]), whatever kind of mouse the
  /// desktop's application wants, and whether the Host knows of it or not.
  /// [inside]: where the desktop's picture may be, in device pixels.
  void keep(Rect? inside) {
    if (inside == _kept || (inside != null && _disposed)) return;
    _kept = inside;
    unawaited(native.keep(inside));
  }

  /// Android's pointer is the app's: the mouse says movement.
  bool get taken => _phase == _Phase.taken;

  /// The Host was asked to hold the pointer in this session.
  bool get asked => _asked;

  @visibleForTesting
  int get down => _down;

  /// A new session, or none: nothing of the one before counts.
  void reset() {
    // The session that held them is over: nothing is sent after it.
    _down = 0;
    if (_phase != _Phase.free) _letGo();
    _movement = _device = null;
    _unsettle();
    _yield = _Yield.none;
    _rested();
    _padUnreadable = false;
    _asked = _askFailed = false;
    _recordedTaken = _recordedRefused = _recordedPad = false;
    _words = 0;
  }

  /// An event of a mouse in the session: the Host is asked to hold the pointer
  /// ([hold], RemoteSession.holdPointer) until the session ends. Asked again
  /// with the next event while it could not be sent; the session itself says
  /// it again after a break.
  void seen(bool Function() hold) {
    if (_asked) return;
    final sent = hold();
    if (sent || !_askFailed) record?.call(38, sent, 0);
    _asked = sent;
    _askFailed = !sent;
  }

  /// The Host's word on how the desktop's pointer stands.
  void word(PointerStanding word) {
    if ((word.device != _device || word.movement != _movement) &&
        _words < recordedWords) {
      _words++;
      record?.call(39, true, (word.device ? 1 : 0) + (word.movement ? 2 : 0));
    }
    _device = word.device;
    // Movement anew: whether it stands shows once the mouse is used.
    if (word.movement != (_movement ?? false)) _unsettle();
    _movement = word.movement;
    if (word.movement) {
      _try();
      return;
    }
    // The application shows its cursor: Back's hold is over with the capture
    // it ended, and a refusal says nothing about the next time.
    if (_yield == _Yield.press) _yield = _Yield.none;
    _rested();
    // The application may have put its cursor anywhere meanwhile: the pointer
    // goes on from there, or the next movement would throw it back.
    if (_phase != _Phase.free) _letGo(place?.call(word.at));
  }

  /// Who has the input may have changed.
  void sync() {
    if (_phase == _Phase.free) {
      _try();
    } else if (!_wanted) {
      _letGo();
    }
  }

  /// An event of the mouse or touchpad on the picture that Android gave as an
  /// ordinary one. [press]: a button went down; [buttons]: the buttons it
  /// says are down, null where it says nothing of them (a wheel step);
  /// [contact]: a finger or a pen is on the picture.
  void pointer({required bool press, int? buttons, required bool contact}) {
    // A button held on as the pointer came back from a capture: the pointer's
    // first word of it, no press anew.
    if (buttons != null && buttons != 0 && buttons & ~_down == 0) press = false;
    if (_phase == _Phase.free && buttons != null) {
      // What was down in a capture and is not down now was let go of while
      // Android had the pointer on its way: that made no event.
      _letUp(_down & ~buttons);
    }
    if (_yield == _Yield.mouse && !contact) _yield = _Yield.none;
    if (_yield == _Yield.press && press) _yield = _Yield.none;
    if (_movement == true && !_settled && !_disposed) {
      _settling ??= Timer(_settle(), () {
        _settling = null;
        _settled = true;
        _try();
      });
    }
    _try(press: press);
  }

  /// Android cancelled the mouse's press. True while it is giving the pointer
  /// to the app: the press goes on in the capture ([take]: its buttons, given
  /// over), and nothing is let go of on the desktop.
  bool cancelled(int Function() take) {
    if (_phase == _Phase.free) return false;
    _down |= take() & _all;
    return true;
  }

  /// The ordinary pointer's button changes without the presses of buttons the
  /// desktop still holds from a capture: such a press is the same one going
  /// on. Its release is the ordinary pointer's from here.
  List<Map<String, dynamic>> adopt(List<Map<String, dynamic>> changes) {
    if (_down == 0 || _phase != _Phase.free) return changes;
    return [
      for (final change in changes)
        if (!(change['down'] == true && _adopted(change['button']))) change,
    ];
  }

  bool _adopted(Object? button) {
    final bit = button is String ? names.indexOf(button) : -1;
    if (bit < 0 || _down & (1 << bit) == 0) return false;
    _down &= ~(1 << bit);
    return true;
  }

  /// Back. True: it gave the pointer back to Android and did nothing else;
  /// the next press on the picture takes it again.
  bool back() {
    if (_phase != _Phase.taken) return false;
    _yield = _Yield.press;
    _letGo();
    return true;
  }

  /// A finger or a pen came down on the picture: the pointer is Android's
  /// until the mouse is used again.
  void touched() {
    if (_yield == _Yield.none) _yield = _Yield.mouse;
    if (_phase != _Phase.free) _letGo();
  }

  /// The last mouse left: nothing of it stays down.
  void unplugged() {
    if (_yield == _Yield.none) _yield = _Yield.mouse;
    if (_phase != _Phase.free) _letGo();
    _letUp(_down);
  }

  /// The desktop let go of everything (the session gave its input back).
  void forget() => _down = 0;

  /// The connection broke: the Host lets go of the pointer and of every
  /// button, and says how the pointer stands once it holds it again.
  void broken() {
    _movement = null;
    _unsettle();
    _down = 0;
    if (_phase != _Phase.free) _letGo();
  }

  void dispose() {
    _disposed = true;
    _unsettle();
    _wait?.cancel();
    _wait = null;
    if (_phase != _Phase.free) {
      _phase = _Phase.free;
      _request++;
      unawaited(native.letGo());
    }
    keep(null);
    native.onButtons = null;
    native.onLost = null;
    native.dispose();
  }

  bool get _wanted =>
      _movement == true && _yield == _Yield.none && !_disposed && owned();

  void _try({bool press = false}) {
    if (_phase != _Phase.free || !_wanted || !_settled) return;
    if (_padUnreadable && touchpad()) return;
    if (_wait != null && !press) return;
    _wait?.cancel();
    _wait = null;
    final request = ++_request;
    _earlyMask = _earlyLost = null;
    _phase = _Phase.asking;
    unawaited(native.take().then((answer) => _answered(request, answer)));
  }

  void _answered(int request, HeldMouseAnswer answer) {
    // Given back meanwhile: Android was told so already.
    if (request != _request || _phase != _Phase.asking) return;
    switch (answer) {
      case HeldMouseAnswer.taken:
        if (!_wanted) {
          _letGo();
          return;
        }
        _phase = _Phase.taken;
        _rested();
        // Android may have given the pointer without cancelling the press.
        _down |= carry() & _all;
        if (!_recordedTaken) {
          _recordedTaken = true;
          record?.call(40, true, 0);
        }
        changed();
        final mask = _earlyMask, lost = _earlyLost;
        _earlyMask = _earlyLost = null;
        if (mask != null) _buttons(mask);
        if (lost != null) _lost(lost);
      case HeldMouseAnswer.refused:
        _phase = _Phase.free;
        _leftOver();
        _rest(later);
        if (!_recordedRefused) {
          _recordedRefused = true;
          record?.call(40, false, 1);
        }
        refused();
      case HeldMouseAnswer.notNow:
        _phase = _Phase.free;
        _leftOver();
        _rest(soon);
    }
  }

  void _letGo([Offset? at]) {
    final was = _phase;
    _phase = _Phase.free;
    _request++;
    unawaited(native.letGo(at));
    _leftOver();
    if (was == _Phase.taken) changed();
  }

  /// The pointer is Android's again. A main button that is still down goes
  /// on as an ordinary press, or its release shows with the next event. A side
  /// button shows nothing there (Android gives it as a key, once): let go now.
  void _leftOver() => _letUp(_down & _side);

  void _buttons(int mask) {
    if (_phase == _Phase.asking) _earlyMask = mask;
    if (_phase != _Phase.taken) return;
    final now = mask & _all, before = _down;
    _down = now;
    final changes = [
      // Releases first, as the ordinary pointer sends a swap of buttons.
      for (final down in const [false, true])
        for (var bit = 0; bit < names.length; bit++)
          if ((before ^ now) & (1 << bit) != 0 &&
              (now & (1 << bit) != 0) == down)
            _button(bit, down),
    ];
    if (changes.isNotEmpty) send(changes);
  }

  void _lost(String reason) {
    if (_phase == _Phase.asking) _earlyLost = reason;
    if (_phase != _Phase.taken) return;
    _phase = _Phase.free;
    _request++;
    _leftOver();
    if (reason == 'touchpad') {
      _padUnreadable = true;
      if (!_recordedPad) {
        _recordedPad = true;
        record?.call(40, false, 2);
      }
      refused();
    } else {
      // Whatever took it may take it again at once: not before a moment.
      _rest(soon);
    }
    changed();
  }

  void _letUp(int mask) {
    mask &= _down;
    if (mask == 0) return;
    _down &= ~mask;
    send([
      for (var bit = 0; bit < names.length; bit++)
        if (mask & (1 << bit) != 0) _button(bit, false),
    ]);
  }

  static Map<String, dynamic> _button(int bit, bool down) => {
    'type': 'input',
    'event': 'button',
    'button': names[bit],
    'down': down,
  };

  /// Not asked again before [first], twice as long for each one in a row;
  /// then by itself, where the capture is still wanted.
  void _rest(Duration first) {
    final wait = first * (1 << _waits.clamp(0, 16));
    if (_waits < 16) _waits++;
    _wait?.cancel();
    _wait = Timer(wait > longest ? longest : wait, () {
      _wait = null;
      _try();
    });
  }

  void _rested() {
    _wait?.cancel();
    _wait = null;
    _waits = 0;
  }

  void _unsettle() {
    _settling?.cancel();
    _settling = null;
    _settled = false;
  }
}
