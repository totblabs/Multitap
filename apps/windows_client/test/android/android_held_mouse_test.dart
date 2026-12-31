// pointer-hold-v1 on Android, the rules alone (android_held_mouse.dart): when
// the app takes Android's pointer and gives it back, and what becomes of the
// buttons across each change. A recorded pointer capture and a virtual clock:
// no phone, no mouse, no Host. The view's side of it is in
// android_game_mouse_test.dart.
import 'dart:async';
import 'dart:ui' show Offset, Rect;

import 'package:fake_async/fake_async.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_held_mouse.dart';
import 'package:multitap_client/data/relative_mouse.dart';

class _Native implements HeldMouseNative {
  final calls = <String>[];
  HeldMouseAnswer answer = HeldMouseAnswer.taken;
  void Function(int mask)? buttons;
  void Function(String reason)? lost;

  int get takes => calls.where((call) => call == 'take').length;
  int get letGoes => calls.where((call) => call == 'letGo').length;

  /// Set: Android has not answered yet. [answers] lets it.
  Completer<void>? waiting;

  @override
  Future<HeldMouseAnswer> take() async {
    calls.add('take');
    await waiting?.future;
    return answer;
  }

  void answers(FakeAsync async) {
    waiting?.complete();
    waiting = null;
    async.flushMicrotasks();
  }

  @override
  Future<void> letGo([Offset? at]) async {
    calls.add('letGo');
    places.add(at);
  }

  /// Where the pointer goes on, for every time it was given back.
  final places = <Offset?>[];
  final keeps = <Rect?>[];
  @override
  Future<void> keep(Rect? inside) async => keeps.add(inside);
  @override
  set onButtons(void Function(int mask)? callback) => buttons = callback;
  @override
  set onLost(void Function(String reason)? callback) => lost = callback;
  @override
  void dispose() => calls.add('dispose');
}

class _Rig {
  final native = _Native();
  bool owned = true, pad = false;

  /// How long a word to the Host and back takes.
  Duration? roundTrip;

  /// Where the desktop's picture is on the screen.
  Rect? picture = const Rect.fromLTRB(100, 0, 1100, 500);

  /// What the ordinary pointer holds down when Android gives the pointer.
  int carried = 0;

  /// Every button sent, in order: "left v" down, "left ^" up.
  final sent = <String>[];
  int changes = 0, refusals = 0;
  final records = <(int, bool, int)>[];

  late final held = AndroidHeldMouse(
    native: native,
    owned: () => owned,
    touchpad: () => pad,
    carry: () {
      final mask = carried;
      carried = 0;
      return mask;
    },
    send: (events) {
      for (final event in events) {
        // Under a capture, and for what is left of one, no place is known.
        expect(event.keys, ['type', 'event', 'button', 'down']);
        sent.add('${event['button']} ${event['down'] == true ? 'v' : '^'}');
      }
    },
    changed: () => changes++,
    roundTrip: () => roundTrip,
    place: (at) => picture == null
        ? null
        : Offset(at.dx * picture!.width, at.dy * picture!.height) +
              picture!.topLeft,
    refused: () => refusals++,
    record: (stage, ok, reason) => records.add((stage, ok, reason)),
  );

  void hover({bool contact = false}) =>
      held.pointer(press: false, buttons: 0, contact: contact);

  /// The application takes movement, the mouse moves, and the Host's word
  /// stands: what the pointer is taken for.
  void game(FakeAsync async) {
    held.word(_game);
    hover();
    async.elapse(AndroidHeldMouse.settle);
  }

  /// The same with [buttons] down, as far as the request: Android has not
  /// answered yet.
  void asking(FakeAsync async, {int buttons = 0}) {
    native.waiting = Completer<void>();
    held.word(_game);
    if (buttons == 0) {
      hover();
    } else {
      press(buttons);
    }
    async.elapse(AndroidHeldMouse.settle);
  }
  void press(int buttons) =>
      held.pointer(press: true, buttons: buttons, contact: false);
}

const _game = PointerStanding(device: true, movement: true);
const _desk = PointerStanding(device: true, movement: false);

Map<String, dynamic> _down(String button) => {
  'type': 'input',
  'event': 'button',
  'button': button,
  'down': true,
  'x': .5,
  'y': .5,
};

void main() {
  test('pointer-keep-v1: said once each way, apart from the capture for a '
      'game, and taken back at the end', () {
    const tall = Rect.fromLTRB(0, 120, 1080, 2400);
    const wide = Rect.fromLTRB(120, 0, 2400, 1080);
    final rig = _Rig();
    rig.held.keep(null);
    rig.held.keep(tall);
    rig.held.keep(tall);
    expect(rig.native.keeps, [tall]);
    // A new session's beginning lets go of a game's capture, not of this.
    rig.held.reset();
    rig.held.broken();
    expect(rig.native.keeps, [tall]);
    // The phone was turned.
    rig.held.keep(wide);
    expect(rig.native.keeps, [tall, wide]);
    rig.held.keep(null);
    rig.held.keep(tall);
    rig.held.dispose();
    expect(rig.native.keeps, [tall, wide, null, tall, null]);
    rig.held.keep(tall);
    expect(rig.native.keeps, [tall, wide, null, tall, null]);
    expect(rig.native.calls, ['dispose']);
  });

  test('The Host is asked at the mouse\'s first event, once, and again while '
      'the request could not be sent', () {
    final rig = _Rig();
    var asked = 0;
    rig.held.seen(() {
      asked++;
      return false;
    });
    expect(rig.held.asked, isFalse);
    rig.held.seen(() {
      asked++;
      return false;
    });
    rig.held.seen(() {
      asked++;
      return true;
    });
    expect(rig.held.asked, isTrue);
    rig.held.seen(() => fail('asked again after it was sent'));
    expect(asked, 3);
    // One row for the request that could not go, one for the one that went.
    expect(rig.records, [(38, false, 0), (38, true, 0)]);
  });

  test('Places while the application takes places; the pointer is taken '
      'when the Host still says movement a moment after the mouse was used, '
      'and given back on its word alone', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.held.word(_desk);
      rig.hover();
      rig.press(1);
      async.flushMicrotasks();
      expect(rig.native.calls, isEmpty, reason: 'nothing to take: places');
      rig.held.word(_game);
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.calls, isEmpty, reason: 'the mouse is not used');
      rig.hover();
      async.elapse(
        AndroidHeldMouse.settle - const Duration(milliseconds: 1),
      );
      expect(rig.native.calls, isEmpty, reason: 'the word may not stand');
      rig.hover();
      async.elapse(const Duration(milliseconds: 1));
      expect(rig.native.calls, ['take']);
      expect(rig.held.taken, isTrue);
      expect(rig.changes, 1);
      // The same word again changes nothing.
      rig.held.word(_game);
      async.flushMicrotasks();
      expect(rig.native.calls, ['take']);
      rig.held.word(_desk);
      expect(rig.native.calls, ['take', 'letGo']);
      expect(rig.held.taken, isFalse);
      expect(rig.changes, 2);
      rig.hover();
      async.flushMicrotasks();
      expect(rig.native.takes, 1, reason: 'places again: an ordinary pointer');
      rig.held.dispose();
    });
  });

  test('On a slow network the word that the cursor is back is waited for', () {
    for (final (roundTrip, ms) in const [
      (Duration(milliseconds: 5), 100),
      (Duration(milliseconds: 70), 100),
      (Duration(milliseconds: 150), 180),
      (Duration(seconds: 2), 300),
    ]) {
      fakeAsync((async) {
        final rig = _Rig()..roundTrip = roundTrip;
        rig.held.word(_game);
        rig.hover();
        async.elapse(Duration(milliseconds: ms - 1));
        expect(rig.native.calls, isEmpty, reason: '$roundTrip');
        async.elapse(const Duration(milliseconds: 1));
        expect(rig.native.calls, ['take'], reason: '$roundTrip');
        rig.held.dispose();
      });
    }
  });

  test('The pointer goes on where the application shows its cursor again, and '
      'where it was when nobody says a place', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.game(async);
      expect(rig.held.taken, isTrue);
      // A menu opens in the game, its cursor in the middle of the lower half.
      rig.held.word(
        const PointerStanding(
          device: true,
          movement: false,
          at: Offset(.5, .75),
        ),
      );
      expect(rig.native.places, [const Offset(600, 375)]);
      // Back, a finger, a menu of the app: the desktop said nothing of a place.
      rig.game(async);
      expect(rig.held.back(), isTrue);
      expect(rig.native.places.last, isNull);
      rig.press(1);
      rig.held.pointer(press: false, buttons: 0, contact: false);
      async.flushMicrotasks();
      expect(rig.held.taken, isTrue);
      rig.held.touched();
      expect(rig.native.places.last, isNull);
      // No picture on the screen (a resize): the same.
      rig.game(async);
      expect(rig.held.taken, isTrue);
      rig.picture = null;
      rig.held.word(_desk);
      expect(rig.native.places.last, isNull);
      expect(rig.native.places, hasLength(4));
      rig.held.dispose();
    });
  });

  test('An application that only hides its cursor while it is typed in '
      'never has Android\'s pointer taken for it', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.held.word(_desk);
      for (var i = 0; i < 5; i++) {
        // Typed in: the cursor hides. The mouse moves: it shows again, and
        // the Host says so a round trip later.
        rig.held.word(_game);
        async.elapse(const Duration(seconds: 20));
        rig.hover();
        async.elapse(const Duration(milliseconds: 60));
        rig.hover();
        rig.held.word(_desk);
        async.elapse(const Duration(seconds: 5));
      }
      // A click there with the cursor still hidden takes nothing either.
      rig.held.word(_game);
      rig.press(1);
      async.elapse(const Duration(milliseconds: 60));
      rig.held.word(_desk);
      rig.hover();
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.calls, isEmpty);
      expect(rig.changes, 0);
      expect(rig.sent, isEmpty);
      // A game after it: the word stands, and the pointer is taken.
      rig.game(async);
      expect(rig.held.taken, isTrue);
      // It shows its cursor (a menu) and hides it again: the same anew.
      rig.held.word(_desk);
      rig.held.word(_game);
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.takes, 1, reason: 'not before the mouse is used');
      rig.press(1);
      async.flushMicrotasks();
      expect(rig.native.takes, 1, reason: 'a press waits for it as well');
      async.elapse(AndroidHeldMouse.settle);
      expect(rig.native.takes, 2);
      rig.held.dispose();
      expect(async.pendingTimers, isEmpty);
    });
  });

  test('What the captured mouse says before Android\'s answer is heard '
      'counts once it is', () {
    fakeAsync((async) {
      // The right button is down on the ordinary pointer; Android gives the
      // pointer, and the button's release is read before the answer.
      final rig = _Rig();
      rig.asking(async, buttons: 2);
      expect(rig.held.cancelled(() => 2), isTrue);
      rig.native.buttons!(0);
      expect(rig.sent, isEmpty);
      rig.native.answers(async);
      expect(rig.held.taken, isTrue);
      expect(rig.sent, ['right ^']);
      expect(rig.held.down, 0);
      rig.held.word(_desk);
      // Android takes the pointer back before its answer is heard: not
      // believed taken, and asked for again after a moment.
      rig.asking(async);
      rig.native.lost!('focus');
      rig.native.answers(async);
      expect(rig.held.taken, isFalse);
      expect(rig.native.takes, 2);
      async.elapse(AndroidHeldMouse.soon);
      expect(rig.native.takes, 3);
      expect(rig.held.taken, isTrue);
      // What came before a request that was given up says nothing later.
      rig.held.word(_desk);
      rig.asking(async);
      rig.native.buttons!(1);
      rig.held.word(_desk);
      rig.native.answers(async);
      rig.game(async);
      expect(rig.held.taken, isTrue);
      expect(rig.held.down, 0);
      expect(rig.sent, ['right ^']);
      rig.held.dispose();
    });
  });

  test('A press goes on across each change: never let go of by the change, '
      'never pressed twice, and let go of when the mouse says so', () {
    fakeAsync((async) {
      final rig = _Rig();
      // The left button is down on the ordinary pointer when the game hides
      // its cursor. Android cancels the press as it gives the pointer.
      rig.native.waiting = Completer<void>();
      rig.held.word(_game);
      rig.press(1);
      expect(
        rig.held.cancelled(() => fail('nothing is being taken yet')),
        isFalse,
      );
      async.elapse(AndroidHeldMouse.settle);
      expect(rig.held.cancelled(() => 1), isTrue);
      // A side button is down too: Android gives that as a key, not a press.
      rig.carried = 8;
      rig.native.answers(async);
      expect(rig.held.taken, isTrue);
      expect(rig.held.down, 9);
      expect(rig.sent, isEmpty, reason: 'the press goes on in the capture');
      // The captured mouse's first event says both are still down.
      rig.native.buttons!(9);
      expect(rig.sent, isEmpty);
      rig.native.buttons!(8);
      rig.native.buttons!(10);
      expect(rig.sent, ['left ^', 'right v']);
      // The game shows its cursor with the right button still down. A side
      // button would show no release afterwards: let go of now. The right one
      // stays down, as on the desktop.
      rig.held.word(_desk);
      expect(rig.sent, ['left ^', 'right v', 'x1 ^']);
      expect(rig.held.down, 2);
      // Android gives the held button as a new press with the next movement:
      // the same press, not another one.
      rig.press(2);
      expect(rig.held.adopt([_down('right')]), isEmpty);
      expect(rig.held.down, 0);
      // From here it is the ordinary pointer's: a later press is a press.
      final next = [_down('right')];
      expect(rig.held.adopt(next), same(next));
      expect(rig.sent, ['left ^', 'right v', 'x1 ^']);
      rig.held.dispose();
    });
  });

  test('A button let go of while Android had the pointer on its way is let '
      'go of on the desktop with the first event that shows it', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.game(async);
      rig.native.buttons!(1);
      expect(rig.sent, ['left v']);
      rig.held.word(_desk);
      expect(rig.sent, ['left v'], reason: 'it may still be down');
      // A wheel step says nothing of the buttons.
      rig.held.pointer(press: false, buttons: null, contact: false);
      expect(rig.sent, ['left v']);
      // The pointer moves with no button down.
      rig.hover();
      expect(rig.sent, ['left v', 'left ^']);
      expect(rig.held.down, 0);

      // The other way: down when the capture began, up before its first event.
      rig.asking(async, buttons: 2);
      expect(rig.held.cancelled(() => 2), isTrue);
      rig.native.answers(async);
      rig.native.buttons!(0);
      expect(rig.sent, ['left v', 'left ^', 'right ^']);
      // Android's cancel of a press while nothing is being taken is the
      // ordinary pointer's to answer.
      rig.held.word(_desk);
      expect(rig.held.cancelled(() => fail('taken over')), isFalse);
      rig.held.dispose();
    });
  });

  test('Back gives the pointer back until the next press on the picture, or '
      'until the application takes movement anew', () {
    fakeAsync((async) {
      final rig = _Rig();
      expect(rig.held.back(), isFalse, reason: 'nothing taken: Back is Back');
      rig.game(async);
      expect(rig.held.back(), isTrue);
      expect(rig.native.calls, ['take', 'letGo']);
      expect(rig.held.back(), isFalse);
      // Moving the mouse does not take it again: it must reach the menu.
      rig.hover();
      rig.held.word(_game);
      rig.held.sync();
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.takes, 1);
      rig.press(1);
      async.flushMicrotasks();
      expect(rig.native.takes, 2);
      expect(rig.held.taken, isTrue);
      // Back again, then the game shows its cursor and hides it again.
      expect(rig.held.back(), isTrue);
      rig.held.word(_desk);
      rig.game(async);
      expect(rig.native.takes, 3);
      rig.held.dispose();
    });
  });

  test('Back with a button held: that press is not one that takes the pointer '
      'again', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.game(async);
      rig.native.buttons!(1);
      expect(rig.held.back(), isTrue);
      // The ordinary pointer's first word is that the button is down.
      rig.press(1);
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.takes, 1);
      expect(rig.held.adopt([_down('left')]), isEmpty);
      expect(rig.sent, ['left v'], reason: 'still the one press');
      // Let go of, and pressed anew.
      rig.hover();
      rig.press(1);
      async.flushMicrotasks();
      expect(rig.native.takes, 2);
      rig.held.dispose();
    });
  });

  test('A finger or a pen gives the pointer back until the mouse is used '
      'again', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.game(async);
      rig.held.touched();
      expect(rig.native.calls, ['take', 'letGo']);
      // The Host says the same again, and the hand is still on the glass
      // while the mouse is nudged: nothing is taken.
      rig.held.word(_game);
      rig.held.sync();
      rig.hover(contact: true);
      async.flushMicrotasks();
      expect(rig.native.takes, 1);
      rig.hover();
      async.flushMicrotasks();
      expect(rig.native.takes, 2);
      // After Back a finger changes nothing: a press is still what it takes.
      expect(rig.held.back(), isTrue);
      rig.held.touched();
      rig.hover();
      async.flushMicrotasks();
      expect(rig.native.takes, 2);
      rig.press(1);
      async.flushMicrotasks();
      expect(rig.native.takes, 3);
      rig.held.dispose();
    });
  });

  test('A menu, a dialog, a resize or another app end it, and it comes back '
      'by itself when they are gone', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.game(async);
      rig.native.buttons!(1);
      rig.owned = false;
      rig.held.sync();
      expect(rig.native.calls, ['take', 'letGo']);
      expect(rig.held.taken, isFalse);
      // The desktop let go of everything when the session gave its input back.
      rig.held.forget();
      rig.hover();
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.takes, 1, reason: 'not while something else has it');
      expect(rig.sent, ['left v'], reason: 'nothing is down there any more');
      rig.owned = true;
      rig.held.sync();
      async.flushMicrotasks();
      expect(rig.native.takes, 2);
      expect(rig.held.taken, isTrue);
      rig.held.dispose();
    });
  });

  test('Android taking the pointer back: asked again after a moment, at once '
      'on a press', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.game(async);
      rig.native.lost!('focus');
      expect(rig.held.taken, isFalse);
      expect(rig.changes, 2);
      expect(rig.native.letGoes, 0, reason: 'Android has it already');
      for (var i = 0; i < 20; i++) {
        rig.hover();
      }
      async.flushMicrotasks();
      expect(rig.native.takes, 1, reason: 'not at once: no tight loop');
      async.elapse(AndroidHeldMouse.soon);
      expect(rig.native.takes, 2);
      expect(rig.held.taken, isTrue);
      rig.native.lost!('focus');
      rig.press(1);
      async.flushMicrotasks();
      expect(rig.native.takes, 3, reason: 'a press does not wait');
      rig.held.dispose();
    });
  });

  test('A break: the Host lets go, and nothing is taken before it says how '
      'the pointer stands again', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.game(async);
      rig.native.buttons!(3);
      rig.held.broken();
      expect(rig.native.calls, ['take', 'letGo']);
      expect(rig.held.down, 0);
      rig.held.sync();
      rig.hover();
      rig.press(1);
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.takes, 1, reason: 'the old word says nothing now');
      expect(rig.sent, ['left v', 'right v'], reason: 'the Host let them go');
      rig.held.word(_game);
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.takes, 1, reason: 'whether it stands is open again');
      rig.game(async);
      expect(rig.native.takes, 2);
      rig.held.dispose();
    });
  });

  test('The mouse is unplugged: nothing of it stays down, and the next mouse '
      'is taken again', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.game(async);
      rig.native.buttons!(1 | 16);
      rig.held.unplugged();
      expect(rig.native.calls, ['take', 'letGo']);
      expect(rig.sent, ['left v', 'x2 v', 'x2 ^', 'left ^']);
      expect(rig.held.down, 0);
      rig.held.sync();
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.takes, 1);
      rig.hover();
      async.flushMicrotasks();
      expect(rig.native.takes, 2);
      rig.held.dispose();
    });
  });

  test('A refusal changes nothing for the mouse and is told; it is asked '
      'again later, each time later, and at once on a press', () {
    fakeAsync((async) {
      final rig = _Rig()..native.answer = HeldMouseAnswer.refused;
      rig.asking(async, buttons: 1);
      expect(rig.held.cancelled(() => 1), isTrue);
      rig.native.answers(async);
      expect(rig.held.taken, isFalse);
      expect(rig.refusals, 1);
      expect(rig.changes, 0);
      expect(rig.records, [(39, true, 3), (40, false, 1)]);
      // The press Android cancelled meanwhile is still the desktop's: the
      // next event shows whether it is down.
      expect(rig.held.down, 1);
      rig.hover();
      expect(rig.sent, ['left ^']);
      for (var i = 0; i < 50; i++) {
        rig.hover();
      }
      async.flushMicrotasks();
      expect(rig.native.takes, 1);
      async.elapse(AndroidHeldMouse.later);
      expect(rig.native.takes, 2);
      async.elapse(AndroidHeldMouse.later);
      expect(rig.native.takes, 2, reason: 'the second wait is twice as long');
      async.elapse(AndroidHeldMouse.later);
      expect(rig.native.takes, 3);
      rig.press(1);
      async.flushMicrotasks();
      expect(rig.native.takes, 4);
      // However often: never more than once in the longest wait.
      async.elapse(const Duration(minutes: 10));
      final before = rig.native.takes;
      async.elapse(AndroidHeldMouse.longest);
      expect(rig.native.takes, before + 1);
      expect(rig.records.where((r) => r.$1 == 40), [(40, false, 1)]);
      // Android gives it after all.
      rig.native.answer = HeldMouseAnswer.taken;
      async.elapse(AndroidHeldMouse.longest);
      expect(rig.held.taken, isTrue);
      expect(rig.records.where((r) => r.$1 == 40), [
        (40, false, 1),
        (40, true, 0),
      ]);
      rig.held.dispose();
    });
  });

  test('A request Android was not asked (no focus yet) is no refusal: tried '
      'again soon, and nobody is told', () {
    fakeAsync((async) {
      final rig = _Rig()..native.answer = HeldMouseAnswer.notNow;
      rig.game(async);
      expect(rig.refusals, 0);
      expect(rig.records.where((r) => r.$1 == 40), isEmpty);
      rig.native.answer = HeldMouseAnswer.taken;
      async.elapse(AndroidHeldMouse.soon);
      expect(rig.native.takes, 2);
      expect(rig.held.taken, isTrue);
      rig.held.dispose();
    });
  });

  test('An answer that comes after the pointer was given back counts for '
      'nothing', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.asking(async);
      rig.held.word(_desk);
      expect(rig.native.calls, ['take', 'letGo']);
      rig.native.answers(async);
      expect(rig.held.taken, isFalse);
      expect(rig.changes, 0);
      // Taken while something else got the input: given back at once.
      rig.asking(async);
      rig.owned = false;
      rig.native.answers(async);
      expect(rig.native.calls, ['take', 'letGo', 'take', 'letGo']);
      expect(rig.held.taken, isFalse);
      rig.held.dispose();
    });
  });

  test('A touchpad that cannot be read is given back and left alone; a mouse '
      'is still taken', () {
    fakeAsync((async) {
      final rig = _Rig()..pad = true;
      rig.game(async);
      expect(rig.held.taken, isTrue);
      rig.native.lost!('touchpad');
      expect(rig.held.taken, isFalse);
      expect(rig.refusals, 1);
      expect(rig.records.last, (40, false, 2));
      rig.hover();
      rig.press(1);
      rig.held.sync();
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.takes, 1, reason: 'it works as Android\'s pointer');
      rig.pad = false;
      rig.hover();
      async.flushMicrotasks();
      expect(rig.native.takes, 2);
      rig.held.dispose();
    });
  });

  test('The record has the Host\'s word when it is new, and no more than '
      'the first of them', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.held.word(_desk);
      rig.held.word(_desk);
      rig.held.word(const PointerStanding(device: false, movement: false));
      rig.held.word(_game);
      expect(rig.records.where((r) => r.$1 == 39), [
        (39, true, 1),
        (39, true, 0),
        (39, true, 3),
      ]);
      for (var i = 0; i < 40; i++) {
        rig.held.word(i.isEven ? _desk : _game);
      }
      expect(
        rig.records.where((r) => r.$1 == 39),
        hasLength(AndroidHeldMouse.recordedWords),
      );
      rig.held.dispose();
    });
  });

  test('A new session begins with nothing of the one before', () {
    fakeAsync((async) {
      final rig = _Rig();
      rig.held.seen(() => true);
      rig.game(async);
      rig.native.buttons!(1);
      rig.held.reset();
      expect(rig.native.calls, ['take', 'letGo']);
      expect(rig.sent, ['left v'], reason: 'that session is over');
      expect(rig.held.asked, isFalse);
      rig.hover();
      rig.held.sync();
      async.elapse(const Duration(minutes: 1));
      expect(rig.native.takes, 1, reason: 'no word of the new Host yet');
      rig.held.dispose();
      expect(rig.native.calls.last, 'dispose');
    });
  });
}
