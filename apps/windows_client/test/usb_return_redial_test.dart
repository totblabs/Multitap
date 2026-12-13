// Real RemoteSession redial and UsbSession with memory sockets and captures.
// No native USB operations, OS device enumeration or wall-clock sleeps.
import 'dart:async';
import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/usb_redirection.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/session_panels.dart';

import 'remote_session_test.dart' show SessionSocket;
import 'session_recovery_test.dart' show RecoveryMedia, connected;
import 'usb_redirection_test.dart' show FakeBackend, FakeSocket, hex, ready;

const _id = 'qa-session';
Uri _url(String path) =>
    Uri.parse('wss://fixture.invalid/api/v1/sessions/$_id$path');

// The protocol fixture's mass-storage descriptor, independent of working dir.
UsbLocalDevice _device(String id, {bool busy = false, String? otherWindow}) =>
    UsbLocalDevice(
      id: id,
      name: 'Synthetic',
      descriptors: hex(
        '120100020000004034127856000100000001090220000101008032'
        '0904000002080650000705810200020007050202000200',
      ),
      speed: 'high',
      busy: busy,
      otherWindow: otherWindow,
    );

class _Fixture {
  _Fixture(this.tester);
  final WidgetTester tester;
  final backend = FakeBackend();
  final socket = SessionSocket();
  final media = RecoveryMedia();
  final wires = <FakeSocket>[];
  final release = Completer<void>();
  final verification = Completer<int>();
  late final RemoteSession current = RemoteSession(
    connection: BrokerConnection(
      sessionId: _id,
      webSocketUrl: _url(''),
      usbWebSocketUrl: _url('/usb'),
      sessionResume: true,
      resumeGraceMs: 15000,
    ),
    token: 'synthetic',
    media: media,
    dialer: (_, _) async => socket,
    usbFactory: (_, _) {
      final wire = FakeSocket();
      wires.add(wire);
      return UsbSession(
        sessionId: _id,
        url: _url('/usb'),
        token: 'synthetic',
        backend: backend,
        dialer: (_, _) async => wire,
      );
    },
  );

  UsbSession get usb => current.usb!;
  UsbEntry entry(String id) =>
      usb.entries.singleWhere((e) => e.device.id == id);
  int get offers =>
      wires.last.texts.where((row) => row['type'] == 'usb.attach').length;

  Future<void> drain([Duration duration = Duration.zero]) async {
    await tester.pump(duration);
    await tester.pump();
    await tester.pump();
  }

  Future<void> pair() async {
    wires.last.emit({...ready, 'sessionId': _id});
    wires.last.emit({'type': 'usb.status', 'state': 'ready'});
    await drain();
    expect(usb.ready, isTrue);
  }

  Future<void> accept(String id) async {
    expect(entry(id).id, isNotNull);
    wires.last.emit({'type': 'usb.attached', 'device': entry(id).id});
    await drain();
    expect(entry(id).state, UsbEntryState.shared);
  }

  Future<void> start({bool second = false}) async {
    backend.devices = [_device('slow'), if (second) _device('normal')];
    await connected(tester, current, socket);
    socket.incoming.add(
      jsonEncode({
        'type': 'session.resume.token',
        'sessionId': _id,
        'token': 'A' * 43,
        'graceMs': 15000,
        'channelResumeProtocol': 'channel-resume-v1',
      }),
    );
    await drain();
    expect(current.channelResume, isTrue);
    await pair();
    for (final id in ['slow', if (second) 'normal']) {
      expect(usb.share(entry(id)), isNull);
      await drain();
      await accept(id);
    }
    backend.captures.first.releaseGate = release;
    backend.prepared.clear();
  }

  Future<void> reconnect({bool busy = false}) async {
    final previous = usb;
    unawaited(wires.last.incoming.close());
    await drain();
    expect(previous.closed, isTrue);
    expect(previous.recovering, isTrue);
    if (busy) backend.devices = [_device('slow', busy: true)];
    await drain(const Duration(seconds: 1));
    await drain(const Duration(milliseconds: 3999));
    expect(wires, hasLength(1));
    await drain(const Duration(milliseconds: 2));
    expect(
      wires,
      hasLength(2),
      reason: 'Do not block all devices on one release',
    );
    expect(backend.captures.first.released, isFalse);
    await pair();
  }

  // Keep the same follower and confirmation route as the Windows share panel
  // while the real RemoteSession redials its USB channel in the background.
  Future<void> askStop({ValueNotifier<UsbSession?>? replacement}) async {
    tester.view.physicalSize = const Size(1280, 900);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    await tester.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(),
        home: Scaffold(
          body: Center(
            child: SizedBox(
              width: SessionSharePanel.width,
              child: SessionShareFollower(
                session: replacement == null
                    ? current
                    : Listenable.merge([current, replacement]),
                drive: () => null,
                usb: () => replacement?.value ?? current.usb,
                builder: (_, usb) =>
                    SessionSharePanel(usb: usb, initial: SessionShareTab.usb),
              ),
            ),
          ),
        ),
      ),
    );
    await drain();
    final stop = find.byKey(const ValueKey('usb-stop-slow'));
    await tester.ensureVisible(stop);
    await tester.tap(stop);
    await drain();
    await drain(const Duration(milliseconds: 350));
    expect(find.byKey(const Key('usb-stop-confirm')), findsOneWidget);
  }

  Future<void> answerStop({bool confirm = true}) async {
    final key = confirm ? 'usb-stop-confirm-yes' : 'usb-stop-confirm-no';
    await tester.tap(find.byKey(Key(key)));
    await drain();
    await drain(const Duration(milliseconds: 350));
    expect(find.byKey(const Key('usb-stop-confirm')), findsNothing);
    await tester.pumpWidget(const SizedBox.shrink());
  }

  Future<void> close() async {
    if (!release.isCompleted) release.complete();
    if (!verification.isCompleted) verification.complete(1);
    await drain();
    await current.close();
    await media.events.close();
    await drain();
    await backend.changeController.close();
    await backend.handOverController.close();
  }
}

void _case(
  String name,
  Future<void> Function(_Fixture) check, {
  bool second = false,
}) {
  testWidgets(name, (tester) async {
    final f = _Fixture(tester);
    try {
      await f.start(second: second);
      await check(f);
    } finally {
      await f.close();
    }
  });
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  for (final phase in [
    'before redial',
    'before ready',
    'waiting for return',
    'cancel',
  ]) {
    _case('USB disconnect confirmation across redial: $phase', (f) async {
      await f.askStop();
      final previous = f.usb;
      final old = f.wires.single;
      unawaited(old.incoming.close());
      await f.drain();
      expect(previous.recovering, isTrue);
      expect(previous.sharedAtEnd, unorderedEquals(['slow', 'normal']));
      if (phase == 'before redial') {
        await f.answerStop();
        expect(f.wires, hasLength(1));
        expect(previous.sharedAtEnd, ['normal']);
      }
      await f.drain(const Duration(seconds: 1));
      await f.drain(const Duration(milliseconds: 4001));
      expect(f.wires, hasLength(2));
      if (phase == 'before ready') await f.answerStop();
      await f.pair();
      await f.accept('normal');
      expect(f.offers, 1);
      if (phase == 'waiting for return' || phase == 'cancel') {
        await f.answerStop(confirm: phase != 'cancel');
      }
      f.release.complete();
      await f.drain();
      expect(old.texts.where((m) => m['type'] == 'usb.detach'), isEmpty);
      expect(f.backend.captures.first.releaseCalls, 1);
      expect(f.entry('normal').state, UsbEntryState.shared);
      if (phase == 'cancel') {
        expect(f.backend.prepared, ['normal', 'slow']);
        expect(f.offers, 2);
        await f.accept('slow');
      } else {
        expect(f.backend.prepared, ['normal']);
        expect(f.offers, 1);
        expect(f.entry('slow').state, UsbEntryState.available);
      }
      expect(f.usb.resumeNotices, 1);
      expect(f.usb.resumeFailed, isFalse);
    }, second: true);
  }

  for (final phase in ['prepare', 'capture', 'shared', 'manual']) {
    _case('USB disconnect confirmation after automatic $phase', (f) async {
      await f.askStop();
      final old = f.wires.single;
      final oldId = f.entry('slow').id;
      await f.reconnect();
      await f.accept('normal');
      // The same number now belongs to the OTHER device.
      expect(f.entry('normal').id, oldId);
      final gate = Completer<void>();
      final wire = f.wires.last;
      try {
        if (phase == 'prepare') f.backend.prepareGate = gate;
        if (phase == 'capture') f.backend.captureGate = gate;
        f.release.complete();
        await f.drain();
        final slow = f.entry('slow');
        final resumedId = slow.id;
        if (phase == 'prepare') {
          expect(slow.id, isNull);
          expect(slow.state, UsbEntryState.connecting);
        } else if (phase == 'capture') {
          expect(resumedId, isNotNull);
          wire.emit({'type': 'usb.attached', 'device': resumedId});
          await f.drain();
          expect(slow.state, UsbEntryState.connecting);
        } else {
          await f.accept('slow');
        }
        if (phase == 'manual') {
          // A new explicit share, reusing the very same UsbEntry.
          wire.emit({
            'type': 'usb.detach',
            'device': resumedId,
            'reason': 'usb_vm_detached',
          });
          await f.drain();
          expect(f.usb.share(slow), isNull);
          await f.drain();
          await f.accept('slow');
          expect(slow.id, isNot(resumedId));
        }
        await f.answerStop();
        gate.complete();
        await f.drain();
        expect(old.texts.where((m) => m['type'] == 'usb.detach'), isEmpty);
        expect(f.entry('normal').state, UsbEntryState.shared);
        final detaches = wire.texts.where((m) => m['type'] == 'usb.detach');
        if (phase == 'manual') {
          expect(detaches, isEmpty);
          expect(slow.state, UsbEntryState.shared);
          expect(f.backend.captures.last.releaseCalls, 0);
        } else {
          expect(slow.state, UsbEntryState.available);
          if (phase == 'prepare') {
            expect(detaches, isEmpty);
            expect(f.offers, 1);
          } else {
            expect(detaches.single['device'], resumedId);
            expect(detaches.single['reason'], 'usb_user_stopped');
            expect(f.backend.captures.last.releaseCalls, 1);
          }
        }
      } finally {
        if (!gate.isCompleted) gate.complete();
        await f.drain();
      }
    }, second: true);
  }

  _case(
    'USB disconnect confirmation survives a late acceptance and a second redial',
    (f) async {
      await f.askStop();
      await f.reconnect();
      await f.accept('normal');
      f.release.complete();
      await f.drain();
      final middle = f.usb, wire = f.wires.last;
      final device = f.entry('slow').id;
      expect(device, isNotNull);
      expect(f.entry('slow').state, UsbEntryState.connecting);
      final captures = f.backend.captures.length;
      await f.answerStop();
      final detaches = wire.texts.where((m) => m['type'] == 'usb.detach');
      expect(detaches.single['device'], device);
      expect(detaches.single['reason'], 'usb_user_stopped');
      wire.emit({'type': 'usb.attached', 'device': device});
      await f.drain();
      expect(f.backend.captures, hasLength(captures));
      expect(detaches, hasLength(1));
      expect(f.entry('normal').state, UsbEntryState.shared);
      f.backend.prepared.clear();
      unawaited(wire.incoming.close());
      await f.drain();
      await f.drain(const Duration(seconds: 1));
      expect(f.wires, hasLength(3));
      expect(middle.sharedAtEnd, ['normal']);
      await f.pair();
      expect(f.offers, 1);
      expect(f.backend.prepared, ['normal']);
      expect(f.entry('slow').id, isNull);
      await f.accept('normal');
    },
    second: true,
  );

  _case('USB disconnect confirmation does not follow a new stream', (f) async {
    final replacement = ValueNotifier<UsbSession?>(null);
    final wire = FakeSocket();
    const nextId = 'other-session';
    final next = UsbSession(
      sessionId: nextId,
      url: Uri.parse('wss://fixture.invalid/api/v1/sessions/$nextId/usb'),
      token: 'synthetic',
      backend: f.backend,
      dialer: (_, _) async => wire,
    );
    try {
      await f.askStop(replacement: replacement);
      final oldId = f.entry('slow').id;
      f.release.complete();
      await f.usb.close();
      next.resume(f.usb.sharedAtEnd);
      replacement.value = next;
      await next.start();
      wire.emit({...ready, 'sessionId': nextId});
      wire.emit({'type': 'usb.status', 'state': 'ready'});
      await f.drain();
      final device = next.entries.single;
      expect(device.id, oldId);
      wire.emit({'type': 'usb.attached', 'device': device.id});
      await f.drain();
      expect(device.state, UsbEntryState.shared);
      await f.answerStop();
      expect(device.state, UsbEntryState.shared);
      expect(wire.texts.where((m) => m['type'] == 'usb.detach'), isEmpty);
    } finally {
      await next.close();
      replacement.dispose();
    }
  });

  _case(
    'USB redial offers the released device now and the held one after return',
    (f) async {
      f.backend.returnHandler = (device) =>
          device.id == 'slow' ? f.verification.future : Future.value(1);
      await f.reconnect();
      expect(f.offers, 1);
      expect(f.backend.prepared, ['normal']);
      expect(f.usb.share(f.entry('slow')), usbReturnUnknown);
      await f.accept('normal');
      expect(f.usb.resumeNotices, 0);
      await f.drain(const Duration(seconds: 3));
      f.release.complete();
      await f.drain();
      expect(f.backend.captures.first.released, isTrue);
      expect(
        f.offers,
        1,
        reason: 'Native release alone is not a positive check',
      );
      f.verification.complete(1);
      await f.drain();
      expect(f.offers, 2);
      expect(f.backend.prepared, ['normal', 'slow']);
      await f.accept('slow');
      expect(f.usb.resumeNotices, 1);
      expect(f.usb.resumeFailed, isFalse);
      expect(f.backend.captureCalls, 4);
      expect(f.backend.captures.first.releaseCalls, 1);
      expect(f.backend.handOverAsks, isEmpty);
    },
    second: true,
  );

  _case('USB redial re-lists only after the previous capture gives it back', (
    f,
  ) async {
    await f.reconnect(busy: true);
    expect(f.offers, 0);
    expect(f.usb.resumeNotices, 0);
    f.backend.devices = [_device('slow')];
    f.release.complete();
    await f.drain();
    expect(f.offers, 1);
    await f.accept('slow');
    await f.usb.refresh();
    expect(f.offers, 1);
    expect(f.usb.resumeNotices, 1);
    expect(f.backend.captureCalls, 2);
  });

  _case('USB redial bounds an unanswered offer without freeing its owner', (
    f,
  ) async {
    await f.reconnect(busy: true);
    await f.drain(const Duration(seconds: 21));
    expect(f.current.closed, isFalse);
    expect(f.usb.ready, isTrue);
    expect(f.usb.resumeNotices, 1);
    expect(f.usb.resumeFailed, isTrue);
    f.backend.devices = [_device('slow')];
    await f.usb.refresh();
    expect(f.usb.share(f.entry('slow')), usbReturnUnknown);
    expect(f.backend.prepared, isEmpty);
    f.release.complete();
    await f.drain();
    expect(f.offers, 0, reason: 'An expired offer cannot wake up again');
    expect(f.usb.resumeNotices, 1);
    expect(f.usb.share(f.entry('slow')), isNull);
    await f.drain();
    expect(f.offers, 1, reason: 'A later manual choice can succeed');
  });

  for (final reason in ['revoke', 'close', 'hand-over', 'unavailable']) {
    _case('USB redial cancels a deferred offer on $reason', (f) async {
      await f.reconnect(busy: true);
      final replacement = f.usb;
      final before = replacement.resumeNotices;
      if (reason == 'revoke') {
        f.wires.last.emit({
          'type': 'usb.error',
          'reason': 'authorization_revoked',
        });
      } else if (reason == 'close') {
        await f.current.close();
      } else if (reason == 'hand-over') {
        f.backend.handOverController.add((id: 'slow', window: 'fixture'));
      } else {
        f.wires.last.emit({
          'type': 'usb.status',
          'state': 'unavailable',
          'reason': 'usb_vhci_unavailable',
        });
      }
      await f.drain();
      if (reason == 'revoke') expect(replacement.sharedAtEnd, isEmpty);
      if (reason == 'hand-over' || reason == 'unavailable') {
        expect(replacement.resumeNotices, before + 1);
        expect(replacement.resumeFailed, isTrue);
      }
      final notices = replacement.resumeNotices;
      f.backend.devices = [_device('slow')];
      f.release.complete();
      await f.drain(const Duration(seconds: 22));
      expect(f.wires, hasLength(2));
      expect(f.offers, 0);
      expect(f.backend.captureCalls, 1);
      expect(f.backend.prepared, isEmpty);
      expect(replacement.resumeNotices, notices);
    });
  }

  for (final reason in ['busy', 'other', 'removed', 'unverified', 'failed']) {
    _case('USB redial refuses $reason after the original release', (f) async {
      await f.reconnect();
      f.backend.devices = [
        if (reason != 'removed')
          _device(
            'slow',
            busy: reason == 'busy',
            otherWindow: reason == 'other' ? 'fixture' : null,
          ),
      ];
      if (reason == 'unverified') f.backend.returnedState = 0;
      if (reason == 'failed') {
        f.backend.captures.first.releaseFailure = const UsbBackendException(
          usbReturnUnknown,
        );
      }
      f.release.complete();
      await f.drain();
      expect(f.offers, 0);
      expect(f.backend.prepared, isEmpty);
      expect(f.usb.resumeNotices, 1);
      expect(f.usb.resumeFailed, isTrue);
      expect(f.backend.handOverAsks, isEmpty);
      expect(f.backend.captureCalls, 1);
    });
  }

  for (final returned in [0, 2]) {
    _case('USB redial shows and rechecks a late return failure $returned', (
      f,
    ) async {
      await f.reconnect();
      f.backend.returnedState = returned;
      f.release.complete();
      await f.drain();
      final entry = f.entry('slow');
      expect(entry.returnUncertain, isTrue);
      expect(entry.notReturned, returned == 2);
      expect(entry.state, UsbEntryState.failed);
      expect(
        f.usb.share(entry),
        returned == 2 ? usbNotReturned : usbReturnUnknown,
      );
      expect(f.offers, 0);
      f.backend.returnedState = 1;
      await f.usb.recheckReturn(entry);
      await f.drain();
      expect(entry.returnUncertain, isFalse);
      expect(f.offers, 0);
      expect(f.usb.share(entry), isNull);
      await f.drain();
      expect(f.offers, 1);
    });
  }

  for (final reason in [
    'session_ended',
    'usb_policy_changed',
    'authorization_revoked',
  ]) {
    _case('USB redial separates a replaced stream from $reason', (f) async {
      f.wires.last.emit({'type': 'usb.error', 'reason': reason});
      await f.drain();
      f.release.complete();
      await f.drain(const Duration(seconds: 7));
      expect(f.usb.closed, isTrue);
      expect(f.wires, hasLength(1));
      expect(f.usb.sharedAtEnd, reason == 'session_ended' ? ['slow'] : isEmpty);
    });
  }

  for (final back in [0, 1, 2]) {
    _case(
      'USB redial honors an explicit hand-over only after a positive return $back',
      (f) async {
        await f.reconnect();
        f.backend.devices = [_device('slow', otherWindow: 'other')];
        f.backend.returnedState = 2;
        f.release.complete();
        await f.drain();
        await f.usb.refresh();
        final entry = f.entry('slow');
        expect(entry.device.otherWindow, 'other');
        expect(entry.returnUncertain, isFalse);
        expect(f.offers, 0);
        expect(f.backend.handOverAsks, isEmpty);
        f.backend.returnedState = back;
        f.backend.devices = [_device('slow')];
        final result = await f.usb.moveHere(entry);
        await f.drain();
        expect(f.backend.handOverAsks, ['slow']);
        if (back == 1) {
          expect(result, isNull);
          expect(f.offers, 1);
        } else {
          expect(result, back == 2 ? usbNotReturned : usbReturnUnknown);
          expect(f.offers, 0);
        }
      },
    );
  }

  for (final action in [
    'cancel during prepare',
    'cancel during capture',
    'device permission revoked during capture',
  ]) {
    _case('USB redial forgets only the stopped device after $action', (
      f,
    ) async {
      final preparing = action == 'cancel during prepare';
      final revoked = action == 'device permission revoked during capture';
      final gate = Completer<void>();
      try {
        await f.reconnect();
        await f.accept('normal');
        final middle = f.usb;
        final wire = f.wires.last;
        final captures = f.backend.captureCalls;
        f.backend.prepared.clear();
        if (preparing) {
          f.backend.prepareGate = gate;
        } else {
          f.backend.captureGate = gate;
        }

        // The first channel gives it back. Hold the second channel's
        // new native operation until the third channel is already paired.
        f.release.complete();
        await f.drain();
        final entry = f.entry('slow');
        expect(f.backend.prepared, ['slow']);
        expect(entry.state, UsbEntryState.connecting);
        if (preparing) {
          expect(entry.id, isNull);
        } else {
          expect(entry.id, isNotNull);
          wire.emit({'type': 'usb.attached', 'device': entry.id});
          await f.drain();
          expect(f.backend.captureCalls, captures + 1);
          expect(entry.state, UsbEntryState.connecting);
        }
        if (revoked) {
          // A device class was revoked. The USB channel itself stays up.
          wire.emit({
            'type': 'usb.detach',
            'device': entry.id,
            'reason': 'usb_policy_changed',
          });
        } else {
          unawaited(middle.stop(entry));
        }
        await f.drain();
        expect(middle.ready, isTrue);
        expect(entry.state, UsbEntryState.returning);

        // Only the operation already awaiting gate.future stays blocked.
        f.backend.prepareGate = null;
        f.backend.captureGate = null;
        f.backend.prepared.clear();
        unawaited(wire.incoming.close());
        await f.drain();
        await f.drain(const Duration(seconds: 1));
        expect(f.wires, hasLength(3));
        await f.pair();

        gate.complete();
        await f.drain();
        if (!preparing) {
          expect(f.backend.captures.last.releaseCalls, 1);
          expect(f.backend.captures.last.released, isTrue);
        }
        expect(f.offers, 1, reason: 'Only normal may be offered again');
        expect(f.backend.prepared, ['normal']);
        expect(middle.sharedAtEnd, ['normal']);
        expect(f.entry('slow').id, isNull);
        await f.accept('normal');
        expect(f.usb.resumeNotices, 1);
        expect(f.usb.resumeFailed, isFalse);
      } finally {
        if (!gate.isCompleted) gate.complete();
        await f.drain();
      }
    }, second: true);
  }

  _case('USB redial transfers a waiting offer only to the latest channel', (
    f,
  ) async {
    await f.reconnect(busy: true);
    final middle = f.usb;
    unawaited(f.wires.last.incoming.close());
    await f.drain();
    await f.drain(const Duration(seconds: 1));
    expect(f.wires, hasLength(3));
    await f.pair();
    f.backend.devices = [_device('slow')];
    f.release.complete();
    await f.drain();
    expect(f.offers, 1);
    await f.accept('slow');
    expect(middle.resumeNotices, 0);
    expect(f.usb.resumeNotices, 1);
    expect(f.backend.captureCalls, 2);
  });
}
