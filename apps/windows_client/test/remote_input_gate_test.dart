import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/remote_input_gate.dart';

Map<String, dynamic> key(int vk, bool down) => {
  'type': 'input',
  'event': 'key',
  'vk': vk,
  'scan': vk,
  'down': down,
};
const reset = <String, dynamic>{'type': 'input.reset'};

class InputFixture {
  final sent = <Map<String, dynamic>>[];
  final completion = Completer<bool>();
  var enabled = true, blocked = 0, prepares = 0;
  late final gate = RemoteInputGate(
    send: (event) => sent.add(Map<String, dynamic>.from(event)),
    preparePaste: () {
      prepares++;
      return completion.future;
    },
    pasteEnabled: () => enabled,
    onPasteBlocked: () => blocked++,
    pasteTimeout: const Duration(milliseconds: 250),
  );
  void beginPaste() {
    gate.add(key(0x11, true));
    gate.add(key(0x56, true));
  }

  void releaseKeys() {
    gate.add(key(0x56, false));
    gate.add(key(0x11, false));
  }

  void finish([bool success = true]) {
    if (!completion.isCompleted) completion.complete(success);
  }
}

void main() {
  testWidgets('immediate paste: Shift+Insert waits for publication ACK', (
    tester,
  ) async {
    final f = InputFixture();
    f.gate.add(key(0xa1, true));
    final insert = key(0x2d, true)..['extended'] = true;
    f.gate.add(insert);
    f.gate.add(key(0x2d, false)..['extended'] = true);
    f.gate.add(key(0xa1, false));
    expect(f.prepares, 1);
    expect(f.sent, [key(0xa1, true), reset]);
    await tester.pump(const Duration(milliseconds: 200));
    expect(f.sent.any((event) => event['vk'] == 0x2d), isFalse);
    f.finish();
    await tester.pump();
    expect(f.sent, [
      key(0xa1, true),
      reset,
      key(0xa1, true),
      insert,
      key(0x2d, false)..['extended'] = true,
      key(0xa1, false),
    ]);
    expect(f.blocked, 0);
    expect(f.gate.preparingPaste, isFalse);
  });

  for (final end in ['failure', 'timeout', 'permission', 'reset']) {
    testWidgets('immediate paste: Shift+Insert drops late ACK after $end', (
      tester,
    ) async {
      final f = InputFixture();
      f.gate.add(key(0x10, true));
      f.gate.add(key(0x2d, true));
      f.gate.add(key(0x2d, false));
      f.gate.add(key(0x10, false));
      if (end == 'timeout') {
        await tester.pump(const Duration(milliseconds: 251));
      }
      if (end == 'permission') f.enabled = false;
      if (end == 'reset') f.gate.add(Map.from(reset));
      f.finish(end != 'failure');
      await tester.pump();
      expect(f.prepares, 1);
      expect(f.sent.any((event) => event['vk'] == 0x2d), isFalse);
      expect(f.gate.preparingPaste, isFalse);
      expect(f.blocked, end == 'reset' ? 0 : 1);
      expect(f.sent.last, reset);
    });
  }

  testWidgets('immediate paste: non-paste input keeps its existing path', (
    tester,
  ) async {
    final f = InputFixture();
    f.gate.add(key(0x2d, true)); // Insert.
    f.gate.add(key(0x2d, false));
    f.gate.add(key(0x11, true)); // Ctrl+Insert is Copy.
    f.gate.add(key(0x2d, true));
    f.gate.add(key(0x2d, false));
    f.gate.add(key(0x11, false));
    f.gate.add(key(0x12, true)); // Alt+Shift+Insert is application input.
    f.gate.add(key(0x10, true));
    f.gate.add(key(0x2d, true));
    final rightClick = {
      'type': 'input',
      'event': 'button',
      'button': 'right',
      'down': true,
    };
    f.gate.add(rightClick);
    expect(f.prepares, 0);
    expect(f.sent.last, rightClick);
    f.gate.reset();
    f.sent.clear();
    f.enabled = false;
    f.gate.add(key(0x10, true));
    f.gate.add(key(0x2d, true));
    f.gate.add(key(0x2d, false));
    f.gate.add(key(0x10, false));
    expect(f.prepares, 0);
    expect(f.sent, [
      key(0x10, true),
      key(0x2d, true),
      key(0x2d, false),
      key(0x10, false),
    ]);
    f.gate.reset();
    f.finish();
    await tester.pump();
  });

  testWidgets(
    'a modal block keeps the paste and what followed it, and releases its keys',
    (tester) async {
      final f = InputFixture();
      f.beginPaste();
      f.gate.add(key(0x41, true));
      f.gate.setClipboardBlocked(true);
      f.gate.add(key(0x42, true));
      f.releaseKeys();
      expect(f.gate.preparingPaste, isTrue);
      f.finish();
      await tester.pump();
      expect(f.sent, [
        key(0x11, true),
        reset,
        key(0x11, true),
        key(0x56, true),
        key(0x41, true),
        reset,
      ]);
      expect(f.blocked, 0);
      expect(f.gate.preparingPaste, isFalse);
      f.gate.setClipboardBlocked(false);
      f.gate.add(key(0x56, true));
      expect(
        f.prepares,
        1,
        reason: 'a swallowed Ctrl-up cannot leave a stale modifier',
      );
    },
  );

  testWidgets(
    'a held Ctrl+V repeats while the paste waits, and still pastes once',
    (tester) async {
      final f = InputFixture();
      f.beginPaste();
      // More repeats than the queue holds.
      for (var n = 0; n < 200; n++) {
        f.gate.add(key(0x56, true));
        f.gate.add(key(0x11, true));
      }
      expect(f.gate.queuedPackets, 2);
      f.gate.add(key(0x56, false));
      // Pressed again: that is a second paste. A held letter types on.
      f.gate.add(key(0x56, true));
      f.gate.add(key(0x56, true));
      f.gate.add(key(0x56, false));
      f.gate.add(key(0x11, false));
      f.gate.add(key(0x41, true));
      f.gate.add(key(0x41, true));
      f.gate.add(key(0x41, false));
      f.sent.clear();
      f.finish();
      await tester.pump();
      expect(f.blocked, 0);
      expect(f.sent, [
        key(0x11, true),
        key(0x56, true),
        key(0x56, false),
        key(0x56, true),
        key(0x56, false),
        key(0x11, false),
        key(0x41, true),
        key(0x41, true),
        key(0x41, false),
      ]);
    },
  );

  testWidgets(
    'a modifier still held when the block ends is held in the desktop again',
    (tester) async {
      final f = InputFixture();
      f.beginPaste();
      f.gate.setClipboardBlocked(true);
      // Ctrl stays down; Shift is pressed meanwhile, V let go of.
      f.gate.add(key(0x56, false));
      f.gate.add(key(0x10, true));
      f.finish();
      await tester.pump();
      f.sent.clear();
      f.gate.setClipboardBlocked(false);
      expect(f.sent, [key(0x11, true), key(0x10, true)]);
      f.gate.add(key(0x25, true));
      f.gate.add(key(0x10, false));
      f.gate.add(key(0x11, false));
      expect(f.sent.skip(2), [
        key(0x25, true),
        key(0x10, false),
        key(0x11, false),
      ]);
      // Nothing held: the end of a block says nothing to the desktop.
      f.sent.clear();
      f.gate.setClipboardBlocked(true);
      f.gate.setClipboardBlocked(false);
      expect(f.sent, isEmpty);
    },
  );

  for (final revoked in ['reset', 'permission', 'failure']) {
    testWidgets('a modal block never preserves paste after $revoked', (
      tester,
    ) async {
      final f = InputFixture();
      f.beginPaste();
      f.gate.setClipboardBlocked(true);
      if (revoked == 'reset') f.gate.add(Map.from(reset));
      if (revoked == 'permission') f.enabled = false;
      f.finish(revoked != 'failure');
      await tester.pump();
      expect(f.sent.any((event) => event['vk'] == 0x56), isFalse);
      expect(f.gate.preparingPaste, isFalse);
    });
  }

  testWidgets(
    'blocked native Escape cancels while other input remains blocked',
    (tester) async {
      var cancels = 0, settled = 0;
      final sent = <Map<String, dynamic>>[];
      final completion = Completer<bool>();
      final gate = RemoteInputGate(
        send: sent.add,
        preparePaste: () => completion.future,
        pasteEnabled: () => true,
        onPasteBlocked: () {},
        onPasteSettled: () => settled++,
        onBlockedEscape: () => cancels++,
      );
      gate.add(key(0x11, true));
      gate.add(key(0x56, true));
      gate.setClipboardBlocked(true);
      gate.add(key(0x1b, true));
      gate.add(key(0x1b, false));
      gate.add({'type': 'input', 'event': 'button', 'down': true});
      expect(cancels, 1);
      expect(
        gate.preparingPaste,
        isFalse,
        reason: 'Escape revokes immediately, before cancellation can race a success',
      );
      completion.complete(true);
      await tester.pump();
      expect(settled, 1);
      expect(
        sent.any((event) => event['vk'] == 0x56 || event['event'] == 'button'),
        isFalse,
      );
    },
  );

  testWidgets(
    'file copy must finish before replaying Ctrl+V and its releases in order',
    (tester) async {
      final f = InputFixture();
      f.beginPaste();
      f.releaseKeys();
      expect(f.prepares, 1);
      expect(f.sent, [key(0x11, true), reset]);
      await tester.pump(const Duration(milliseconds: 200));
      expect(f.sent.any((event) => event['vk'] == 0x56), isFalse);
      f.finish();
      await tester.pump();
      expect(f.sent, [
        key(0x11, true),
        reset,
        key(0x11, true),
        key(0x56, true),
        key(0x56, false),
        key(0x11, false),
      ]);
      expect(f.blocked, 0);
    },
  );

  testWidgets('failed copy drops queued paste and releases all remote input', (
    tester,
  ) async {
    final f = InputFixture();
    f.beginPaste();
    f.releaseKeys();
    f.finish(false);
    await tester.pump();
    expect(f.sent, [key(0x11, true), reset, reset]);
    expect(f.blocked, 1);
    expect(f.sent.any((event) => event['vk'] == 0x56), isFalse);
  });

  group('a refused paste with the hand still on the keys', () {
    /// One answer for each paste, in order.
    (RemoteInputGate, List<Map<String, dynamic>>, List<int>) asking(
      List<bool> answers,
    ) {
      final sent = <Map<String, dynamic>>[], counts = [0, 0];
      return (
        RemoteInputGate(
          send: (event) => sent.add(Map<String, dynamic>.from(event)),
          preparePaste: () async => answers[counts[0]++],
          pasteEnabled: () => true,
          onPasteBlocked: () => counts[1]++,
        ),
        sent,
        counts,
      );
    }

    for (final (name, modifier, paste) in [
      ('Ctrl+V', 0xa2, 0x56),
      ('Shift+Insert', 0xa0, 0x2d),
    ]) {
      testWidgets('$name: the next press is a paste again and no letter, and '
          'the repeats of the held key ask nothing', (tester) async {
        final (gate, sent, counts) = asking([false, true]);
        gate.add(key(modifier, true));
        gate.add(key(paste, true));
        await tester.pump();
        // Down in the desktop again, as it is on the keyboard.
        final refused = [
          key(modifier, true),
          reset,
          reset,
          key(modifier, true),
        ];
        expect(sent, refused);
        for (var n = 0; n < 5; n++) {
          gate.add(key(paste, true));
        }
        gate.add(key(paste, false));
        await tester.pump();
        expect(sent, refused);
        expect(counts, [1, 1]);
        gate.add(key(paste, true));
        gate.add(key(paste, false));
        gate.add(key(modifier, false));
        await tester.pump();
        expect(counts, [2, 1]);
        expect(sent.skip(refused.length), [
          reset,
          key(modifier, true),
          key(paste, true),
          key(paste, false),
          key(modifier, false),
        ]);
      });
    }

    testWidgets('another key belongs to the held Ctrl, and what was typed '
        'after the refused paste stays out', (tester) async {
      final (gate, sent, counts) = asking([false]);
      gate.add(key(0x11, true));
      gate.add(key(0x56, true));
      gate.add(key(0x56, false));
      gate.add(key(0x41, true));
      gate.add(key(0x41, false));
      await tester.pump();
      expect(sent, [key(0x11, true), reset, reset, key(0x11, true)]);
      gate.add(key(0x43, true));
      gate.add(key(0x43, false));
      gate.add(key(0x11, false));
      expect(sent.skip(4), [
        key(0x43, true),
        key(0x43, false),
        key(0x11, false),
      ]);
      expect(counts, [1, 1]);
    });

    testWidgets('while a transfer blocks the input, the held key follows with '
        'the end of the block, once', (tester) async {
      final f = InputFixture();
      f.beginPaste();
      f.gate.setClipboardBlocked(true);
      f.finish(false);
      await tester.pump();
      expect(f.sent, [key(0x11, true), reset, reset]);
      f.gate.setClipboardBlocked(false);
      expect(f.sent.skip(3), [key(0x11, true)]);
    });

    testWidgets('the focus is gone: nothing is held any more', (tester) async {
      final (gate, sent, counts) = asking([false]);
      gate.add(key(0x11, true));
      gate.add(key(0x56, true));
      await tester.pump();
      gate.add(Map.from(reset));
      sent.clear();
      gate.add(key(0x56, true));
      gate.add(key(0x56, false));
      expect(sent, [key(0x56, true), key(0x56, false)]);
      expect(counts, [1, 1]);
    });
  });

  testWidgets(
    'timeout cannot flush late file completion into a remote desktop',
    (tester) async {
      final f = InputFixture();
      f.beginPaste();
      f.releaseKeys();
      await tester.pump(const Duration(milliseconds: 251));
      expect(f.blocked, 1);
      final afterTimeout = List<Map<String, dynamic>>.from(f.sent);
      f.finish();
      await tester.pump();
      expect(f.sent, afterTimeout);
      expect(f.sent.any((event) => event['vk'] == 0x56), isFalse);
    },
  );

  testWidgets('focus loss or revocation resets ownership before late success', (
    tester,
  ) async {
    final f = InputFixture();
    f.beginPaste();
    f.releaseKeys();
    f.enabled = false;
    f.gate.add(Map.from(reset));
    final afterReset = List<Map<String, dynamic>>.from(f.sent);
    f.finish();
    await tester.pump();
    expect(f.sent, afterReset);
    expect(f.sent.any((event) => event['vk'] == 0x56), isFalse);
    expect(
      f.blocked,
      0,
      reason: 'an explicit ownership reset is not a failed paste',
    );
  });

  testWidgets(
    'permission changed during copy blocks replay even without an explicit reset',
    (tester) async {
      final f = InputFixture();
      f.beginPaste();
      f.releaseKeys();
      f.enabled = false;
      f.finish();
      await tester.pump();
      expect(f.blocked, 1);
      expect(f.sent.last, reset);
      expect(f.sent.any((event) => event['vk'] == 0x56), isFalse);
    },
  );

  testWidgets(
    '128 queued events are bounded and overflow discards the entire pending paste',
    (tester) async {
      final f = InputFixture();
      f.beginPaste();
      // Initial replay contains the saved Ctrl-down and V-down (two events).
      for (var i = 0; i < 126; i++) {
        f.gate.add({'type': 'input', 'event': 'wheel', 'delta': i});
      }
      expect(f.blocked, 0);
      f.gate.add({'type': 'input', 'event': 'wheel', 'delta': 127});
      expect(f.blocked, 1);
      // Ctrl is still held down.
      expect(f.sent, [key(0x11, true), reset, reset, key(0x11, true)]);
      final afterOverflow = List<Map<String, dynamic>>.from(f.sent);
      f.finish();
      await tester.pump();
      expect(f.sent, afterOverflow);
    },
  );

  testWidgets(
    'pointer moves while a paste waits keep one place each between buttons and keys, so the paste survives',
    (tester) async {
      final f = InputFixture();
      f.beginPaste();
      final before = f.sent.length;
      // Moves arrive up to every 4 ms: 300 are a little over a second.
      for (var i = 0; i < 300; i++) {
        f.gate.add({'type': 'input', 'event': 'move', 'x': i / 1000, 'y': 0.5});
      }
      final press = {
        'type': 'input',
        'event': 'button',
        'button': 'left',
        'down': true,
      };
      f.gate.add(press);
      for (var i = 0; i < 300; i++) {
        f.gate.add({'type': 'input', 'event': 'move', 'x': 0.5, 'y': i / 1000});
      }
      expect(f.blocked, 0);
      f.finish();
      await tester.pump();
      expect(f.blocked, 0);
      expect(f.sent.sublist(before), [
        key(0x11, true),
        key(0x56, true),
        {'type': 'input', 'event': 'move', 'x': 299 / 1000, 'y': 0.5},
        press,
        {'type': 'input', 'event': 'move', 'x': 0.5, 'y': 299 / 1000},
      ]);
    },
  );

  testWidgets(
    'relative moves while a paste waits add up within the relay bound, a move that cancels out is not sent, and tracks stay apart',
    (tester) async {
      Map<String, dynamic> relative(int dx, int dy) => {
        'type': 'input',
        'event': 'moveRelative',
        'dx': dx,
        'dy': dy,
      };
      Map<String, dynamic> onTrack(double x, String track) => {
        'type': 'input',
        'event': 'move',
        'x': x,
        'y': 0.5,
        'track': track,
      };
      final f = InputFixture();
      f.beginPaste();
      final before = f.sent.length;
      for (var i = 0; i < 200; i++) {
        f.gate.add(relative(3, -2));
      }
      f.gate.add(onTrack(0.1, 'a'));
      f.gate.add(onTrack(0.2, 'b'));
      f.gate.add(onTrack(0.3, 'b'));
      f.gate.add(relative(16000, 0));
      // Over the relay's 16384: kept apart. Then back again: nothing to send.
      f.gate.add(relative(1000, 0));
      f.gate.add(relative(-1000, 0));
      f.gate.add(key(0x41, true));
      expect(f.blocked, 0);
      f.finish();
      await tester.pump();
      expect(f.sent.sublist(before), [
        key(0x11, true),
        key(0x56, true),
        relative(600, -400),
        onTrack(0.1, 'a'),
        onTrack(0.3, 'b'),
        relative(16000, 0),
        key(0x41, true),
      ]);
    },
  );

  testWidgets(
    'a pen that hovers or draws while a paste waits keeps one frame for each run, so the paste survives',
    (tester) async {
      Map<String, dynamic> pen(String phase, double x, {double? pressure}) => {
        'type': 'input',
        'event': 'pen',
        'phase': phase,
        'x': x,
        'y': 0.5,
        'pressure': ?pressure,
      };
      final f = InputFixture();
      f.beginPaste();
      final before = f.sent.length;
      // A pen gives a frame up to every 8 ms while it hovers and more while
      // it draws: 300 and 300 are some seconds.
      for (var i = 0; i < 300; i++) {
        f.gate.add(pen('hover', i / 1000));
      }
      f.gate.add(pen('down', 0.3, pressure: 0.4));
      for (var i = 0; i < 300; i++) {
        f.gate.add(pen('move', 0.3 + i / 1000, pressure: 0.5));
      }
      f.gate.add(pen('up', 0.6));
      // Two that go down in a row are two: only a run of the same kind merges.
      f.gate.add(pen('down', 0.6, pressure: 0.4));
      f.gate.add(pen('down', 0.61, pressure: 0.4));
      f.gate.add(pen('up', 0.61));
      f.gate.add(pen('up', 0.62));
      f.gate.add(pen('hover', 0.7));
      f.gate.add(pen('out', 0.7));
      f.gate.add(pen('out', 0.71));
      f.gate.add(pen('cancel', 0.7));
      f.gate.add(pen('cancel', 0.71));
      // A mouse move between two hovers keeps them apart.
      f.gate.add(pen('hover', 0.8));
      f.gate.add({'type': 'input', 'event': 'move', 'x': 0.1, 'y': 0.1});
      f.gate.add(pen('hover', 0.9));
      expect(f.blocked, 0);
      f.finish();
      await tester.pump();
      expect(f.blocked, 0);
      expect(f.sent.sublist(before), [
        key(0x11, true),
        key(0x56, true),
        pen('hover', 299 / 1000),
        pen('down', 0.3, pressure: 0.4),
        pen('move', 0.3 + 299 / 1000, pressure: 0.5),
        pen('up', 0.6),
        pen('down', 0.6, pressure: 0.4),
        pen('down', 0.61, pressure: 0.4),
        pen('up', 0.61),
        pen('up', 0.62),
        pen('hover', 0.7),
        pen('out', 0.7),
        pen('out', 0.71),
        pen('cancel', 0.7),
        pen('cancel', 0.71),
        pen('hover', 0.8),
        {'type': 'input', 'event': 'move', 'x': 0.1, 'y': 0.1},
        pen('hover', 0.9),
      ]);
    },
  );

  testWidgets(
    'a new paste generation is never flushed by the old preparation result',
    (tester) async {
      final completions = [Completer<bool>(), Completer<bool>()],
          sent = <Map<String, dynamic>>[];
      var prepares = 0, blocked = 0;
      final gate = RemoteInputGate(
        send: (event) => sent.add(Map.from(event)),
        preparePaste: () => completions[prepares++].future,
        pasteEnabled: () => true,
        onPasteBlocked: () => blocked++,
      );
      gate.add(key(0x11, true));
      gate.add(key(0x56, true));
      gate.add(Map.from(reset));
      gate.add(key(0x11, true));
      gate.add(key(0x56, true));
      gate.add(key(0x56, false));
      gate.add(key(0x11, false));
      final before = List<Map<String, dynamic>>.from(sent);
      completions[0].complete(true);
      await tester.pump();
      expect(sent, before);
      completions[1].complete(true);
      await tester.pump();
      expect(sent.skip(before.length), [
        key(0x11, true),
        key(0x56, true),
        key(0x56, false),
        key(0x11, false),
      ]);
      expect(blocked, 0);
    },
  );

  testWidgets(
    'disabled sharing and non-paste shortcuts never capture clipboard content',
    (tester) async {
      final f = InputFixture()..enabled = false;
      f.beginPaste();
      f.releaseKeys();
      expect(f.prepares, 0);
      expect(f.sent, [
        key(0x11, true),
        key(0x56, true),
        key(0x56, false),
        key(0x11, false),
      ]);
      f.enabled = true;
      f.sent.clear();
      f.gate.add(key(0x12, true));
      f.gate.add(key(0x11, true));
      f.gate.add(key(0x56, true));
      expect(f.prepares, 0);
      expect(f.sent.last, key(0x56, true));
      f.gate.reset();
      f.finish();
      await tester.pump();
    },
  );

  testWidgets(
    'input events are snapshotted and an ownership reset during replay stops remaining keys',
    (tester) async {
      final completion = Completer<bool>(), sent = <Map<String, dynamic>>[];
      late RemoteInputGate gate;
      gate = RemoteInputGate(
        send: (event) {
          sent.add(Map.from(event));
          if (event['vk'] == 0x56 && event['down'] == true) gate.reset();
        },
        preparePaste: () => completion.future,
        pasteEnabled: () => true,
        onPasteBlocked: () {},
      );
      gate.add(key(0x11, true));
      final down = key(0x56, true);
      gate.add(down);
      down['vk'] = 0x41;
      gate.add(key(0x56, false));
      gate.add(key(0x11, false));
      completion.complete(true);
      await tester.pump();
      expect(sent.last, key(0x56, true));
      expect(sent.any((event) => event['vk'] == 0x41), isFalse);
      expect(
        sent.any((event) => event['vk'] == 0x56 && event['down'] == false),
        isFalse,
      );
    },
  );
}
