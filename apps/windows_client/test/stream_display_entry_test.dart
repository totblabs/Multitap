// Actual entry policy with injected broker display operations. No Windows
// display, service or authenticated VM is changed by these fixtures.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/stream_display_entry.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/session_cleanup.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/models/stream_preparation.dart';

DesktopMachine entryMachine(
  int count, {
  String id = 'pve-149',
  bool stale = false,
  List<RemoteMonitor>? monitors,
  bool initialViewport = false,
  bool viewportEncoderLimits = false,
}) => DesktopMachine(
  id: id,
  name: 'TESTER',
  description: '',
  kind: MachineKind.vm,
  status: MachineStatus.ready,
  specification: 'Windows',
  accent: Colors.blue,
  hostOnline: true,
  virtualMonitorControl: true,
  independentDisplayStreaming: true,
  initialViewport: initialViewport,
  viewportEncoderLimits: viewportEncoderLimits,
  display: VirtualDisplayState(
    supported: true,
    activeCount: count,
    stale: stale,
    checkedAt: DateTime.utc(2026, 10, 24),
  ),
  monitors:
      monitors ??
      [
        for (var n = 0; n < count; n++)
          RemoteMonitor(id: '$n', width: 1920, height: 1080, primary: n == 0),
      ],
);

void main() {
  // The broker's own order for a Host it refuses a stream to; only a Host
  // that could stream and offers no count is one without count control.
  test('a desktop that offers no count is told by its real reason', () async {
    DesktopMachine without({
      MachineStatus status = MachineStatus.awaitingHost,
      bool? interactive = true,
      bool? ready = true,
      StreamPreparation? state,
    }) => DesktopMachine(
      id: 'pve-149',
      name: 'TESTER',
      description: '',
      kind: MachineKind.vm,
      status: status,
      specification: 'Windows',
      accent: Colors.blue,
      hostOnline: true,
      interactiveSession: interactive,
      virtualDisplayReady: ready,
      streamPreparation: state,
    );
    for (final (machine, code) in [
      (without(state: StreamPreparation.maintenance, ready: false), 'host_maintenance'),
      (without(state: StreamPreparation.display, ready: false), 'virtual_display_required'),
      (without(state: StreamPreparation.recovery, ready: false), 'virtual_display_required'),
      // What a Host sends while Windows is signed out or locked: no session,
      // and with it no display read. The session is what is missing, and
      // only that answer offers the Console.
      (without(ready: false, interactive: false), 'no_interactive_session'),
      (without(state: StreamPreparation.locked, ready: false, interactive: false), 'no_interactive_session'),
      (without(state: StreamPreparation.session, interactive: false), 'no_interactive_session'),
      (without(state: StreamPreparation.locked), 'streaming_unavailable'),
      (without(ready: null, interactive: null), 'streaming_unavailable'),
      (without(status: MachineStatus.ready), 'display_not_supported'),
    ]) {
      expect(streamDisplayRefusal(machine).code, code);
      await expectLater(
        prepareStreamDisplayCount(
          machine,
          1,
          (_) async => fail('A desktop without count control was changed'),
        ),
        throwsA(isA<BrokerException>().having((e) => e.code, 'code', code)),
      );
    }
    // No way to change the count is this app's own lack, not the desktop's.
    await expectLater(
      prepareStreamDisplayCount(entryMachine(2), 1, null),
      throwsA(
        isA<BrokerException>().having(
          (e) => e.code,
          'code',
          'display_not_supported',
        ),
      ),
    );
  });

  test('the state of a desktop is one number for the row of a failure', () {
    // The places of the Host's stated state follow the enum's order.
    expect(StreamPreparation.values.indexOf(StreamPreparation.restart), 0);
    expect(StreamPreparation.values.indexOf(StreamPreparation.recovery), 8);
    expect(StreamPreparation.values.indexOf(StreamPreparation.display), 9);
    expect(StreamPreparation.values.indexOf(StreamPreparation.maintenance), 12);
    expect(StreamPreparation.values.indexOf(StreamPreparation.checking), 13);
    expect(StreamPreparation.values, hasLength(14));
    // Ready with one output: Host connected, count control and a display entry.
    expect(desktopStateCode(entryMachine(1)), 11000300);
    expect(desktopStateCode(entryMachine(1, stale: true)), 11000700);
    // The half second without outputs after a stream: signed in, no display
    // ready, no count control, "not ready yet".
    expect(
      desktopStateCode(
        const DesktopMachine(
          id: 'pve-149',
          name: 'TESTER',
          description: '',
          kind: MachineKind.vm,
          status: MachineStatus.awaitingHost,
          specification: 'Windows',
          accent: Colors.blue,
          hostOnline: true,
          interactiveSession: true,
          virtualDisplayReady: false,
          streamPreparation: StreamPreparation.display,
        ),
      ),
      // (the list's display entry is stale until the Host reports one)
      11120410,
    );
    // Everything at once stays inside what a row takes (32 bits).
    final most = desktopStateCode(
      const DesktopMachine(
        id: 'pve-149',
        name: 'TESTER',
        description: '',
        kind: MachineKind.vm,
        status: MachineStatus.awaitingHost,
        specification: 'Windows',
        accent: Colors.blue,
        hostOnline: false,
        interactiveSession: false,
        virtualDisplayReady: false,
        virtualMonitorControl: true,
        powerBusy: true,
        sessionCleanup: SessionCleanupState(pending: true),
        display: VirtualDisplayState(supported: true, stale: true, busy: true),
        streamPreparation: StreamPreparation.checking,
      ),
    );
    expect(most, 12226314);
    expect(most, lessThan(0xffffffff));
  });

  test('a connection does not wait for a display that an open Console keeps', () async {
    final machine = DesktopMachine(
      id: 'pve-149',
      name: 'TESTER',
      description: '',
      kind: MachineKind.vm,
      status: MachineStatus.awaitingHost,
      specification: 'Windows',
      accent: Colors.blue,
      hostOnline: true,
      interactiveSession: true,
      virtualDisplayReady: false,
      streamPreparation: StreamPreparation.checking,
      virtualMonitorControl: true,
      consoleInUse: true,
    );
    // Handed back at once: the caller says that a Console has it.
    expect(
      await waitForStreamDisplayControl(
        machine,
        refresh: () async => throw StateError('the list is read again'),
        current: () => true,
      ),
      same(machine),
    );
  });

  test('single-window entry reduces two owned outputs to one before admitting capture', () async {
    final pending = Completer<DesktopMachine>(), calls = <int>[];
    final result = prepareSingleStreamDisplay(entryMachine(2), (count) {
      calls.add(count);
      return pending.future;
    });
    var completed = false;
    unawaited(result.then((_) => completed = true));
    await Future<void>.value();
    expect(calls, [1]);
    expect(completed, isFalse);
    pending.complete(entryMachine(1));
    expect((await result).monitors.single.id, '0');
  });

  test('dual entry requests exactly two outputs; known fresh count does not flap devices', () async {
    final calls = <int>[];
    final fresh = await prepareStreamDisplayCount(entryMachine(1), 2, (
      count,
    ) async {
      calls.add(count);
      return entryMachine(2);
    });
    expect(fresh.monitors.length, 2);
    expect(calls, [2]);
    expect(
      await prepareStreamDisplayCount(fresh, 2, (_) async {
        fail('A verified two-output layout must not be recreated.');
      }),
      same(fresh),
    );
  });

  test('command completion never substitutes wrong VM, stale count or missing owned output', () async {
    for (final fresh in [
      entryMachine(1, id: 'pve-170'),
      entryMachine(1, stale: true),
      entryMachine(2),
      entryMachine(
        1,
        monitors: const [RemoteMonitor(id: '1', width: 1920, height: 1080)],
      ),
    ]) {
      await expectLater(
        prepareSingleStreamDisplay(entryMachine(2), (_) async => fresh),
        throwsA(
          isA<BrokerException>().having(
            (e) => e.code,
            'code',
            'display_operation_unknown',
          ),
        ),
      );
    }
  });

  test('single display discards old secondary/all selection while retaining negotiated quality', () {
    for (final monitor in ['1', 'all']) {
      final options = StreamOptions(
        monitor: monitor,
        maxWidth: 2560,
        maxHeight: 1440,
        fps: 30,
        bitrate: 8000000,
        audio: false,
      ).forSingleDisplay();
      expect(options.toJson(), {
        'maxWidth': 2560,
        'maxHeight': 1440,
        'fps': 30,
        'bitrate': 8000000,
        'audio': false,
        'monitor': '0',
      });
    }
  });
}
