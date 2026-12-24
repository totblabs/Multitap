import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/product_log.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/stream_preparation.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'display_remote_test.dart' show machine;

const unavailable = DesktopMachine(
  id: 'qa-vm',
  name: 'QA VM',
  description: '',
  kind: MachineKind.vm,
  status: MachineStatus.awaitingHost,
  specification: 'Windows',
  accent: Colors.blue,
);

void main() {
  setUp(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    for (final name in ['multitap/window', 'multitap/window/events']) {
      messenger.setMockMethodCallHandler(
        MethodChannel(name),
        (_) async => false,
      );
    }
  });
  tearDown(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    for (final name in ['multitap/window', 'multitap/window/events']) {
      messenger.setMockMethodCallHandler(MethodChannel(name), null);
    }
  });
  testWidgets(
    'Retry refreshes the host after an unavailable upgrade snapshot',
    (t) async {
      var refreshes = 0, connects = 0, changes = 0;
      await t.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: unavailable,
            prepareDisplaysOnEntry: true,
            initialDisplayMode: SessionDisplayMode.windowed,
            onRefreshDesktop: () async =>
                ++refreshes == 1 ? unavailable : machine(1),
            onConfigureDisplays: (_) async {
              changes++;
              return machine(1);
            },
            onReconnect: (_) async {
              connects++;
              throw const BrokerException('host_maintenance');
            },
            load: () async {
              fail('A prepared entry must use the fresh connect path');
            },
          ),
        ),
      );
      await t.pumpAndSettle();
      expect(refreshes, 1);
      expect(connects, 0);
      expect(changes, 0);
      final first = ProductLog.instance.entries.last;
      expect(first.event, LogEvent.streamEnd);
      // A Host that does not stream yet is not one without count control.
      expect(first.code, 'streaming_unavailable');
      expect(first.values['stage'], 4);
      // What the list said of the desktop then: nothing, its display entry stale.
      expect(first.values['error'], 10000400);
      await t.tap(find.byKey(const Key('retry-remote-connection')));
      await t.pumpAndSettle();
      expect(refreshes, 2);
      expect(connects, 1);
      expect(changes, 0);
      expect(ProductLog.instance.entries.last.code, 'host_maintenance');
      expect(ProductLog.instance.entries.last.values['stage'], 6);
    },
  );
  // 2026-12-24: a connection asked for as the Host worked on its display
  // (no count control, "not ready yet") ended at once with "does not support
  // changing the number of monitors" and connected a second later.
  testWidgets(
    'A Host working on its display is waited for, then the connection is made',
    (t) async {
      const working = DesktopMachine(
        id: 'qa-vm',
        name: 'QA VM',
        description: '',
        kind: MachineKind.vm,
        status: MachineStatus.awaitingHost,
        specification: 'Windows',
        accent: Colors.blue,
        hostOnline: true,
        interactiveSession: true,
        virtualDisplayReady: false,
        streamPreparation: StreamPreparation.display,
      );
      var refreshes = 0, connects = 0, changes = 0;
      final before = ProductLog.instance.entries.length;
      await t.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: working,
            prepareDisplaysOnEntry: true,
            initialDisplayMode: SessionDisplayMode.windowed,
            onRefreshDesktop: () async =>
                ++refreshes < 3 ? working : machine(1),
            onConfigureDisplays: (_) async {
              changes++;
              return machine(1);
            },
            onReconnect: (_) async {
              connects++;
              throw const BrokerException('host_maintenance');
            },
            load: () async {
              fail('A prepared entry must use the fresh connect path');
            },
          ),
        ),
      );
      await t.pump();
      await t.pump(const Duration(milliseconds: 400));
      expect(connects, 0);
      expect(
        ProductLog.instance.entries
            .skip(before)
            .where((e) => e.event == LogEvent.streamEnd),
        isEmpty,
        reason: 'The first reads met the Host at work: nothing has failed.',
      );
      await t.pump(const Duration(milliseconds: 700));
      await t.pumpAndSettle();
      expect(refreshes, 3);
      expect(changes, 0);
      expect(connects, 1);
      // The fixture's connection ends by itself; the preparation did not.
      expect(ProductLog.instance.entries.last.values['stage'], 6);
    },
  );
  // A wait that runs out returns no desktop to keep: the row tells what the
  // list said last, not what this window knew before it asked.
  testWidgets(
    'A wait that runs out records what the list said last',
    (t) async {
      DesktopMachine at(StreamPreparation state) => DesktopMachine(
        id: 'qa-vm',
        name: 'QA VM',
        description: '',
        kind: MachineKind.vm,
        status: MachineStatus.awaitingHost,
        specification: 'Windows',
        accent: Colors.blue,
        hostOnline: true,
        interactiveSession: true,
        virtualDisplayReady: false,
        streamPreparation: state,
      );
      var refreshes = 0, connects = 0;
      final before = ProductLog.instance.entries.length;
      await t.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: machine(1),
            prepareDisplaysOnEntry: true,
            initialDisplayMode: SessionDisplayMode.windowed,
            onRefreshDesktop: () async => at(
              ++refreshes == 1
                  ? StreamPreparation.display
                  : StreamPreparation.recovery,
            ),
            onConfigureDisplays: (_) async =>
                fail('A Host at work on its display was asked for a count'),
            onReconnect: (_) async {
              connects++;
              throw const BrokerException('host_maintenance');
            },
            load: () async {
              fail('A prepared entry must use the fresh connect path');
            },
          ),
        ),
      );
      await t.pump();
      await t.pump(const Duration(seconds: 14));
      expect(
        ProductLog.instance.entries
            .skip(before)
            .where((e) => e.event == LogEvent.streamEnd),
        isEmpty,
      );
      await t.pump(const Duration(seconds: 2));
      await t.pumpAndSettle();
      expect(connects, 0);
      expect(refreshes, greaterThan(2));
      final row = ProductLog.instance.entries.last;
      expect(row.event, LogEvent.streamEnd);
      expect(row.code, 'virtual_display_required');
      expect(row.values['stage'], 2);
      // The Host connected, somebody signed in, no virtual display ready,
      // the display entry stale, "repair needed" (09): the last read, where
      // the first read said "not ready" (10) and the window had known a
      // ready desktop before it asked.
      expect(row.values['error'], 11120409);
    },
  );
  testWidgets(
    'A fresh assigned desktop cannot be substituted with another VM',
    (t) async {
      var connects = 0;
      await t.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: machine(1),
            prepareDisplaysOnEntry: true,
            onRefreshDesktop: () async => const DesktopMachine(
              id: 'other-vm',
              name: 'Other',
              description: '',
              kind: MachineKind.vm,
              status: MachineStatus.ready,
              specification: 'Windows',
              accent: Colors.blue,
            ),
            load: () async {
              connects++;
              throw const BrokerException('host_maintenance');
            },
          ),
        ),
      );
      await t.pumpAndSettle();
      expect(connects, 0);
      expect(ProductLog.instance.entries.last.code, 'invalid_response');
      expect(ProductLog.instance.entries.last.values['stage'], 2);
    },
  );
  testWidgets('A closed remote window ignores a late inventory refresh', (
    t,
  ) async {
    final refresh = Completer<DesktopMachine>();
    var connects = 0;
    await t.pumpWidget(
      MaterialApp(
        home: RemoteView(
          machine: machine(1),
          prepareDisplaysOnEntry: true,
          onRefreshDesktop: () => refresh.future,
          load: () async {
            connects++;
            throw const BrokerException('host_maintenance');
          },
        ),
      ),
    );
    await t.pump();
    await t.pumpWidget(const MaterialApp(home: SizedBox()));
    refresh.complete(machine(1));
    await t.pumpAndSettle();
    expect(connects, 0);
    expect(t.takeException(), isNull);
  });
}
