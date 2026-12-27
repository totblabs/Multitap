// channel-resume-v1 in the side channels themselves: what a channel that
// replaces an ended one takes over (the shared folders, under the same ids and
// names), how a refused dial is told from a lost network, when an ended USB
// channel has let its devices go, and what the notices say while a channel is
// coming back by itself. Fake sockets, files and USB backend.
import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/drive_files.dart';
import 'package:multitap_client/data/drive_rules.dart';
import 'package:multitap_client/data/drive_session.dart';
import 'package:multitap_client/data/print_session.dart';
import 'package:multitap_client/data/product_log.dart';
import 'package:multitap_client/data/usb_redirection.dart';
import 'package:multitap_client/ui/drive_panel.dart';

import 'drive_session_test.dart'
    show DriveSocket, FakeFiles, driveUrl, flush, ready, sessionId, writeFrame;
import 'usb_redirection_test.dart' show FakeBackend;

class _DelayedRoots extends FakeFiles {
  Completer<void>? holdOpen;
  Completer<void>? holdClose;
  final started = Completer<void>();
  final openAttempts = <String>[];

  @override
  Future<String?> open(
    String share,
    String path, {
    required bool readOnly,
    String? only,
  }) async {
    openAttempts.add(share);
    if (holdOpen != null && !started.isCompleted) {
      started.complete();
      await holdOpen!.future;
    }
    return super.open(share, path, readOnly: readOnly, only: only);
  }

  @override
  Future<void> close(String share) async {
    if (holdClose != null) await holdClose!.future;
    await super.close(share);
  }
}

void main() {
  late FakeFiles files;
  late ProductLog log;

  DriveSession drive(
    Future<WebSocket> Function() dial, {
    Duration restoreWait = const Duration(seconds: 10),
  }) => DriveSession(
    url: driveUrl,
    token: 'not-persisted',
    sessionId: sessionId,
    files: files,
    dialer: (_, _) => dial(),
    restoreWait: restoreWait,
    log: log,
  );

  setUp(() {
    files = FakeFiles();
    log = ProductLog();
  });

  Future<void> share(DriveSession session, String path, String name) async {
    files.pick = DrivePick(path, name);
    expect(await session.addFolder(), isNull);
    files.pick = null;
  }

  test('a slow reopen holds another folder back for the wait only', () async {
    final fs = _DelayedRoots();
    files = fs;
    final first = DriveSocket();
    final before = drive(() async => first);
    await before.start();
    first.emit(ready);
    await flush();
    await share(before, r'C:\Slow', 'Slow');
    await share(before, r'C:\Data', 'Data');
    final offered = first.lastOf('drive.shares')['shares'] as List;
    await first.incoming.close();
    await flush();

    final second = DriveSocket();
    final after = drive(
      () async => second,
      restoreWait: const Duration(milliseconds: 100),
    )..inherit(before);
    addTearDown(after.close);
    fs.holdOpen = Completer<void>();
    await after.start();
    second.emit(ready);
    await fs.started.future.timeout(const Duration(seconds: 2));
    await Future<void>.delayed(const Duration(milliseconds: 200));
    final partial = List.of(second.sent);
    fs.holdOpen!.complete();
    await flush();
    expect(partial, hasLength(1));
    expect(partial.single['shares'], [offered.last]);
    expect(second.lastOf('drive.shares')['shares'], offered);
    expect(second.sent, hasLength(2));
  });

  for (final action in ['remove', 'read only', 'keep']) {
    test('recheck a queued write when its folder changes ($action)', () async {
      final fs = _DelayedRoots();
      files = fs;
      final socket = DriveSocket();
      final session = drive(() async => socket);
      addTearDown(session.close);
      await session.start();
      socket.emit(ready);
      await flush();
      await share(session, r'C:\Folder', 'Folder');
      await share(session, r'C:\Other', 'Other');
      final id = session.shares.first.id;
      final blocked = fs.gates[id] = Completer<void>();
      for (var request = 1; request <= drivePerFolderRunning; request++) {
        socket.emit({
          'type': 'drive.request',
          'id': request,
          'op': 'stat',
          'share': id,
          'path': 'busy',
        });
      }
      socket.incoming.add(
        writeFrame(
          9,
          {
            'op': 'write',
            'share': id,
            'path': 'example.bin',
            'offset': 0,
            'truncate': true,
          },
          [7],
        ),
      );
      await flush();
      expect(fs.calls, hasLength(drivePerFolderRunning));
      expect(session.active, drivePerFolderRunning + 1);
      Future<void>? removing;
      if (action == 'remove') {
        fs.holdClose = Completer<void>();
        removing = session.remove(id);
      } else if (action == 'read only') {
        await session.setReadOnly(id, true);
      }
      blocked.complete();
      await flush();
      fs.holdClose?.complete();
      await removing;
      expect(fs.writes, hasLength(action == 'keep' ? 1 : 0));
      expect(socket.sent.where((m) => m['id'] == 9), hasLength(1));
      expect(socket.response(9)['ok'], action == 'keep');
      expect(
        socket.response(9)['error'],
        const {
          'remove': 'drive_share_unknown',
          'read only': 'drive_read_only',
        }[action],
      );
      expect(session.active, 0);
    });
  }

  // The folder check is one of the folder's turns: a folder whose calls hold
  // them all is asked on a later round, and a call queued behind them then
  // meets the native root check (RootOf), which answers "not found" for a
  // device that is gone. Here the check holds the last turn when the write
  // queues and finds the folder offline: the write never reaches the files.
  test('recheck a queued write when the folder check finds it offline', () async {
    final fs = _DelayedRoots();
    files = fs;
    final socket = DriveSocket();
    final session = drive(() async => socket);
    addTearDown(session.close);
    await session.start();
    socket.emit(ready);
    await flush();
    await share(session, r'C:\Folder', 'Folder');
    await share(session, r'C:\Other', 'Other');
    final id = session.shares.first.id;
    final blocked = fs.gates[id] = Completer<void>();
    final asked = fs.statusGates[id] = Completer<void>();
    for (var request = 1; request < drivePerFolderRunning; request++) {
      socket.emit({
        'type': 'drive.request',
        'id': request,
        'op': 'stat',
        'share': id,
        'path': 'busy',
      });
    }
    await flush();
    final queried = fs.statusCalls.length;
    final checking = session.checkFolders();
    await flush();
    expect(fs.statusCalls.skip(queried), [id]);
    socket.incoming.add(
      writeFrame(
        9,
        {
          'op': 'write',
          'share': id,
          'path': 'example.bin',
          'offset': 0,
          'truncate': true,
        },
        [7],
      ),
    );
    await flush();
    expect(fs.calls, hasLength(drivePerFolderRunning - 1));
    expect(session.active, drivePerFolderRunning);
    fs.offline.add(id);
    asked.complete();
    await checking;
    await flush();
    expect(session.shares.first.offline, isTrue);
    expect(fs.writes, isEmpty);
    expect(socket.sent.where((m) => m['id'] == 9), hasLength(1));
    expect(socket.response(9)['ok'], isFalse);
    expect(socket.response(9)['error'], 'drive_not_found');
    blocked.complete();
    await flush();
    expect(session.active, 0);
  });

  for (final code in [401, 409]) {
    test('a refused replacement cannot pass folders on ($code)', () async {
      final first = DriveSocket();
      final before = drive(() async => first);
      await before.start();
      first.emit(ready);
      await flush();
      await share(before, r'C:\Data', 'Data');
      await first.incoming.close();
      await flush();
      final middle = drive(() async => throw WebSocketException('denied', code))
        ..inherit(before);
      await middle.start();
      expect(middle.dialRefused, isTrue);
      final third = DriveSocket();
      final after = drive(() async => third)..inherit(middle);
      addTearDown(after.close);
      await after.start();
      third.emit(ready);
      await flush();
      expect(third.lastOf('drive.shares')['shares'], isEmpty);
      expect(files.opened, isEmpty);
    });
  }

  for (final gap in ['503', 'before ready', 'while opening']) {
    test('two interruptions keep the same chosen folders ($gap)', () async {
      final fs = _DelayedRoots();
      files = fs;
      final first = DriveSocket();
      final before = drive(() async => first);
      await before.start();
      first.emit(ready);
      await flush();
      await share(before, r'C:\Data', 'Data');
      await share(before, r'C:\Removed', 'Removed');
      await share(before, r'C:\Photos', 'Photos');
      await before.setReadOnly(before.shares.last.id, true);
      await before.remove(before.shares[1].id);
      final offered = first.lastOf('drive.shares')['shares'] as List;
      expect(offered, hasLength(2));
      await first.incoming.close();
      await flush();

      final second = DriveSocket();
      final middle = drive(() async {
        if (gap == '503') throw const WebSocketException('away', 503);
        return second;
      })..inherit(before);
      await middle.start();
      if (gap == 'while opening') {
        fs.holdOpen = Completer<void>();
        second.emit(ready);
        await fs.started.future.timeout(const Duration(seconds: 2));
      }
      if (gap != '503') await second.incoming.close();
      await flush();
      expect(middle.closed, isTrue);
      expect(middle.dialRefused, isFalse);
      expect(second.sent, isEmpty);

      final third = DriveSocket();
      final after = drive(() async => third)..inherit(middle);
      addTearDown(after.close);
      await after.start();
      third.emit(ready);
      await flush();
      fs.holdOpen?.complete();
      await flush();
      expect(third.lastOf('drive.shares')['shares'], offered);
      expect(fs.opened.values.map((s) => s.path).toSet(), {
        r'C:\Data',
        r'C:\Photos',
      });
      expect(after.shares.last.readOnly, isTrue);
      expect(fs.opened[after.shares.last.id]?.readOnly, isTrue);
      expect(second.sent, isEmpty);
      await after.close();
      await flush();
      expect(fs.opened, isEmpty);
    });
  }

  test(
    'revoking sharing while a new folder opens releases the late root',
    () async {
      final fs = _DelayedRoots();
      files = fs;
      final first = DriveSocket();
      final before = drive(() async => first);
      await before.start();
      first.emit(ready);
      await flush();
      fs.holdOpen = Completer<void>();
      fs.pick = const DrivePick(r'C:\Data', 'Data');
      final adding = before.addFolder();
      await fs.started.future.timeout(const Duration(seconds: 2));
      first.emit({'type': 'drive.error', 'reason': 'drive_policy_changed'});
      await flush();
      expect(before.closed, isTrue);
      fs.holdOpen!.complete();
      expect(await adding, 'drive_session_closed');
      await flush();
      expect(before.sharesAtEnd, isEmpty);
      expect(
        first.sent.where((m) => m['type'] == 'drive.shares'),
        hasLength(1),
      );
      expect(fs.opened, isEmpty);
    },
  );

  test(
    'a late close cannot release the root of a replacement channel',
    () async {
      final fs = _DelayedRoots();
      files = fs;
      final first = DriveSocket();
      final before = drive(() async => first);
      await before.start();
      first.emit(ready);
      await flush();
      await share(before, r'C:\Data', 'Data');
      final id = before.shares.single.id;
      fs.holdClose = Completer<void>();
      await first.incoming.close();
      await flush();
      final second = DriveSocket();
      final after = drive(() async => second)..inherit(before);
      addTearDown(after.close);
      await after.start();
      second.emit(ready);
      await flush();
      fs.holdClose!.complete();
      await flush();
      expect(after.shares.single.id, id);
      expect(fs.opened[id]?.path, r'C:\Data');
      expect(
        second.lastOf('drive.shares')['shares'],
        first.lastOf('drive.shares')['shares'],
      );
    },
  );

  for (final reason in [
    'drive_policy_changed',
    'authorization_revoked',
    'drive_session_closed',
    'session_ended',
  ]) {
    test('$reason cannot restore a previously opened folder', () async {
      final first = DriveSocket();
      final before = drive(() async => first);
      await before.start();
      first.emit(ready);
      await flush();
      await share(before, r'C:\Data', 'Data');
      await before.close(reason: reason);
      final second = DriveSocket();
      final after = drive(() async => second)..inherit(before);
      addTearDown(after.close);
      await after.start();
      second.emit(ready);
      await flush();
      expect(second.lastOf('drive.shares')['shares'], isEmpty);
      expect(files.opened, isEmpty);
    });
  }

  test('the channel that replaces an ended one shares the same folders again, '
      'under the same ids and names, read-only where they were', () async {
    final first = DriveSocket();
    final before = drive(() async => first);
    await before.start();
    first.emit(ready);
    await flush();
    await share(before, r'C:\Data', 'Data');
    await share(before, r'C:\Photos', 'Photos');
    await before.setReadOnly(before.shares.last.id, true);
    final offered = first.lastOf('drive.shares')['shares'] as List;
    expect(offered, hasLength(2));
    first.emit({
      'type': 'drive.mounted',
      'shares': [
        {'id': before.shares[0].id, 'state': 'mapped', 'letter': 'Z'},
        {'id': before.shares[1].id, 'state': 'mapped', 'letter': 'Y'},
      ],
    });
    await flush();
    // The pair ends because the stream is away.
    first.emit({'type': 'drive.error', 'reason': 'drive_stream_away'});
    await flush();
    expect(before.closed, isTrue);
    expect(before.error, 'drive_stream_away');
    expect(before.shares, isEmpty, reason: 'An ended channel shares nothing');
    expect(before.sharesAtEnd, hasLength(2));
    expect(files.opened, isEmpty, reason: 'Its folders were let go');

    final second = DriveSocket();
    final after = drive(() async => second)..inherit(before);
    await after.start();
    expect(second.sent, isEmpty, reason: 'Nothing before the pair is ready');
    second.emit(ready);
    await flush();
    // Opened again on this PC, then offered exactly as before.
    expect(files.opened.keys.toSet(), {
      for (final item in offered) (item as Map)['id'],
    });
    expect(files.opened.values.map((item) => item.path).toSet(), {
      r'C:\Data',
      r'C:\Photos',
    });
    expect(second.lastOf('drive.shares')['shares'], offered);
    expect(after.shares.map((item) => item.state).toSet(), {
      DriveShareState.pending,
    });
    expect(after.shares.every((item) => item.letter == null), isTrue);
    // The desktop maps them again: the same letters when they are still free.
    second.emit({
      'type': 'drive.mounted',
      'shares': [
        {'id': after.shares[0].id, 'state': 'mapped', 'letter': 'Z'},
        {'id': after.shares[1].id, 'state': 'mapped', 'letter': 'Y'},
      ],
    });
    await flush();
    expect(after.shares.map((item) => item.letter).toList(), ['Z', 'Y']);
    expect(after.shares.last.readOnly, isTrue);
    await after.close();
  });

  test('a folder that is gone when the channel comes back is listed as '
      'unavailable and not offered; a folder the person stopped sharing is '
      'not brought back', () async {
    final first = DriveSocket();
    final before = drive(() async => first);
    await before.start();
    first.emit(ready);
    await flush();
    await share(before, r'C:\Data', 'Data');
    await share(before, r'C:\Stick', 'Stick');
    await share(before, r'C:\Old', 'Old');
    // The person ends one share before the outage.
    await before.remove(before.shares.last.id);
    final data = before.shares.first.id;
    await first.incoming.close();
    await flush();
    expect(before.error, 'drive_transport_closed');
    expect(before.sharesAtEnd.map((item) => item.path), [
      r'C:\Data',
      r'C:\Stick',
    ]);
    // The USB stick was pulled during the outage.
    files.failOpen[r'C:\Stick'] = 'drive_not_found';
    final second = DriveSocket();
    final after = drive(() async => second)..inherit(before);
    await after.start();
    second.emit(ready);
    await flush();
    expect(
      (second.lastOf('drive.shares')['shares'] as List).map(
        (item) => (item as Map)['id'],
      ),
      [data],
    );
    expect(after.shares, hasLength(2));
    expect(after.shares.last.state, DriveShareState.unavailable);
    expect(after.shares.last.error, 'drive_not_found');
    await after.close();
    // A channel without a predecessor starts empty, as before.
    final third = DriveSocket();
    final plain = drive(() async => third);
    await plain.start();
    third.emit(ready);
    await flush();
    expect(third.lastOf('drive.shares')['shares'], isEmpty);
    await plain.close();
  });

  for (final gap in [
    'before replacement',
    'old panel before ready',
    'new panel before ready',
    'during reopen',
    'old panel during reopen',
    'old panel after remap',
  ]) {
    test('confirmed removal survives a drive redial ($gap)', () async {
      final fs = _DelayedRoots();
      files = fs;
      final first = DriveSocket();
      final before = drive(() async => first);
      addTearDown(before.close);
      await before.start();
      first.emit(ready);
      await flush();
      await share(before, r'C:\Stop', 'Stop');
      await share(before, r'C:\Keep', 'Keep');
      final stop = before.shares.first.id;
      final keep = before.shares.last.id;
      final keptOffer = (first.lastOf('drive.shares')['shares'] as List).last;

      // The user opened the confirmation on the first channel. Its answer
      // may reach either panel while that channel is being replaced.
      await first.incoming.close();
      await flush();
      expect(before.closed, isTrue);
      expect(before.sharesAtEnd, hasLength(2));
      expect(fs.opened, isEmpty);
      fs.openAttempts.clear();
      if (gap == 'before replacement') await before.remove(stop);

      final second = DriveSocket();
      final after = drive(() async => second)..inherit(before);
      addTearDown(after.close);
      await after.start();
      expect(after.ready, isFalse);
      if (gap == 'old panel before ready') await before.remove(stop);
      if (gap == 'new panel before ready') await after.remove(stop);
      expect(second.sent, isEmpty);
      final reopening = gap.endsWith('during reopen');
      if (reopening) {
        final gate = fs.holdOpen = Completer<void>();
        try {
          second.emit(ready);
          await fs.started.future.timeout(const Duration(seconds: 2));
          await flush();
          expect(fs.openAttempts.first, stop);
          expect(fs.opened.keys, [keep]);
          final removing = (gap.startsWith('old panel') ? before : after)
              .remove(stop);
          gate.complete();
          await removing;
        } finally {
          if (!gate.isCompleted) gate.complete();
        }
      } else {
        second.emit(ready);
      }
      await flush();
      if (gap == 'old panel after remap') {
        expect(fs.opened.keys, containsAll([stop, keep]));
        second.emit({
          'type': 'drive.mounted',
          'shares': [
            {'id': stop, 'state': 'mapped', 'letter': 'X'},
            {'id': keep, 'state': 'mapped', 'letter': 'Y'},
          ],
        });
        await flush();
        second.sent.clear();
        await before.remove(stop);
        await flush();
      } else if (!reopening) {
        expect(fs.openAttempts, [keep]);
      }
      expect(fs.opened.keys, [keep]);
      expect(after.shares.single.id, keep);
      final offers = second.sent.where((m) => m['type'] == 'drive.shares');
      for (final offer in offers) {
        final ids = (offer['shares'] as List).map((s) => (s as Map)['id']);
        expect(ids, isNot(contains(stop)));
      }
      expect(offers.last['shares'], [keptOffer]);

      // A late desktop write cannot reach the withdrawn folder. The other
      // folder still accepts a fresh write through the same channel.
      second.emit({
        'type': 'drive.mounted',
        'shares': [
          {'id': keep, 'state': 'mapped', 'letter': 'Y'},
        ],
      });
      for (final (id, folder) in [(1, stop), (2, keep)]) {
        second.incoming.add(
          writeFrame(
            id,
            {
              'op': 'write',
              'share': folder,
              'path': 'test.bin',
              'offset': 0,
              'truncate': true,
            },
            [id],
          ),
        );
      }
      await flush();
      expect(second.response(1)['error'], 'drive_share_unknown');
      expect(second.response(2)['ok'], isTrue);
      expect(fs.writes.single.data, [2]);

      await second.incoming.close();
      await flush();
      final third = DriveSocket();
      final latest = drive(() async => third)..inherit(after);
      addTearDown(latest.close);
      await latest.start();
      third.emit(ready);
      await flush();
      expect(third.lastOf('drive.shares')['shares'], [keptOffer]);
      expect(fs.opened.keys, [keep]);
    });
  }

  test('a refused dial is told from "not now" and a lost network', () async {
    Future<DriveSession> dialled(Object failure) async {
      final session = drive(() async => throw failure);
      await session.start();
      expect(session.closed, isTrue);
      expect(session.error, 'drive_transport_closed');
      return session;
    }

    expect(
      (await dialled(const WebSocketException('refused', 409))).dialRefused,
      isTrue,
    );
    expect(
      (await dialled(const WebSocketException('refused', 401))).dialRefused,
      isTrue,
    );
    expect(
      (await dialled(const WebSocketException('away', 503))).dialRefused,
      isFalse,
    );
    expect(
      (await dialled(const SocketException('offline'))).dialRefused,
      isFalse,
    );

    Future<PrintSession> printed(Object failure) async {
      final session = PrintSession(
        url: Uri.parse('wss://fixture.invalid/api/v1/sessions/qa/print'),
        token: 'fixture-only',
        sessionId: 'qa',
        dialer: (_, _) async => throw failure,
      );
      await session.start();
      expect(session.closed, isTrue);
      expect(session.error, 'print_transport_closed');
      return session;
    }

    expect(
      (await printed(const WebSocketException('refused', 409))).dialRefused,
      isTrue,
    );
    expect(
      (await printed(const WebSocketException('away', 503))).dialRefused,
      isFalse,
    );
    expect(
      (await printed(const SocketException('offline'))).dialRefused,
      isFalse,
    );

    Future<UsbSession> plugged(Object failure) async {
      final session = UsbSession(
        url: Uri.parse('wss://fixture.invalid/api/v1/sessions/qa/usb'),
        token: 'fixture-only',
        sessionId: 'qa',
        backend: FakeBackend(),
        dialer: (_, _) async => throw failure,
      );
      await session.start();
      expect(session.closed, isTrue);
      expect(session.error, 'usb_transport_closed');
      // The ended channel has let everything go: a new one may start.
      await session.settled.timeout(const Duration(seconds: 2));
      return session;
    }

    expect(
      (await plugged(const WebSocketException('refused', 409))).dialRefused,
      isTrue,
    );
    expect(
      (await plugged(const WebSocketException('away', 503))).dialRefused,
      isFalse,
    );
  });

  test('no "connect again" while a channel is coming back by itself; the '
      'true notice after it gave up', () async {
    final socket = DriveSocket();
    final session = drive(() async => socket);
    await session.start();
    socket.emit(ready);
    await flush();
    await socket.incoming.close();
    await flush();
    var notified = 0;
    session.addListener(() => notified++);
    session.recovering = true;
    expect(notified, 1, reason: 'The views hear that it is coming back');
    expect(driveEndedMessage(session), isNull);
    session.recovering = true;
    expect(notified, 1);
    session.recovering = false;
    expect(notified, 2, reason: 'and that it gave up');
    expect(
      driveEndedMessage(session),
      '공유 폴더 연결이 끊겼어요. 데스크톱에 다시 연결한 뒤 폴더를 다시 고르세요.',
    );

    final usb = UsbSession(
      url: Uri.parse('wss://fixture.invalid/api/v1/sessions/qa/usb'),
      token: 'fixture-only',
      sessionId: 'qa',
      backend: FakeBackend(),
      dialer: (_, _) async => throw const SocketException('offline'),
    );
    await usb.start();
    usb.recovering = true;
    expect(usbEndedMessage(usb), isNull);
    usb.recovering = false;
    expect(usbEndedMessage(usb), 'USB 연결이 끊겼어요');

    // A clipboard pair that ended because the stream was away reads like any
    // lost channel once it really stays down.
    expect(
      clipboardStopNotice('clipboard_stream_away', ''),
      '클립보드 공유가 멈췄어요. 데스크톱에 다시 연결하면 쓸 수 있어요.',
    );
    expect(printLostNotice(1), '인쇄하던 문서 1개를 받지 못했어요. 데스크톱에서 다시 인쇄해 주세요.');
  });
}
